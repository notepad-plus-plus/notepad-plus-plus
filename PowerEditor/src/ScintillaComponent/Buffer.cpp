// This file is part of Notepad++ project
// Copyright (C)2021 Don HO <don.h@free.fr>

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// at your option any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.


#include "Buffer.h"

#include <windows.h>

#include <excpt.h>
#include <sddl.h>
#include <shlwapi.h>

#include <algorithm>
#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <ILexer.h>
#include <Lexilla.h>
#include <Scintilla.h>
#include <Utf8_16.h>
#include <uchardet.h>

#include "Common.h"
#include "EncodingMapper.h"
#include "FileInterface.h"
#include "Notepad_plus.h"
#include "Notepad_plus_msgs.h"
#include "Notepad_plus_Window.h"
#include "NppConstants.h"
#include "Parameters.h"
#include "ScintillaEditView.h"
#include "localization.h"

static constexpr size_t blockSize = 128 * 1024 + 4;
static constexpr int CR = 0x0D;
static constexpr int LF = 0x0A;

long Buffer::_recentTagCtr = 0;

// Invalid characters for a file name
// Refer: https://docs.microsoft.com/en-us/windows/desktop/FileIO/naming-a-file
// Including 'tab' and 'return/new line' characters
static constexpr const wchar_t* fileNameInvalidChars = L"\\/:*?\"<>|\t\r\n";

namespace // anonymous
{
	static EolType getEOLFormatForm(const char* const data, size_t length, EolType defvalue = EolType::osdefault)
	{
		assert(length == 0 || (data != nullptr && "invalid buffer for getEOLFormatForm()"));

		for (size_t i = 0; i != length; ++i)
		{
			if (data[i] == CR)
			{
				if (i + 1 < length && data[i + 1] == LF)
					return EolType::windows;

				return EolType::macos;
			}

			if (data[i] == LF)
				return EolType::unix;
		}

		return defvalue; // fallback unknown
	}

	// local helper to get the current system time in milliseconds since Unix epoch (January 1, 1970)
	[[maybe_unused]] static ULONGLONG GetUnixSysTimeInMilliseconds()
	{
		FILETIME ft;
		::GetSystemTimeAsFileTime(&ft); // 100-nanosecond intervals since January 1, 1601 (UTC)
		ULONGLONG ullTime = (static_cast<ULONGLONG>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
		constexpr ULONGLONG EPOCH_DIFF = 116444736000000000ULL; // difference between Jan 1, 1601 and Jan 1, 1970 in 100-ns intervals
		return (ullTime - EPOCH_DIFF) / 10000; // subtract the diff and convert to milliseconds
	}
} // anonymous namespace

using namespace std;

Buffer::Buffer(FileManager * pManager, BufferID id, Document doc, DocFileStatus type, const wchar_t *fileName, bool isLargeFile)
	// type must be either DOC_REGULAR or DOC_UNNAMED
	: _pManager(pManager) , _id(id), _doc(doc), _lang(L_TEXT), _isLargeFile(isLargeFile)
{
	NppParameters& nppParamInst = NppParameters::getInstance();
	const NewDocDefaultSettings& ndds = (nppParamInst.getNppGUI()).getNewDocDefaultSettings();

	_eolFormat = ndds._format;
	_unicodeMode = ndds._unicodeMode;
	_encoding = ndds._codepage;
	if (_encoding != -1)
		_unicodeMode = uniUTF8_NoBOM;

	_currentStatus = type;

	if (nppParamInst.getNppGUI()._isFullReadOnly || nppParamInst.getNppGUI()._isFullReadOnlySavingForbidden)
		_isUserReadOnly = true; // preset for the FileManager loadFile(), newEmptyDocument() and bufferFromDocument() funcs

	setFileName(fileName);
	updateTimeStamp();
	checkFileState();

	// reset after initialization
	_canNotify = true;

	if (nppParamInst.getNativeLangSpeaker()->isRTL() && nppParamInst.getNativeLangSpeaker()->isEditZoneRTL())
		_isRTL = true;

	// default word wrap, except for a large file: due to the performance issue, the Word Wrap feature will be disabled
	_isWordWrap = nppParamInst.getSVP()._doWrapByDefault && !(isLargeFile && nppParamInst.getNppGUI()._largeFileRestriction._deactivateWordWrap);
}


void Buffer::doNotify(int mask)
{
	if (_canNotify)
	{
		assert(_pManager != nullptr);
		_pManager->beNotifiedOfBufferChange(this, mask);
	}
}


void Buffer::setDirty(bool dirty)
{
	_isDirty = dirty;
	doNotify(BufferChangeDirty);
}


void Buffer::setEncoding(int encoding)
{
	_encoding = encoding;
	doNotify(BufferChangeUnicode | BufferChangeDirty);
}


void Buffer::setUnicodeMode(UniMode mode)
{
	_unicodeMode = mode;
	doNotify(BufferChangeUnicode | BufferChangeDirty);
}


void Buffer::setLangType(LangType lang, const wchar_t* userLangName)
{
	auto langVal = static_cast<int>(lang);
	if (langVal < L_TEXT)
		return;

	if (lang == _lang && lang != L_USER)
		return;

	_lang = lang;
	if (_lang == L_USER)
		_userLangExt = userLangName;
	else if (_lang == L_ASCII)
		_encoding = NPP_CP_DOS_437;

	_needLexer = true;	//change of lang means lexern needs updating
	doNotify(BufferChangeLanguage | BufferChangeLexing);
}


void Buffer::updateTimeStamp()
{
	FILETIME timeStampLive {};

	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
	bool bWorkerThreadTerminated = true;
	DWORD dwWin32ApiError = NO_ERROR;
	BOOL bGetFileAttributesExSucceeded = getFileAttributesExWithTimeout(_fullPathName.c_str(), &attributes, 0, &bWorkerThreadTerminated, &dwWin32ApiError);
	if (bGetFileAttributesExSucceeded && (attributes.dwFileAttributes != INVALID_FILE_ATTRIBUTES) && !(attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
	{
		timeStampLive = attributes.ftLastWriteTime;
	}
	else
	{
		if (_currentStatus != DOC_UNNAMED)
		{
			NppParameters& nppParam = NppParameters::getInstance();
			if (nppParam.doNppLogNetworkDriveIssue())
			{
				wstring issueFn = nppLogNetworkDriveIssue;
				issueFn += L".log";
				wstring nppIssueLog = nppParam.getUserPath();
				pathAppend(nppIssueLog, issueFn);
				std::string msg = wstring2string(_fullPathName, CP_UTF8);
				msg += "  in Buffer::updateTimeStamp(), getFileAttributesExWithTimeout returned ";
				if (bGetFileAttributesExSucceeded)
					msg += "TRUE";
				else
					msg += "FALSE";

				if (bWorkerThreadTerminated)
				{
					msg += ", its worker thread had to be forcefully terminated due to timeout reached!";
				}
				else
				{
					msg += ", its worker thread finished successfully within the timeout given, ";
					if (attributes.dwFileAttributes == INVALID_FILE_ATTRIBUTES)
						msg += "dwFileAttributes == INVALID_FILE_ATTRIBUTES ! (WIN32API Error Code: " + std::to_string(dwWin32ApiError) + ")";
					else
						msg += "dwFileAttributes has the FILE_ATTRIBUTE_DIRECTORY flag set!";
				}
				writeLog(nppIssueLog.c_str(), msg.c_str());
			}
		}

		// if getting timestamp operation fails, no timestamp to compare then no need to continue
		return;
	}

	LONG res = CompareFileTime(&_timeStamp, &timeStampLive);

	if (res == -1 || res == 1)
	// (res == -1) => timeStampLive is later, it means the file has been modified outside of Notepad++ - usual case
	// 
	// (res == 1) => timeStampLive (get directly from the file on disk) is earlier than buffer's timestamp - unusual case
	//               It can happen when user copies a backup of editing file somewhere-else firstly, then modifies the editing file in Notepad++ and saves it.
	//               Now user copies the backup back to erase the modified editing file outside Notepad++ (via Explorer).
	{
		NppParameters& nppParam = NppParameters::getInstance();
		if (nppParam.doNppLogNetworkDriveIssue())
		{
			char buf[1024]{};
			if (res == 1)
			{
				sprintf_s(buf, _countof(buf) - 1, "  in updateTimeStamp(): timeStampLive (%lu/%lu) < _timeStamp (%lu/%lu)",
					timeStampLive.dwLowDateTime, timeStampLive.dwHighDateTime, _timeStamp.dwLowDateTime, _timeStamp.dwHighDateTime);
			}
			else
			{
				// usual case, uncomment if needed to log too
				//sprintf_s(buf, _countof(buf) - 1, "  in updateTimeStamp(): timeStampLive (%lu/%lu) > _timeStamp (%lu/%lu)",
				//	timeStampLive.dwLowDateTime, timeStampLive.dwHighDateTime, _timeStamp.dwLowDateTime, _timeStamp.dwHighDateTime);
			}

			if (buf[0] != '\0')
			{
				wstring issueFn = nppLogNetworkDriveIssue;
				issueFn += L".log";
				wstring nppIssueLog = nppParam.getUserPath();
				pathAppend(nppIssueLog, issueFn);
				std::string msg = wstring2string(_fullPathName, CP_UTF8);
				msg += buf;
				writeLog(nppIssueLog.c_str(), msg.c_str());
			}
		}

		_timeStamp = timeStampLive;
		doNotify(BufferChangeTimestamp);
	}
	// else (res == 0) => nothing to change
}


// Set full path file name in buffer object,
// and determine its language by its extension.
void Buffer::setFileName(const wchar_t *fn)
{
	NppParameters& nppParamInst = NppParameters::getInstance();
	if (_fullPathName == fn)
	{
		updateTimeStamp();
		doNotify(BufferChangeTimestamp);
		return;
	}

	_fullPathName = fn;
	_fileName = PathFindFileName(_fullPathName.c_str());

	const UINT tabCompactLabelLen = nppParamInst.getNbTabCompactLabelLen();
	if ((tabCompactLabelLen == 0) || (static_cast<UINT>(wcslen(_fileName)) <= tabCompactLabelLen))
	{
		_compactFileName = _fileName;
	}
	else
	{
		_compactFileName.resize(tabCompactLabelLen + 1, L'\0');
		if (!::PathCompactPathExW(_compactFileName.data(), _fileName, static_cast<UINT>(_compactFileName.size()), 0))
		{
			// compacting failed, use the original instead
			_compactFileName = _fileName;
		}
	}

	_isFromNetwork = PathIsNetworkPath(fn);

	// for _lang
	LangType determinedLang = L_TEXT;
	wchar_t *ext = PathFindExtension(_fullPathName.c_str());
	if (*ext == '.') // extension found
	{
		ext += 1;

		// Define User Lang firstly
		const wchar_t* langName = nppParamInst.getUserDefinedLangNameFromExt(ext, _fileName);
		if (langName)
		{
			determinedLang = L_USER;
			_userLangExt = langName;
		}
		else // if it's not user lang, then check if it's supported lang
		{
			_userLangExt.clear();
			determinedLang = nppParamInst.getLangFromExt(ext);
		}
	}

	if (determinedLang == L_TEXT)	// language can probably be refined
	{
		if ((_wcsicmp(_fileName, L"makefile") == 0) || (_wcsicmp(_fileName, L"GNUmakefile") == 0))
			determinedLang = L_MAKEFILE;
		else if (_wcsicmp(_fileName, L"CmakeLists.txt") == 0)
			determinedLang = L_CMAKE;
		else if ((_wcsicmp(_fileName, L"SConstruct") == 0) || (_wcsicmp(_fileName, L"SConscript") == 0) || (_wcsicmp(_fileName, L"wscript") == 0))
			determinedLang = L_PYTHON;
		else if ((_wcsicmp(_fileName, L"Rakefile") == 0) || (_wcsicmp(_fileName, L"Vagrantfile") == 0))
			determinedLang = L_RUBY;
		else if ((_wcsicmp(_fileName, L"crontab") == 0) || (_wcsicmp(_fileName, L"PKGBUILD") == 0) || (_wcsicmp(_fileName, L"APKBUILD") == 0))
			determinedLang = L_BASH;
	}

	updateTimeStamp();

	BufferStatusInfo lang2Change = BufferChangeNone;
	if (!_hasLangBeenSetFromMenu && (determinedLang != _lang || _lang == L_USER))
	{
		if (_isLargeFile)
		{
			_lang = L_TEXT;
		}
		else
		{
			_lang = determinedLang;
			lang2Change = BufferChangeLanguage;
		}
	}

	doNotify(BufferChangeFilename | BufferChangeTimestamp | lang2Change);
}

void Buffer::normalizeTabName(wstring& tabName)
{
	if (!tabName.empty())
	{
		// remove leading/trailing spaces
		trim(tabName);

		// remove invalid characters
		wstring tempStr;
		for (wchar_t ch : tabName)
		{
			bool isInvalid = false;
			for (const wchar_t* p = fileNameInvalidChars; *p != L'\0'; ++p)
			{
				if (ch == *p)
				{
					isInvalid = true;
					break;
				}
			}

			if (!isInvalid)
				tempStr += ch;
		}
		tabName = tempStr;

		// restrict length
		if (tabName.length() >= langNameLenMax - 1)
		{
			tempStr = tabName.substr(0, langNameLenMax - 1);
			tabName = tempStr;
		}

		// remove leading/trailing spaces again
		trim(tabName);
	}
}

void Buffer::refreshCompactFileName()
{
	if (!_fileName)
	{
		_compactFileName = L"";
	}
	else
	{
		const UINT tabCompactLabelLen = NppParameters::getInstance().getNbTabCompactLabelLen();
		if ((tabCompactLabelLen == 0) || (static_cast<UINT>(lstrlenW(_fileName)) <= tabCompactLabelLen))
		{
			_compactFileName = _fileName;
		}
		else
		{
			_compactFileName.resize(tabCompactLabelLen + 1, L'\0');
			if (!::PathCompactPathExW(_compactFileName.data(), _fileName, static_cast<UINT>(_compactFileName.size()), 0))
			{
				// compacting failed, use the original instead
				_compactFileName = _fileName;
			}
		}
	}

	doNotify(BufferChangeFilename);
}

// Worker for Buffer::checkFileStateAsync(): performs the (potentially blocking) file
// system query off the UI thread and posts the result back to the UI thread
static DWORD WINAPI checkFileStateWorker(void* param)
{
	CheckFileStateResult* result = static_cast<CheckFileStateResult*>(param);

	// The 3-second timeout (DEFAULT_MILLISEC) still bounds a hung network lookup
	result->_succeeded = getFileAttributesExWithTimeout(result->_path.c_str(), &result->_attributes, 0, &result->_timeoutReached, &result->_win32ApiError);

#ifndef	_WIN64
	bool fileExists = (result->_succeeded && (result->_attributes.dwFileAttributes != INVALID_FILE_ATTRIBUTES) && !(result->_attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY));
	bool isWow64Off = false;
	if (!fileExists)
	{
		NppParameters::getInstance().safeWow64EnableWow64FsRedirection(FALSE);
		isWow64Off = true;

		result->_succeeded = getFileAttributesExWithTimeout(result->_path.c_str(), &result->_attributes, 0, &result->_timeoutReached, &result->_win32ApiError);
		fileExists = (result->_succeeded && (result->_attributes.dwFileAttributes != INVALID_FILE_ATTRIBUTES) && !(result->_attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY));
	}
#endif

	// The UI thread owns (and frees) 'result' when it processes the message
	if (::IsWindow(Notepad_plus_Window::gNppHWND))
		::PostMessage(Notepad_plus_Window::gNppHWND, NPPM_INTERNAL_CHECKFILESTATE_RESULT, 0, reinterpret_cast<LPARAM>(result));
	else
		delete result;	// the window is gone (e.g. NPP is exiting)

#ifndef	_WIN64
	if (isWow64Off)
	{
		NppParameters::getInstance().safeWow64EnableWow64FsRedirection(TRUE);
	}
#endif

	return ERROR_SUCCESS;
}

bool Buffer::checkFileState() // returns true if the status has been changed (it can change into DOC_REGULAR too). false otherwise
{
	// 1. Unsaved document cannot change by environment
	// 2. Monitoring is sent by NPPM_INTERNAL_RELOADSCROLLTOEND
	// So no need to check file status for both the above cases
	if (_currentStatus == DOC_UNNAMED || isMonitoringOn())
		return false;

	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
	bool bWorkerThreadTerminated = true;
	DWORD dwWin32ApiError = NO_ERROR;
	BOOL bGetFileAttributesExSucceeded = getFileAttributesExWithTimeout(_fullPathName.c_str(), &attributes, 0, &bWorkerThreadTerminated, &dwWin32ApiError);

#ifndef	_WIN64
	bool fileExists = (bGetFileAttributesExSucceeded && (attributes.dwFileAttributes != INVALID_FILE_ATTRIBUTES) && !(attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY));
	bool isWow64Off = false;
	if (!fileExists)
	{
		nppParam.safeWow64EnableWow64FsRedirection(FALSE);
		isWow64Off = true;

		bGetFileAttributesExSucceeded = getFileAttributesExWithTimeout(_fullPathName.c_str(), &attributes, 0, &bWorkerThreadTerminated, &dwWin32ApiError);
	}
#endif

	const bool isOK = applyFileStateCheckResult(_fullPathName, bGetFileAttributesExSucceeded, attributes, bWorkerThreadTerminated, dwWin32ApiError);

#ifndef	_WIN64
	if (isWow64Off)
	{
		NppParameters::getInstance().safeWow64EnableWow64FsRedirection(TRUE);
	}
#endif

	return isOK;
}

bool Buffer::applyFileStateCheckResult(const std::wstring& pathQueried, BOOL bGetFileAttributesExSucceeded, const WIN32_FILE_ATTRIBUTE_DATA& attributes, bool bWorkerThreadTerminated, DWORD dwWin32ApiError)
{
	// Clear the coalescing gate (UI thread only) and discard a stale result
	// (the file was renamed while the check was in flight)
	_isFileStateCheckInProgress = false;
	if (_wcsicmp(pathQueried.c_str(), _fullPathName.c_str()) != 0)
		return false;

	const bool fileExists = (bGetFileAttributesExSucceeded && (attributes.dwFileAttributes != INVALID_FILE_ATTRIBUTES) && !(attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY));

	NppParameters& nppParam = NppParameters::getInstance();

	if (!fileExists && nppParam.doNppLogNetworkDriveIssue())
	{
		wstring issueFn = nppLogNetworkDriveIssue;
		issueFn += L".log";
		wstring nppIssueLog = nppParam.getUserPath();
		pathAppend(nppIssueLog, issueFn);
		std::string msg = wstring2string(_fullPathName, CP_UTF8);
		msg += "  in Buffer::checkFileState(), getFileAttributesExWithTimeout returned ";
		if (bGetFileAttributesExSucceeded)
		{
			msg += "TRUE";
		}
		else
		{
			msg += "FALSE";
		}

		if (bWorkerThreadTerminated)
		{
			msg += ", its worker thread had to be forcefully terminated due to timeout reached!";
		}
		else
		{
			msg += ", its worker thread finished successfully within the timeout given, ";
			if (attributes.dwFileAttributes == INVALID_FILE_ATTRIBUTES)
				msg += "dwFileAttributes == INVALID_FILE_ATTRIBUTES ! (WIN32API Error Code: " + std::to_string(dwWin32ApiError) + ")";
			else
				msg += "dwFileAttributes has the FILE_ATTRIBUTE_DIRECTORY flag set!";
		}
		writeLog(nppIssueLog.c_str(), msg.c_str());
	}

	// A timed-out lookup (the worker thread had to be terminated) means the file state is unknown:
	// keep the current status instead of treating the file as deleted (issue #4307)
	if (bWorkerThreadTerminated)
		return false;

	bool isOK = false;
	if (_currentStatus == DOC_INACCESSIBLE && !fileExists)	//document is absent on its first load - we set readonly and not dirty, and make it be as document which has been deleted
	{
		_currentStatus = DOC_DELETED;//DOC_INACCESSIBLE;
		_isInaccessible = true;
		_isFileReadOnly = true;
		_isDirty = false;
		_timeStamp = {};
		doNotify(BufferChangeStatus | BufferChangeReadonly | BufferChangeTimestamp);
		isOK = true;
	}
	else if (_currentStatus != DOC_DELETED && !fileExists)	//document has been deleted
	{
		_currentStatus = DOC_DELETED;
		int mask = BufferChangeStatus | BufferChangeTimestamp;
		if (_isFileReadOnly)	//readonly status only actually changes if it was readonly before
		{
			_isFileReadOnly = false;
			mask |= BufferChangeReadonly;
		}
		_isDirty = true;	//dirty since no match with filesystem
		_timeStamp = {};
		doNotify(mask);
		isOK = true;
	}
	else if (_currentStatus == DOC_DELETED && fileExists) //document has returned from its grave
	{
		// fileExists==true here means that we can use the previously obtained attributes safely
		_isFileReadOnly = attributes.dwFileAttributes & FILE_ATTRIBUTE_READONLY;
		_currentStatus = DOC_MODIFIED;
		_timeStamp = attributes.ftLastWriteTime;
		if (_reloadFromDiskRequestGuard.try_lock())
		{
			doNotify(BufferChangeStatus | BufferChangeReadonly | BufferChangeTimestamp);
			_reloadFromDiskRequestGuard.unlock();
		}
		isOK = true;
	}
	else if (bGetFileAttributesExSucceeded)
	{
		int mask = 0;	//status always 'changes', even if from modified to modified
		bool isFileReadOnly = attributes.dwFileAttributes & FILE_ATTRIBUTE_READONLY;
		if (isFileReadOnly != _isFileReadOnly)
		{
			_isFileReadOnly = isFileReadOnly;
			mask |= BufferChangeReadonly;
		}

		LONG res = CompareFileTime(&_timeStamp, &attributes.ftLastWriteTime);
		if (res == -1 || res == 1)
			// (res == -1) => attributes.ftLastWriteTime is later, it means the file has been modified outside of Notepad++ - usual case
			// 
			// (res == 1)  => The timestamp get directly from the file on disk is earlier than buffer's timestamp - unusual case
			//                It can happen when user copies a backup of editing file somewhere-else firstly, then modifies the editing file in Notepad++ and saves it.
			//                Now user copies the backup back to erase the modified editing file outside Notepad++ (via Explorer).
		{
			if (nppParam.doNppLogNetworkDriveIssue())
			{
				char buf[1024]{};
				if (res == 1)
				{
					sprintf_s(buf, _countof(buf) - 1, "  in checkFileState(): attributes.ftLastWriteTime (%lu/%lu) < _timeStamp (%lu/%lu)",
						attributes.ftLastWriteTime.dwLowDateTime, attributes.ftLastWriteTime.dwHighDateTime, _timeStamp.dwLowDateTime, _timeStamp.dwHighDateTime);
				}
				else
				{
					// usual state after a file modification, uncomment if needed to log too
					//sprintf_s(buf, _countof(buf) - 1, "  in checkFileState(): attributes.ftLastWriteTime (%lu/%lu) > _timeStamp (%lu/%lu)",
					//	attributes.ftLastWriteTime.dwLowDateTime, attributes.ftLastWriteTime.dwHighDateTime, _timeStamp.dwLowDateTime, _timeStamp.dwHighDateTime);
				}

				if (buf[0] != '\0')
				{
					wstring issueFn = nppLogNetworkDriveIssue;
					issueFn += L".log";
					wstring nppIssueLog = nppParam.getUserPath();
					pathAppend(nppIssueLog, issueFn);
					std::string msg = wstring2string(_fullPathName, CP_UTF8);
					msg += buf;
					writeLog(nppIssueLog.c_str(), msg.c_str());
				}
			}

			_timeStamp = attributes.ftLastWriteTime;
			mask |= BufferChangeTimestamp;
			_currentStatus = DOC_MODIFIED;
			mask |= BufferChangeStatus;	//status always 'changes', even if from modified to modified
		}
		// else res == 0 => nothing to change

		if (mask != 0 && _reloadFromDiskRequestGuard.try_lock())
		{
			doNotify(mask);
			_reloadFromDiskRequestGuard.unlock();
			isOK = true;
		}
	}

	return isOK;
}

bool Buffer::checkFileStateAsync()
{
	// Same early-outs as checkFileState(); plus: coalesce if a check is already in flight
	if (_currentStatus == DOC_UNNAMED || isMonitoringOn() || _isFileStateCheckInProgress)
		return false;

	_isFileStateCheckInProgress = true;

	// Capture the path on the UI thread: the worker must not read _fullPathName concurrently
	CheckFileStateResult* result = new CheckFileStateResult;
	result->_bufferID = _id;
	result->_path = _fullPathName;

	HANDLE hThread = ::CreateThread(nullptr, 0, checkFileStateWorker, result, 0, nullptr);
	if (!hThread)
	{
		delete result;
		_isFileStateCheckInProgress = false;
		return false;
	}
	::CloseHandle(hThread);
	return true;
}

void Buffer::reload()
{
	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
	if (GetFileAttributesEx(_fullPathName.c_str(), GetFileExInfoStandard, &attributes) != 0)
	{
		_timeStamp = attributes.ftLastWriteTime;
		_currentStatus = DOC_NEEDRELOAD;
		doNotify(BufferChangeTimestamp | BufferChangeStatus);
	}
}

int64_t Buffer::getFileLength() const
{
	if (_currentStatus == DOC_UNNAMED)
		return -1;

	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
	if (GetFileAttributesEx(_fullPathName.c_str(), GetFileExInfoStandard, &attributes) != 0)
	{
		LARGE_INTEGER size{};
		size.LowPart = attributes.nFileSizeLow;
		size.HighPart = attributes.nFileSizeHigh;
		return size.QuadPart;
	}
	return -1;
}

wstring Buffer::getTimeString(FILETIME rawtime) const
{
	wstring result;
	SYSTEMTIME utcSystemTime, localSystemTime;
	FileTimeToSystemTime(&rawtime, &utcSystemTime);
	SystemTimeToTzSpecificLocalTime(nullptr, &utcSystemTime, &localSystemTime);

	const size_t dateTimeStrLen = 256;
	wchar_t bufDate[dateTimeStrLen] = { '\0' };
	GetDateFormat(LOCALE_USER_DEFAULT, 0, &localSystemTime, nullptr, bufDate, dateTimeStrLen);
	result += bufDate;
	result += ' ';

	wchar_t bufTime[dateTimeStrLen] = { '\0' };
	GetTimeFormat(LOCALE_USER_DEFAULT, 0, &localSystemTime, nullptr, bufTime, dateTimeStrLen);
	result += bufTime;

	return result;
}

wstring Buffer::getFileTime(fileTimeType ftt) const
{
	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
	if (GetFileAttributesEx(_currentStatus == DOC_UNNAMED ? _backupFileName.c_str() : _fullPathName.c_str(), GetFileExInfoStandard, &attributes) != 0)
	{
		FILETIME rawtime;
		switch (ftt)
		{
			case ft_created:
				rawtime = attributes.ftCreationTime;
				break;
			case ft_modified:
				rawtime = attributes.ftLastWriteTime;
				break;
			default:
				rawtime = attributes.ftLastAccessTime;
				break;
		}

		return getTimeString(rawtime);
	}

	return L"";
}


void Buffer::setPosition(const Position & pos, const ScintillaEditView * identifier)
{
	int index = indexOfReference(identifier);
	if (index == -1)
		return;
	_positions[index] = pos;
}


Position& Buffer::getPosition(const ScintillaEditView* identifier)
{
	int index = indexOfReference(identifier);
	return _positions.at(index);
}


void Buffer::setHeaderLineState(const std::vector<size_t> & folds, ScintillaEditView * identifier)
{
	int index = indexOfReference(identifier);
	if (index == -1)
		return;

	//deep copy
	std::vector<size_t> & local = _foldStates[index];
	local.clear();
	size_t size = folds.size();
	for (size_t i = 0; i < size; ++i)
		local.push_back(folds[i]);
}


const std::vector<size_t> & Buffer::getHeaderLineState(const ScintillaEditView * identifier) const
{
	int index = indexOfReference(identifier);
	return _foldStates.at(index);
}


Lang * Buffer::getCurrentLang() const
{
	NppParameters& nppParam = NppParameters::getInstance();
	int i = 0;
	Lang *l = nppParam.getLangFromIndex(i);
	++i;
	while (l)
	{
		if (l->_langID == _lang)
			return l;

		l = nppParam.getLangFromIndex(i);
		++i;
	}
	return nullptr;
}


int Buffer::indexOfReference(const ScintillaEditView * identifier) const
{
	size_t size = _referees.size();
	for (size_t i = 0; i < size; ++i)
	{
		if (_referees[i] == identifier)
			return static_cast<int>(i);
	}
	return -1;	//not found
}


int Buffer::addReference(ScintillaEditView * identifier)
{
	if (indexOfReference(identifier) != -1)
		return _references;

	_referees.push_back(identifier);
	_positions.push_back(Position());
	_foldStates.push_back(std::vector<size_t>());
	++_references;
	return _references;
}


int Buffer::removeReference(const ScintillaEditView * identifier)
{
	int indexToPop = indexOfReference(identifier);
	if (indexToPop == -1)
		return _references;

	_referees.erase(_referees.begin() + indexToPop);
	_positions.erase(_positions.begin() + indexToPop);
	_foldStates.erase(_foldStates.begin() + indexToPop);
	_references--;
	return _references;
}


void Buffer::setHideLineChanged(bool isHide, size_t location)
{
	//First run through all docs without removing markers
	for (int i = 0; i < _references; ++i)
		_referees.at(i)->notifyHidelineMarkers(this, isHide, location, false); // (i == _references-1));

	if (!isHide) // no deleting if hiding lines
	{
		//Then all docs to remove markers.
		for (int i = 0; i < _references; ++i)
			_referees.at(i)->notifyHidelineMarkers(this, isHide, location, true);
	}
}


void Buffer::setDeferredReload() // triggers a reload on the next Document access
{
	_isDirty = false;	//when reloading, just set to false, since it should be marked as clean
	_needReloading = true;
	doNotify(BufferChangeDirty);
}

bool Buffer::allowBraceMach() const
{
	const NppGUI& nppGui = NppParameters::getInstance().getNppGUI();
	return (!_isLargeFile || nppGui._largeFileRestriction._allowBraceMatch) || !nppGui._largeFileRestriction._isEnabled;
}

bool Buffer::allowAutoCompletion() const
{
	const NppGUI& nppGui = NppParameters::getInstance().getNppGUI();
	return (!_isLargeFile || nppGui._largeFileRestriction._allowAutoCompletion) || !nppGui._largeFileRestriction._isEnabled;
}

bool Buffer::allowSmartHilite() const
{
	const NppGUI& nppGui = NppParameters::getInstance().getNppGUI();
	return (!_isLargeFile || nppGui._largeFileRestriction._allowSmartHilite) || !nppGui._largeFileRestriction._isEnabled;
}

bool Buffer::allowClickableLink() const
{
	const NppGUI& nppGui = NppParameters::getInstance().getNppGUI();
	return (!_isLargeFile || nppGui._largeFileRestriction._allowClickableLink) || !nppGui._largeFileRestriction._isEnabled;
}

void Buffer::setUserReadOnly(bool ro)
{
	if (ro != true && NppParameters::getInstance().getNppGUI()._isFullReadOnlySavingForbidden)
		return; // full read-only saving forbidden mode active, refuse to cease the R/O state

	_isUserReadOnly = ro;
	doNotify(BufferChangeReadonly);
}


//filemanager

FileManager::~FileManager()
{
	for (std::vector<Buffer *>::iterator it = _buffers.begin(), end = _buffers.end(); it != end; ++it)
	{
		delete *it;
	}
}

void FileManager::init(Notepad_plus * pNotepadPlus, ScintillaEditView * pscratchTilla)
{
	_pNotepadPlus = pNotepadPlus;
	_pscratchTilla = pscratchTilla;
	_pscratchTilla->execute(SCI_SETUNDOCOLLECTION, false);	//don't store any undo information
	_scratchDocDefault = (Document)_pscratchTilla->execute(SCI_GETDOCPOINTER);
	_pscratchTilla->execute(SCI_ADDREFDOCUMENT, 0, _scratchDocDefault);
}

void FileManager::checkFilesystemChanges(bool bCheckOnlyCurrentBuffer)
{
	if (bCheckOnlyCurrentBuffer)
	{
		Buffer* buffer = _pNotepadPlus->getCurrentBuffer();
		buffer->checkFileStateAsync();

		// If the 2nd view is visible, check for current file modification in the 2nd view as well
		if (_pNotepadPlus->viewVisible(_pNotepadPlus->otherView()))
		{
			ScintillaEditView* pOtherView = _pNotepadPlus->getInactiveScintView();

			Buffer* bufOnOtherView = pOtherView->getCurrentBuffer();
			bool reload = bufOnOtherView->getNeedReload();
			if (!reload)
	bufOnOtherView->checkFileStateAsync();
		}
	}
	else
	{
		for (int i = int(_nbBufs) - 1; i >= 0; i--)
		{
			if (i >= int(_nbBufs))
			{
				if (_nbBufs == 0)
					return;

				i = int(_nbBufs) - 1;
			}
			_buffers[i]->checkFileStateAsync();	//something has changed. Triggers update automatically
		}
	}
}

size_t FileManager::getNbDirtyBuffers() const
{
	size_t nb_dirtyBufs = 0;
	for (size_t i = 0; i < _nbBufs; ++i)
	{
		if (_buffers[i]->_isDirty)
			++nb_dirtyBufs;
	}
	return nb_dirtyBufs;
}

int FileManager::getBufferIndexByID(BufferID id)
{
	for (size_t i = 0; i < _nbBufs; ++i)
	{
		if (_buffers[i]->_id == id)
			return static_cast<int>(i);
	}
	return -1;
}

Buffer* FileManager::getBufferByIndex(size_t index)
{
	if (index >= _buffers.size())
		return nullptr;
	return _buffers.at(index);
}


void FileManager::beNotifiedOfBufferChange(Buffer* theBuf, int mask)
{
	_pNotepadPlus->notifyBufferChanged(theBuf, mask);
}


void FileManager::addBufferReference(BufferID buffer, ScintillaEditView * identifier)
{
	Buffer* buf = getBufferByID(buffer);
	buf->addReference(identifier);
}


void FileManager::closeBuffer(BufferID id, const ScintillaEditView* identifier)
{
	int index = getBufferIndexByID(id);
	Buffer* buf = getBufferByIndex(index);

	int refs = buf->removeReference(identifier);

	if (!refs) // buffer can be deallocated
	{
		_pscratchTilla->execute(SCI_RELEASEDOCUMENT, 0, buf->_doc);	//release for FileManager, Document is now gone
		_buffers.erase(_buffers.begin() + index);
		delete buf;
		_nbBufs--;
	}
}


void FileManager::releaseAllDocuments()
{
	// documents still shown in a view are freed when that view is destroyed
	for (Buffer* buf : _buffers)
	{
		_pscratchTilla->execute(SCI_RELEASEDOCUMENT, 0, buf->_doc);
		buf->_doc = 0;
	}
	_pscratchTilla->execute(SCI_RELEASEDOCUMENT, 0, _scratchDocDefault);
}


// backupFileName is sentinel of backup mode: if it's not NULL, then we use it (load it). Otherwise we use filename
BufferID FileManager::loadFile(const wchar_t* filename, Document doc, int encoding, const wchar_t* backupFileName, FILETIME fileNameTimestamp)
{
	if (!filename)
		return BUFFER_INVALID;

	//Get file size
	int64_t fileSize = -1;
	const wchar_t* pPath = filename;
	if (!doesFileExist(pPath))
	{
		pPath = backupFileName;
	}

	if (pPath)
	{
		WIN32_FILE_ATTRIBUTE_DATA attributes{};
		attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
		if (getFileAttributesExWithTimeout(pPath, &attributes))
		{
			LARGE_INTEGER size{};
			size.LowPart = attributes.nFileSizeLow;
			size.HighPart = attributes.nFileSizeHigh;

			fileSize = size.QuadPart;
		}
	}

	if (fileSize == -1)
	{
		// we cannot continue (or Scintilla will throw SC_STATUS_FAILURE in the loadFileData later)
		// - no error message here as this can be also a dir with files to open or globbing attempt
		return BUFFER_INVALID;
	}

	// * the auto-completion feature will be disabled for large files
	// * the session snapshots and periodic backups feature will be disabled for large files
	// * the backups on save feature will be disabled for large files
	const NppGUI& nppGui = NppParameters::getInstance().getNppGUI();
	bool isLargeFile = false;
	if (nppGui._largeFileRestriction._isEnabled)
		isLargeFile = fileSize >= nppGui._largeFileRestriction._largeFileSizeDefInByte;

	bool ownDoc = false;
	if (!doc)
	{
		// if file exceeds the _largeFileSizeDefInByte, disable the Scintilla styling (results in half memory consumption)
		doc = static_cast<Document>(_pscratchTilla->execute(SCI_CREATEDOCUMENT, 0,
			isLargeFile ? SC_DOCUMENTOPTION_STYLES_NONE | SC_DOCUMENTOPTION_TEXT_LARGE : SC_DOCUMENTOPTION_TEXT_LARGE));
		ownDoc = true;
	}

	wchar_t fullpath[MAX_PATH] = { 0 };
	if (isWin32NamespacePrefixedFileName(filename)) // This function checks for the \\?\ prefix
	{
		// use directly the raw file name, skip the GetFullPathName WINAPI
		wcsncpy_s(fullpath, _countof(fullpath), filename, _TRUNCATE);
	}
	else
	{
		::GetFullPathName(filename, MAX_PATH, fullpath, NULL);
		if (wcschr(fullpath, '~'))
		{
			::GetLongPathName(fullpath, fullpath, MAX_PATH);
		}
	}

	bool isSnapshotMode = (backupFileName != NULL) && doesFileExist(backupFileName);
	if (isSnapshotMode && !doesFileExist(fullpath)) // if backup mode and fullpath doesn't exist, we guess is UNTITLED
	{
		wcscpy_s(fullpath, MAX_PATH, filename); // we restore fullpath with filename, in our case is "new  #"
	}

	Utf8_16_Read UnicodeConvertor;	//declare here so we can get information after loading is done

	char* data = new char[blockSize + 8]; // +8 for incomplete multibyte char

	LoadedFileFormat loadedFileFormat;
	loadedFileFormat._encoding = encoding;
	loadedFileFormat._eolFormat = EolType::unknown;
	loadedFileFormat._language = L_TEXT;

	bool loadRes = loadFileData(doc, fileSize, backupFileName ? backupFileName : fullpath, data, &UnicodeConvertor, loadedFileFormat);

	delete[] data;

	if (loadRes)
	{
		Buffer* newBuf = new Buffer(this, _nextBufferID, doc, DOC_REGULAR, fullpath, isLargeFile);
		BufferID id = newBuf;
		newBuf->_id = id;

		if (backupFileName != NULL)
		{
			newBuf->_backupFileName = backupFileName;
			if (!doesFileExist(fullpath))
			{
				newBuf->_currentStatus = DOC_UNNAMED;
				newBuf->setTabCreatedTimeStringFromBakFile();
			}
		}

		const FILETIME zeroTimeStamp = {};
		LONG res = CompareFileTime(&fileNameTimestamp, &zeroTimeStamp);
		if (res != 0) // res == 1 or res == -1
			newBuf->_timeStamp = fileNameTimestamp;

		// restore the encoding (ANSI based) while opening the existing file
		if (newBuf->_lang == L_ASCII)
			newBuf->setEncoding(NPP_CP_DOS_437);
		else
			newBuf->setEncoding(-1);

		// if not a large file, no file extension, and the language has been detected,  we use the detected value
		if (!newBuf->_isLargeFile && ((newBuf->getLangType() == L_TEXT) && (loadedFileFormat._language != L_TEXT)))
			newBuf->setLangType(loadedFileFormat._language);

		setLoadedBufferEncodingAndEol(newBuf, UnicodeConvertor, loadedFileFormat._encoding, loadedFileFormat._eolFormat);

		_buffers.push_back(newBuf);
		++_nbBufs;

		//determine buffer properties
		++_nextBufferID;
		return id;
	}
	else //failed loading, release document
	{
		if (ownDoc)
			_pscratchTilla->execute(SCI_RELEASEDOCUMENT, 0, doc);	//Failure, so release document
		return BUFFER_INVALID;
	}
}


bool FileManager::reloadBuffer(BufferID id)
{
	Buffer* buf = getBufferByID(id);
	Document doc = buf->getDocument();
	Utf8_16_Read unicodeConvertor;

	LoadedFileFormat loadedFileFormat;
	loadedFileFormat._encoding = buf->getEncoding();
	loadedFileFormat._eolFormat = EolType::unknown;
	loadedFileFormat._language = buf->getLangType();

	buf->setLoadedDirty(false);	// Since the buffer will be reloaded from the disk, and it will be clean (not dirty), we can set _isLoadedDirty false safetly.
								// Set _isLoadedDirty false before calling "_pscratchTilla->execute(SCI_CLEARALL);" in loadFileData() to avoid setDirty in SCN_SAVEPOINTREACHED / SCN_SAVEPOINTLEFT

	//Get file size
	int64_t fileSize = 0;
	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
	getFileAttributesExWithTimeout(buf->getFullPathName(), &attributes);
	if (attributes.dwFileAttributes == INVALID_FILE_ATTRIBUTES)
	{
		return false;
	}
	else
	{
		LARGE_INTEGER size{};
		size.LowPart = attributes.nFileSizeLow;
		size.HighPart = attributes.nFileSizeHigh;

		fileSize = size.QuadPart;
	}

	
	char* data = new char[blockSize + 8]; // +8 for incomplete multibyte char

	buf->_canNotify = false;	//disable notify during file load, we don't want dirty status to be triggered
	bool res = loadFileData(doc, fileSize, buf->getFullPathName(), data, &unicodeConvertor, loadedFileFormat);
	buf->_canNotify = true;

	delete[] data;

	if (res)
	{
		// now we are synchronized with the file on disk, so reset relevant flags
		buf->setUnsync(false);
		buf->setDirty(false); // if the _isUnsync was true before the reloading, the _isDirty had been set to true somehow in the loadFileData()

		buf->setSavePointDirty(false);

		setLoadedBufferEncodingAndEol(buf, unicodeConvertor, loadedFileFormat._encoding, loadedFileFormat._eolFormat);
	}

	return res;
}


void FileManager::setLoadedBufferEncodingAndEol(Buffer* buf, const Utf8_16_Read& unicodeConvertor, int encoding, EolType bkformat)
{
	int encoding2Set = encoding;
	UniMode unimode2Set = unicodeConvertor.getEncoding();
	resolveLoadedEncoding(encoding2Set, unimode2Set);

	buf->setEncoding(encoding2Set);
	buf->setUnicodeMode(unimode2Set);


	// Since the buffer will be reloaded from the disk, EOL might have been changed
	if (bkformat != EolType::unknown)
		buf->setEolFormat(bkformat);
}

void FileManager::resolveLoadedEncoding(int& encodingOut, UniMode& unicodeModeOut) const
{
	if (encodingOut == -1)
	{
		NppParameters& nppParamInst = NppParameters::getInstance();
		const NewDocDefaultSettings & ndds = (nppParamInst.getNppGUI()).getNewDocDefaultSettings();

		if (unicodeModeOut == uni7Bit)
			unicodeModeOut = (ndds._openAnsiAsUtf8) ? uniUTF8_NoBOM : uni8Bit;
	}
	else
	{
		// Test if encoding is set to UTF8 w/o BOM (usually for utf8 indicator of xml or html)
		encodingOut = ((encodingOut == SC_CP_UTF8) ? -1 : encodingOut);
		unicodeModeOut = uniUTF8_NoBOM;
	}
}


bool FileManager::reloadBufferDeferred(BufferID id)
{
	Buffer* buf = getBufferByID(id);
	buf->setDeferredReload();
	return true;
}

bool FileManager::deleteFile(BufferID id)
{
	if (id == BUFFER_INVALID)
		return false;

	const Buffer* buf = getBufferByID(id);
	wstring fileNamePath = buf->getFullPathName();
	if (!doesFileExist(fileNamePath.c_str()))
		return false;

	// Make sure to form a string with double '\0' terminator.
	fileNamePath.append(1, '\0');

	SHFILEOPSTRUCT fileOpStruct = {};
	fileOpStruct.hwnd = NULL;
	fileOpStruct.pFrom = fileNamePath.c_str();
	fileOpStruct.pTo = NULL;
	fileOpStruct.wFunc = FO_DELETE;
	fileOpStruct.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION; // FOF_NOCONFIRMATION - prevent possible redundant shell-dlg (Notepad++ uses its own delete-confirmation dlg)
	fileOpStruct.fAnyOperationsAborted = false;
	fileOpStruct.hNameMappings         = NULL;
	fileOpStruct.lpszProgressTitle     = NULL;

	return SHFileOperation(&fileOpStruct) == 0;
}


bool FileManager::moveFile(BufferID id, const wchar_t* newFileName)
{
	if (id == BUFFER_INVALID)
		return false;

	Buffer* buf = getBufferByID(id);
	const wchar_t* fileNamePath = buf->getFullPathName();
	if (!::MoveFileExW(fileNamePath, newFileName, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH))
	{
		if (::GetLastError() != ERROR_ACCESS_DENIED)
			return false;

		// ERROR_ACCESS_DENIED, try to move elevated
		// (notepad++.exe #UAC-MOVEFILE# original_file_path new_file_path)
		wstring strCmdLineParams = NPP_UAC_MOVEFILE_SIGN;
		strCmdLineParams += L" \"";
		strCmdLineParams += fileNamePath;
		strCmdLineParams += L"\" \"";
		strCmdLineParams += newFileName;
		strCmdLineParams += L"\"";
		DWORD dwNppUacOpError = invokeNppUacOp(strCmdLineParams);
		if (dwNppUacOpError != NO_ERROR)
			return false;
	}

	buf->setFileName(newFileName);
	return true;
}


/*
Specs and Algorithm of session snapshot & periodic backup system:
Notepad++ quits without asking for saving unsaved file.
It restores all the unsaved files and document as the states they left.

For existing file (c:\tmp\foo.h)
	- Open
	In the next session, Notepad++
	1. load backup\FILENAME@CREATION_TIMESTAMP (backup\foo.h@198776) if exist, otherwise load FILENAME (c:\tmp\foo.h).
	2. if backup\FILENAME@CREATION_TIMESTAMP (backup\foo.h@198776) is loaded, set it dirty (red).
	3. if backup\FILENAME@CREATION_TIMESTAMP (backup\foo.h@198776) is loaded, last modif timestamp of FILENAME (c:\tmp\foo.h), compare with tracked timestamp (in session.xml).
	4. in the case of unequal result, tell user the FILENAME (c:\tmp\foo.h) was modified. ask user if he want to reload FILENAME(c:\tmp\foo.h)

	- Editing
	when a file starts being modified, a file will be created with name: FILENAME@CREATION_TIMESTAMP (backup\foo.h@198776)
	the Buffer object will associate with this FILENAME@CREATION_TIMESTAMP file (backup\foo.h@198776).
	1. sync: (every N seconds) the backup file will be saved if the buffer is dirty and modifications are present. A boolean flag is set to true upon modification notification, and it's set to false after the backup file is saved.
	2. sync: each save file, or close file, the backup file will be deleted (if buffer is not dirty).
	3. before switch off to another tab (or close files on exit), check 1 & 2 (sync with backup).

	- Close
	In the current session, Notepad++
	1. track FILENAME@CREATION_TIMESTAMP (backup\foo.h@198776) if exist (in session.xml).
	2. track last modified timestamp of FILENAME (c:\tmp\foo.h) if FILENAME@CREATION_TIMESTAMP (backup\foo.h@198776) was tracked  (in session.xml).

For untitled document (new 4)
	- Open
	In the next session, Notepad++
	1. open file UNTITLED_NAME@CREATION_TIMESTAMP (backup\new 4@198776)
	2. set label as UNTITLED_NAME (new 4) and disk icon as red.

	- Editing
	when a untitled document starts being modified, a backup file will be created with name: UNTITLED_NAME@CREATION_TIMESTAMP (backup\new 4@198776)
	the Buffer object will associate with this UNTITLED_NAME@CREATION_TIMESTAMP file (backup\new 4@198776).
	1. Sync: (every N seconds) the backup file will be saved if the buffer is dirty and modifications are present. A boolean flag is set to true upon modification notification, and it's set to false after the backup file is saved.
	2. sync: if untitled document is saved, or closed, the backup file will be deleted.
	3. before switch off to another tab (or close documents on exit), check 1 & 2 (sync with backup).

	- Close
	In the current session, Notepad++
	1. track UNTITLED_NAME@CREATION_TIMESTAMP (backup\new 4@198776) in session.xml.
*/

std::mutex backup_mutex;

bool FileManager::backupCurrentBuffer()
{
	Buffer* buffer = _pNotepadPlus->getCurrentBuffer();
	if (buffer->isLargeFile())
		return false;

	std::lock_guard<std::mutex> lock(backup_mutex);

	bool result = false;
	bool hasModifForSession = false;

	if (buffer->isDirty())
	{
		if (buffer->isModified()) // buffer dirty and modified, write the backup file
		{
			UniMode mode = buffer->getUnicodeMode();
			if (mode == uniUTF8_NoBOM)
				mode = uni8Bit;	//set the mode to ANSI to prevent converter from adding BOM and performing conversions, Scintilla's data can be copied directly

			Utf8_16_Write UnicodeConvertor;
			UnicodeConvertor.setEncoding(mode);
			int encoding = buffer->getEncoding();

			wstring backupFilePath = buffer->getBackupFileName();
			if (backupFilePath.empty())
			{
				// Create file
				backupFilePath = NppParameters::getInstance().getUserPath();
				backupFilePath += L"\\backup\\";

				// if "backup" folder doesn't exist, create it.
				if (!doesDirectoryExist(backupFilePath.c_str()))
				{
					::CreateDirectory(backupFilePath.c_str(), NULL);
				}

				backupFilePath += buffer->getFileName();

				const int temBufLen = 32;
				wchar_t tmpbuf[temBufLen];
				time_t ltime = time(0);
				const struct tm* today = localtime(&ltime);
				if (!today)
					return false;

				wcsftime(tmpbuf, temBufLen, L"%Y-%m-%d_%H%M%S", today);

				backupFilePath += L"@";
				backupFilePath += tmpbuf;

				// Set created file name in buffer
				buffer->setBackupFileName(backupFilePath);

				// Session changes, save it
				hasModifForSession = true;
			}

			wchar_t fullpath[MAX_PATH]{};
			::GetFullPathName(backupFilePath.c_str(), MAX_PATH, fullpath, NULL);
			if (wcschr(fullpath, '~'))
			{
				::GetLongPathName(fullpath, fullpath, MAX_PATH);
			}

			// Make sure the backup file is not read only
			removeReadOnlyFlagFromFileAttributes(fullpath);

			std::wstring fullpathTemp = fullpath;
			fullpathTemp += L".tmp";
			if (UnicodeConvertor.openFile(buffer->isUntitled() ? fullpathTemp.c_str() : fullpath)) // Use temp only for "new #" due to they don't have the original physical existance on the hard drive
			{
				size_t lengthDoc = _pNotepadPlus->_pEditView->getCurrentDocLen();
				char* buf = (char*)_pNotepadPlus->_pEditView->execute(SCI_GETCHARACTERPOINTER);	//to get characters directly from Scintilla buffer
				bool isWrittenSuccessful = false;

				if (encoding == -1) //no special encoding; can be handled directly by Utf8_16_Write
				{
					isWrittenSuccessful = UnicodeConvertor.writeFile(buf, lengthDoc);
					if (lengthDoc == 0)
						isWrittenSuccessful = true;
				}
				else
				{
					WcharMbcsConvertor& wmc = WcharMbcsConvertor::getInstance();
					size_t grabSize = 0;
					for (size_t i = 0; i < lengthDoc; i += grabSize)
					{
						grabSize = lengthDoc - i;
						if (grabSize > blockSize)
							grabSize = blockSize;

						int newDataLen = 0;
						int incompleteMultibyteChar = 0;
						const char *newData = wmc.encode(SC_CP_UTF8, encoding, buf+i, static_cast<int>(grabSize), &newDataLen, &incompleteMultibyteChar);
						grabSize -= incompleteMultibyteChar;
						isWrittenSuccessful = UnicodeConvertor.writeFile(newData, newDataLen);
					}

					if (lengthDoc == 0)
						isWrittenSuccessful = true;
				}
				UnicodeConvertor.closeFile();

				if (isWrittenSuccessful) // backup file has been saved
				{
					if (buffer->isUntitled()) // "new #" file is saved successfully, then we replace its only physical existence by its temp
					{
						if (doesFileExist(fullpath))
							::ReplaceFile(fullpath, fullpathTemp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, 0, 0);
						else
							::MoveFileEx(fullpathTemp.c_str(), fullpath, MOVEFILE_REPLACE_EXISTING);
					}

					buffer->setTabCreatedTimeStringFromBakFile();

					buffer->setModifiedStatus(false);

					result = true;	//all done
				}
			}
		}
		else // buffer dirty but unmodified
		{
			result = true;
		}
	}
	else // buffer not dirty, sync: delete the backup file
	{
		wstring backupFilePath = buffer->getBackupFileName();
		if (!backupFilePath.empty())
		{
			// delete backup file
			wstring file2Delete = buffer->getBackupFileName();
			buffer->setBackupFileName(wstring());
			result = (::DeleteFile(file2Delete.c_str()) != 0);

			// Session changes, save it
			hasModifForSession = true;
		}
		result = true; // no backup file to delete
	}

	if (result && hasModifForSession)
	{
		_pNotepadPlus->saveCurrentSession();
	}
	return result;
}

bool FileManager::deleteBufferBackup(BufferID id)
{
	Buffer* buffer = getBufferByID(id);
	bool result = true;
	wstring backupFilePath = buffer->getBackupFileName();
	if (!backupFilePath.empty())
	{
		// delete backup file
		buffer->setBackupFileName(wstring());
		result = (::DeleteFile(backupFilePath.c_str()) != 0);
	}

	return result;
}

static std::string encodeForUacSave(const char* buf, size_t len, UniMode mode, int encoding)
{
	std::string out;

	if (encoding != -1) // code page conversion, same loop as in the normal path
	{
		WcharMbcsConvertor& wmc = WcharMbcsConvertor::getInstance();
		size_t grab = 0;
		for (size_t i = 0; i < len; i += grab)
		{
			grab = (std::min)(len - i, static_cast<size_t>(blockSize));
			int newDataLen = 0, incomplete = 0;
			const char* d = wmc.encode(SC_CP_UTF8, encoding, buf + i, static_cast<int>(grab), &newDataLen, &incomplete);
			grab -= incomplete;
			out.append(d, newDataLen);
		}
		return out;
	}

	switch (mode)
	{
		case uniUTF8:
			out.assign("\xEF\xBB\xBF", 3);
			out.append(buf, len);
			break;

		case uni16LE: case uni16BE: case uni16LE_NoBOM: case uni16BE_NoBOM:
		{
			const bool bigEndian = (mode == uni16BE || mode == uni16BE_NoBOM);
			const bool withBom = (mode == uni16LE || mode == uni16BE);

			std::wstring w;
			if (len > 0)
			{
				int n = ::MultiByteToWideChar(CP_UTF8, 0, buf, static_cast<int>(len), nullptr, 0);
				w.resize(n);
				::MultiByteToWideChar(CP_UTF8, 0, buf, static_cast<int>(len), w.data(), n);
			}

			out.reserve(w.size() * 2 + 2);
			if (withBom) { out.push_back(bigEndian ? '\xFE' : '\xFF'); out.push_back(bigEndian ? '\xFF' : '\xFE'); }
			for (wchar_t c : w)
			{
				const char lo = static_cast<char>(c & 0xFF), hi = static_cast<char>((c >> 8) & 0xFF);
				out.push_back(bigEndian ? hi : lo);
				out.push_back(bigEndian ? lo : hi);
			}
			break;
		}

		default: // uni8Bit, uni7Bit, uniUTF8_NoBOM (already mapped to uni8Bit above): raw copy
			out.assign(buf, len);
			break;
	}
	return out;
}

static std::wstring CreateGuidString()
{
	GUID guid{};
	if (FAILED(::CoCreateGuid(&guid)))
		return L"";

	wchar_t guidString[40]{};
	if (!::StringFromGUID2(guid, guidString, ARRAYSIZE(guidString)))
		return L"";

	return guidString;
}

static bool CreateMappingSecurityAttributes(SECURITY_ATTRIBUTES& sa, PSECURITY_DESCRIPTOR& pSD)
{
	// OW ... OWNER RIGHTS (removes the implicit WRITE_DAC of the owner)
	// BA ... BUILTIN\Administrators
	// 0x0004 ... SECTION_MAP_READ
	LPCWSTR sddl =
		L"D:P"
		L"(A;;0x0004;;;OW)"
		L"(A;;0x0004;;;BA)";

	if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &pSD, nullptr))
		return false;

	sa.nLength = sizeof(sa);
	sa.lpSecurityDescriptor = pSD;
	sa.bInheritHandle = FALSE;
	return true;
}


std::mutex save_mutex;

SavingStatus FileManager::saveBuffer(BufferID id, const wchar_t* filename, bool isCopy)
{
	std::lock_guard<std::mutex> lock(save_mutex);

	if (NppParameters::getInstance().getNppGUI()._isFullReadOnlySavingForbidden)
	{
		// safety check
		// - this code part can be reached in full-read-only mode e.g. when have opened a previous session
		//   with some dirty (snapshot backed-up) file(s) and use the SaveAll
		return SavingStatus::FullReadOnlySavingForbidden;
	}

	Buffer* buffer = getBufferByID(id);
	bool isHiddenOrSys = false;

	wchar_t fullpath[MAX_PATH]{};
	if (isWin32NamespacePrefixedFileName(filename))
	{
		// use directly the raw file name, skip the GetFullPathName WINAPI
		wcsncpy_s(fullpath, _countof(fullpath), filename, _TRUNCATE);
	}
	else
	{
		::GetFullPathName(filename, MAX_PATH, fullpath, NULL);
		if (wcschr(fullpath, '~'))
		{
			::GetLongPathName(fullpath, fullpath, MAX_PATH);
		}
	}
	
	wchar_t dirDest[MAX_PATH]{};
	wcscpy_s(dirDest, MAX_PATH, fullpath);
	::PathRemoveFileSpecW(dirDest);

	const wchar_t* currentBufFilePath = buffer->getFullPathName();
	ULARGE_INTEGER freeBytesForUser;
	 
	BOOL getFreeSpaceSuccessful = getDiskFreeSpaceWithTimeout(dirDest, &freeBytesForUser);
	if (getFreeSpaceSuccessful)
	{
		int64_t fileSize = buffer->getFileLength();
		if (fileSize >= 0 && lstrcmp(fullpath, currentBufFilePath) == 0) // if file to save does exist, and it's an operation "Save" but not "Save As"
		{
			// if file exists and the operation "Save" but not "Save As", its current length should be considered as part of free room space since the file itself will be overrrided 
			freeBytesForUser.QuadPart += fileSize;
		}

		// determine if free space is enough
		if (freeBytesForUser.QuadPart < buffer->docLength())
			return SavingStatus::NotEnoughRoom;
	}

	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
	getFileAttributesExWithTimeout(fullpath, &attributes);
	if (attributes.dwFileAttributes != INVALID_FILE_ATTRIBUTES && !(attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
	{
		isHiddenOrSys = (attributes.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
		if (isHiddenOrSys)
			::SetFileAttributes(filename, attributes.dwFileAttributes & ~(FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
	}

	UniMode mode = buffer->getUnicodeMode();
	if (mode == uniUTF8_NoBOM)
		mode = uni8Bit;	//set the mode to ANSI to prevent converter from adding BOM and performing conversions, Scintilla's data can be copied directly

	Utf8_16_Write UnicodeConvertor;
	UnicodeConvertor.setEncoding(mode);

	int encoding = buffer->getEncoding();

	_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, buffer->_doc);	//generate new document

	size_t lengthDoc = _pscratchTilla->getCurrentDocLen();
	char* buf = (char*)_pscratchTilla->execute(SCI_GETCHARACTERPOINTER);	//to get characters directly from Scintilla buffer

	std::string fileContentSaveUAC;
	bool uacSaveMode = false;
	if (!UnicodeConvertor.openFile(fullpath))
	{
		if (NppParameters::getInstance().isEndSessionCritical())
		{
			_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
			return SavingStatus::SaveOpenFailed; // cannot continue to the UAC-prompt at the Windows logoff/reboot/shutdown time
		}

		if (UnicodeConvertor.getLastFileErrorState() != ERROR_ACCESS_DENIED)
		{
			_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
			return SavingStatus::SaveOpenFailed; // cannot be solved by the UAC-prompt
		}

		// ERROR_ACCESS_DENIED, get file content from Scintilla view for the UAC elevation way
		fileContentSaveUAC = encodeForUacSave(buf, lengthDoc, mode, encoding);
		uacSaveMode = true;
	}

	bool isWrittenSuccessful = false;

	if (!uacSaveMode)
	{
		if (encoding == -1) //no special encoding; can be handled directly by Utf8_16_Write
		{
			isWrittenSuccessful = UnicodeConvertor.writeFile(buf, lengthDoc);
			if (lengthDoc == 0)
				isWrittenSuccessful = true;
		}
		else
		{
			if (lengthDoc == 0)
			{
				isWrittenSuccessful = UnicodeConvertor.writeFile(buf, 0);
			}
			else
			{
				WcharMbcsConvertor& wmc = WcharMbcsConvertor::getInstance();
				size_t grabSize = 0;
				for (size_t i = 0; i < lengthDoc; i += grabSize)
				{
					grabSize = lengthDoc - i;
					if (grabSize > blockSize)
						grabSize = blockSize;

					int newDataLen = 0;
					int incompleteMultibyteChar = 0;
					const char* newData = wmc.encode(SC_CP_UTF8, encoding, buf + i, static_cast<int>(grabSize), &newDataLen, &incompleteMultibyteChar);
					grabSize -= incompleteMultibyteChar;
					isWrittenSuccessful = UnicodeConvertor.writeFile(newData, newDataLen);
				}
			}
		}
	}
	UnicodeConvertor.closeFile();

	if (isHiddenOrSys && !uacSaveMode)
		::SetFileAttributes(fullpath, attributes.dwFileAttributes);

	// Error, we didn't write the entire document to disk.
	if (!uacSaveMode && !isWrittenSuccessful)
	{
		_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
		return SavingStatus::SaveWritingFailed;
	}

	if (uacSaveMode)
	{
		// Default Windows UAC "runas" uses the same user account with elevated token,
		// while the possible Administrator Protection (AP) mode uses a separate,
		// system-managed administrator account, with a different SID and separate user profile.
		// 
		// With the possible AP mode active, we cannot assume that the current and elevated processes
		// will have identical user SIDs. Thus we cannot use OpenProcess WINAPI with PROCESS_DUP_HANDLE
		// higher access right in AP mode from within the elevated Notepad++ child instance
		// (it cannot cross the security barrier in that mode).
		// 
		// Solution:
		// - using of a uniquely named filemapping object instead of unnamed (that way we do not have to pass/duplicate HANDLEs)
		// - using of a read-only DACL (owner and administrators only), set already at the creation (works both for the ordinary UAC elevations and the AP)
		// - the same notepad++.exe module is still checked from the elevated child as before via OpenProcess, since we can drop the use of the PROCESS_DUP_HANDLE now

		std::wstring onetimeGuid = CreateGuidString();
		if (onetimeGuid.empty())
		{
			_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
			return SavingStatus::SaveOpenFailed;
		}
		std::wstring uniqueMappingName = NPP_MAPPING_PREFIX + onetimeGuid;

		SECURITY_ATTRIBUTES sa{};
		PSECURITY_DESCRIPTOR pSD = nullptr;
		if (!CreateMappingSecurityAttributes(sa, pSD))
		{
			_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
			return SavingStatus::SaveOpenFailed;
		}

		// set mapSize to at least 1, otherwise CreateFileMappingW will fail with ERROR_FILE_INVALID
		const size_t mapSize = (std::max)(fileContentSaveUAC.size(), static_cast<size_t>(1));

		HANDLE hMap = ::CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE,
			static_cast<DWORD>((uint64_t)mapSize >> 32), static_cast<DWORD>(mapSize), uniqueMappingName.c_str());

		const bool alreadyExists = (hMap != NULL) && (::GetLastError() == ERROR_ALREADY_EXISTS);

		::LocalFree(pSD);
		pSD = nullptr;

		if (!hMap)
		{
			_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
			 return SavingStatus::SaveOpenFailed;
		}

		if (alreadyExists) // somebody else has created an object with that name before us, do not use it
		{
			::CloseHandle(hMap);
			_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
			return SavingStatus::SaveOpenFailed;
		}

		void* p = ::MapViewOfFile(hMap, FILE_MAP_WRITE, 0, 0, mapSize);
		if (!p)
		{
			_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
			::CloseHandle(hMap);
			return SavingStatus::SaveOpenFailed;
		}

		memcpy(p, fileContentSaveUAC.data(), fileContentSaveUAC.size());
		::UnmapViewOfFile(p);
		p = nullptr;



		// from here on, nobody (including a same-user attacker) can obtain write access to the section
		HANDLE hMapRO = NULL;
		if (!::DuplicateHandle(::GetCurrentProcess(), hMap, ::GetCurrentProcess(), &hMapRO, FILE_MAP_READ, FALSE, DUPLICATE_CLOSE_SOURCE)) // DUPLICATE_CLOSE_SOURCE: destroy the writable handle hMap
		{
			_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
			return SavingStatus::SaveOpenFailed;
		}
		hMap = NULL;

		// elevated saving/overwriting of the original file by the help of Memory Mapped File and UAC prompt
		// (notepad++.exe #UAC-SAVE# dest_file_path mapHandle fileContent2SaveLength)
		std::wstring strCmdLineParams = NPP_UAC_SAVE_SIGN;
		strCmdLineParams += L" \"";
		strCmdLineParams += fullpath;
		strCmdLineParams += L"\" ";
		strCmdLineParams += std::to_wstring(fileContentSaveUAC.size()) + L" ";
		strCmdLineParams += onetimeGuid;

		DWORD dwNppUacOpError = invokeNppUacOp(strCmdLineParams);

		::CloseHandle(hMapRO); // last closed handle released the mapped object memory
		hMapRO = NULL;

		if (dwNppUacOpError != NO_ERROR)
		{
			_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
			::SetLastError(dwNppUacOpError); // set that as our current thread one for reporting later
			return SavingStatus::SaveWritingFailed;
		}
	}

	if (isCopy) // "Save a Copy As..." command
	{
		_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);
		return SavingStatus::SaveOK;	//all done - we don't change the current buffer's path to "fullpath", since it's "Save a Copy As..." action.
	}

	buffer->setFileName(fullpath);

	// if not a large file and language is normal text (not defined)
	// we may try determine its language from its content 
	if (!buffer->isLargeFile() && buffer->_lang == L_TEXT)
	{
		LangType detectedLang = detectLanguageFromTextBeginning((unsigned char*)buf, lengthDoc);

		// if a language is detected from the content
		if (detectedLang != L_TEXT)
		{
			buffer->_lang = detectedLang;
			buffer->doNotify(BufferChangeFilename | BufferChangeTimestamp | BufferChangeLanguage);
		}
	}
	buffer->setDirty(false);
	buffer->setUnsync(false);
	buffer->setSavePointDirty(false);
	buffer->setStatus(DOC_REGULAR);
	buffer->checkFileState();

	_pscratchTilla->execute(SCI_SETSAVEPOINT);
	_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);

	wstring backupFilePath = buffer->getBackupFileName();
	if (!backupFilePath.empty())
	{
		// delete backup file
		buffer->setBackupFileName(wstring());
		::DeleteFile(backupFilePath.c_str());
	}

	return SavingStatus::SaveOK;
}

size_t FileManager::nextUntitledNewNumber() const
{
	std::vector<size_t> usedNumbers;
	for (size_t i = 0; i < _buffers.size(); i++)
	{
		Buffer *buf = _buffers.at(i);
		if (buf->isUntitled())
		{
			// if untitled document is invisible, then don't put its number into array (so its number is available to be used)
			if ((buf->_referees[0])->isVisible())
			{
				wstring newTitle = ((NppParameters::getInstance()).getNativeLangSpeaker())->getLocalizedStrFromID("tab-untitled-string", UNTITLED_STR);
				wchar_t *numberStr = buf->_fileName + newTitle.length();
				int usedNumber = _wtoi(numberStr);
				usedNumbers.push_back(usedNumber);
			}
		}
	}

	size_t newNumber = 1;
	bool numberAvailable = true;
	bool found = false;
	do
	{
		for (size_t j = 0; j < usedNumbers.size(); j++)
		{
			numberAvailable = true;
			found = false;
			if (usedNumbers[j] == newNumber)
			{
				numberAvailable = false;
				found = true;
				break;
			}
		}

		if (!numberAvailable)
			newNumber++;

		if (!found)
			break;

	} while (!numberAvailable);

	return newNumber;
}

BufferID FileManager::newEmptyDocument()
{
	NppParameters& nppParams = NppParameters::getInstance();

	wstring newTitle = (nppParams.getNativeLangSpeaker())->getLocalizedStrFromID("tab-untitled-string", UNTITLED_STR);

	wchar_t nb[10]{};
	wsprintf(nb, L"%d", static_cast<int>(nextUntitledNewNumber()));
	newTitle += nb;

	Document doc = static_cast<Document>(_pscratchTilla->execute(SCI_CREATEDOCUMENT, 0, SC_DOCUMENTOPTION_TEXT_LARGE)); // this already sets a reference for filemanager
	if (doc == 0) // if SCI_CREATEDOCUMENT fails, 0 is returned
		return BUFFER_INVALID;

	Buffer* newBuf = new Buffer(this, _nextBufferID, doc, DOC_UNNAMED, newTitle.c_str(), false);

	NewDocDefaultSettings& ndds = const_cast<NewDocDefaultSettings&>((nppParams.getNppGUI()).getNewDocDefaultSettings());

	if (ndds._lang != L_USER)
	{
		newBuf->_lang = ndds._lang;
	}
	else // ndds._lang == L_USER
	{
		if (ndds._udl.empty())
		{
			ndds._lang = L_TEXT;
			newBuf->_lang = L_TEXT;
		}
		else // ndds._lang == L_USER and ndds._udl is not empty
		{
			// check if the user-defined language is still present in our settings, if not, we will fallback to L_TEXT
			bool found = false;
			for (size_t u = 0; u < static_cast<size_t>(nppParams.getNbUserLang()); u++)
			{
				const UserLangContainer* ulc = nppParams.getULCFromIndex(u);
				const wchar_t* lName = ulc->getName();

				if (ndds._udl == lName)
				{
					found = true;
					break;
				}
			}

			if (!found)
			{
				ndds._lang = L_TEXT;
				ndds._udl = L"";
				newBuf->_lang = L_TEXT;
			}
			else
			{
				newBuf->setLangType(L_USER, ndds._udl.c_str());
			}
		}
	}

	BufferID id = newBuf;
	newBuf->_id = id;
	newBuf->setTabCreatedTimeStringWithCurrentTime();
	_buffers.push_back(newBuf);
	++_nbBufs;
	++_nextBufferID;
	return id;
}

BufferID FileManager::newPlaceholderDocument(const wchar_t* missingFilename, int whichOne, const wchar_t* userCreatedSessionName)
{
	NppParameters& nppParamInst = NppParameters::getInstance();

	if (!nppParamInst.theWarningHasBeenGiven())
	{
		int res = 0;
		if (userCreatedSessionName)
		{
			res = (nppParamInst.getNativeLangSpeaker())->messageBox(
				"FileInaccessibleUserSession",
				_pNotepadPlus->_pEditView->getHSelf(),
				L"Some files from your manually-saved session \"$STR_REPLACE$\" are inaccessible. They can be opened as empty and read-only documents as placeholders.\n\nWould you like to create those placeholders?\n\nNOTE: Choosing not to create the placeholders or closing them later, your manually-saved session will NOT be modified on exit.",
				L"File inaccessible",
				MB_YESNO | MB_APPLMODAL,
				0,
				userCreatedSessionName);
		}
		else
		{
			res = (nppParamInst.getNativeLangSpeaker())->messageBox(
				"FileInaccessibleDefaultSessionXml",
				_pNotepadPlus->_pEditView->getHSelf(),
				L"Some files from your past session are inaccessible. They can be opened as empty and read-only documents as placeholders.\n\nWould you like to create those placeholders?\n\nNOTE: Choosing not to create the placeholders or closing them later, your session WILL BE MODIFIED ON EXIT! We suggest you backup your \"session.xml\" now.",
				L"File inaccessible",
				MB_YESNO | MB_APPLMODAL);
		}

		nppParamInst.setTheWarningHasBeenGiven(true);
		nppParamInst.setPlaceHolderEnable(res == IDYES);
	}

	if (!nppParamInst.isPlaceHolderEnabled())
		return BUFFER_INVALID;

	BufferID buf = MainFileManager.newEmptyDocument();
	if (buf == BUFFER_INVALID)
		return BUFFER_INVALID;

	_pNotepadPlus->loadBufferIntoView(buf, whichOne);
	buf->setFileName(missingFilename);
	buf->_currentStatus = DOC_INACCESSIBLE;

	return buf;
}

BufferID FileManager::bufferFromDocument(Document doc, bool isMainEditZone)
{
	NppParameters& nppParamInst = NppParameters::getInstance();
	std::wstring newTitle = L"newNonMainEditZoneInvisibleTitle "; // This title is invisible for "Document map", "Find result" or other Scintilla controls other than _mainEditView and _subEditView.
                                                                  // Its strong length and the space at the end are for preventing the tab name modification from the collision with it.

	if (isMainEditZone) // only _mainEditView or _subEditView is main edit zone, so we count new number of doc only for these 2 scintilla edit views.
	{
		newTitle = (nppParamInst.getNativeLangSpeaker())->getLocalizedStrFromID("tab-untitled-string", UNTITLED_STR);
		wchar_t nb[10];
		wsprintf(nb, L"%d", static_cast<int>(nextUntitledNewNumber()));
		newTitle += nb;
	}

	Buffer* newBuf = new Buffer(this, _nextBufferID, doc, DOC_UNNAMED, newTitle.c_str(), false);
	BufferID id = newBuf;
	newBuf->_id = id;
	const NewDocDefaultSettings& ndds = (nppParamInst.getNppGUI()).getNewDocDefaultSettings();
	newBuf->_lang = ndds._lang;
	newBuf->setTabCreatedTimeStringWithCurrentTime();
	_buffers.push_back(newBuf);
	++_nbBufs;

	++_nextBufferID;
	return id;
}

int FileManager::detectCodepage(char* buf, size_t len)
{
	int codepage = -1;
	uchardet_t ud = uchardet_new();
	uchardet_handle_data(ud, buf, len);
	uchardet_data_end(ud);
	const char* cs = uchardet_get_charset(ud);
	if (_stricmp(cs, "TIS-620") != 0) // TIS-620 detection is disabled here because uchardet detects usually wrongly UTF-8 as TIS-620
		codepage = EncodingMapper::getInstance().getEncodingFromString(cs);
	uchardet_delete(ud);
	return codepage;
}

LangType FileManager::detectLanguageFromTextBeginning(const unsigned char *data, size_t dataLen)
{
	struct FirstLineLanguages
	{
		std::string pattern;
		LangType lang;
	};

	// Is the buffer at least the size of a BOM?
	if (dataLen <= 3)
		return L_TEXT;

	// Eliminate BOM if present
	size_t i = 0;
	if ((data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) || // UTF8 BOM
		(data[0] == 0xFE && data[1] == 0xFF && data[2] == 0x00) || // UTF16 BE BOM
		(data[0] == 0xFF && data[1] == 0xFE && data[2] == 0x00))   // UTF16 LE BOM
		i += 3;

	// Skip any space-like char
	for (; i < dataLen; ++i)
	{
		if (data[i] != ' ' && data[i] != '\t' && data[i] != '\n' && data[i] != '\r')
			break;
	}

	if (i == dataLen)
		return L_TEXT;

	// Create the buffer to need to test
	const size_t longestLength = std::min<size_t>(40, dataLen - i); // shebangs can be large
	std::string buf2Test = std::string((const char *)data + i, longestLength);

	// Is there a \r or \n in the buffer? If so, truncate it
	auto cr = buf2Test.find("\r");
	auto nl = buf2Test.find("\n");
	auto crnl = std::min<size_t>(cr, nl);
	if (crnl != std::string::npos && crnl < longestLength)
		buf2Test = std::string((const char *)data + i, crnl);

	// First test for a Unix-like Shebang
	// See https://en.wikipedia.org/wiki/Shebang_%28Unix%29 for more details about Shebang
	std::string shebang = "#!";

	size_t foundPos = buf2Test.find(shebang);
	if (foundPos == 0)
	{
		// Make a list of the most commonly used languages
		const size_t NB_SHEBANG_LANGUAGES = 6;
		FirstLineLanguages ShebangLangs[NB_SHEBANG_LANGUAGES] = {
			{ "sh",		L_BASH },
			{ "python", L_PYTHON },
			{ "perl",	L_PERL },
			{ "php",	L_PHP },
			{ "ruby",	L_RUBY },
			{ "node",	L_JAVASCRIPT }
		};

		// Go through the list of languages
		for (i = 0; i < NB_SHEBANG_LANGUAGES; ++i)
		{
			if (buf2Test.find(ShebangLangs[i].pattern) != std::string::npos)
			{
				return ShebangLangs[i].lang;
			}
		}

		// Unrecognized shebang (there is always room for improvement ;-)
		return L_TEXT;
	}

	// Are there any other patterns we know off?
	const size_t NB_FIRST_LINE_LANGUAGES = 5;
	FirstLineLanguages languages[NB_FIRST_LINE_LANGUAGES] = {
		{ "<?xml",			L_XML },
		{ "<?php",			L_PHP },
		{ "<html",			L_HTML },
		{ "<!DOCTYPE html",	L_HTML },
		{ "<?",				L_PHP } // MUST be after "<?php" and "<?xml" to get the result as accurate as possible
	};

	for (i = 0; i < NB_FIRST_LINE_LANGUAGES; ++i)
	{
		foundPos = buf2Test.find(languages[i].pattern);
		if (foundPos == 0)
		{
			return languages[i].lang;
		}
	}

	// Unrecognized first line, we assume it is a text file for now
	return L_TEXT;
}

bool FileManager::loadFileData(Document doc, int64_t fileSize, const wchar_t * filename, char* data, Utf8_16_Read * unicodeConvertor, LoadedFileFormat& fileFormat)
{
	// Check file size firstly
	// size/6 is the normal room Scintilla keeps for editing, but here we limit it to 1MiB when loading (maybe we want to load big files without editing them too much)
	int64_t bufferSizeRequested = fileSize + std::min<int64_t>(1LL << 20, fileSize / 6);
	
	NppParameters& nppParam = NppParameters::getInstance();
	NativeLangSpeaker* pNativeSpeaker = nppParam.getNativeLangSpeaker();

	if (bufferSizeRequested > INT_MAX)
	{
		// As a 32bit application, we cannot allocate 2 buffer of more than INT_MAX size (it takes the whole address space).
		if (nppParam.archType() == IMAGE_FILE_MACHINE_I386)
		{
			pNativeSpeaker->messageBox("FileTooBigToOpen",
				_pNotepadPlus->_pEditView->getHSelf(),
				L"File is too big to be opened by Notepad++",
				L"File size problem",
				MB_OK | MB_APPLMODAL);

			return false;
		}
		else // x64
		{
			const NppGUI& nppGui = NppParameters::getInstance().getNppGUI();
			if (!nppGui._largeFileRestriction._suppress2GBWarning) 
			{
				int res = pNativeSpeaker->messageBox("WantToOpenHugeFile",
					_pNotepadPlus->_pEditView->getHSelf(),
					L"Opening a huge file of 2GB+ could take several minutes.\nDo you want to open it?",
					L"Opening huge file warning",
					MB_YESNO | MB_APPLMODAL);

				if (res == IDYES)
				{
					// Do nothing
				}
				else
				{
					return false;
				}
			}
		}
	}

	// Check if the file is located on a network. If it is, verify the existence of the file's directory.
	// Note: We're checking the directory's existence instead of the file itself to avoid the GetAttributesEx cache issue.
	// Just before calling loadFileData, the doesFileExist function was called, which should return false if there's a network problem.
	// If execution reaches here during a network connection problem, it means doesFileExist returned true incorrectly due to GetAttributesEx caching.
	// Therefore, we avoid calling doesFileExist again and instead call doesDirectoryExist to ensure accuracy.
	bool isNetworkDirDisconnected = false;
	if (PathIsNetworkPath(filename))
	{
		wchar_t dir[MAX_PATH]{};
		wcscpy_s(dir,filename);
		PathRemoveFileSpec(dir);
		isNetworkDirDisconnected = !doesDirectoryExist(dir);
	}

	if (isNetworkDirDisconnected)
		return false; // If network ressource is not reachable, we stop here for not having hanging issue because of _wfopen


	FILE* fp = _wfopen(filename, L"rb");

	if (!fp)
		return false;

	//Setup scratchtilla for new filedata
	_pscratchTilla->execute(SCI_SETSTATUS, SC_STATUS_OK); // reset error status
	_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, doc);
	bool ro = _pscratchTilla->execute(SCI_GETREADONLY) != 0;
	if (ro)
	{
		_pscratchTilla->execute(SCI_SETREADONLY, false);
	}
	_pscratchTilla->execute(SCI_CLEARALL);
	_pscratchTilla->execute(SCI_SETUNDOCOLLECTION, false); // disable undocollection while loading a file


	if (fileFormat._language < L_EXTERNAL)
	{
		const char* lexerNameID = ScintillaEditView::_langNameInfoArray[fileFormat._language]._lexerID;
		_pscratchTilla->execute(SCI_SETILEXER, 0, reinterpret_cast<LPARAM>(CreateLexer(lexerNameID)));
	}
	else
	{
		int id = fileFormat._language - L_EXTERNAL;
		const ExternalLangContainer* externalLexer = nppParam.getELCFromIndex(id);
		const char* lexerName = externalLexer->_name.c_str();
		if (externalLexer->fnCL)
			_pscratchTilla->execute(SCI_SETILEXER, 0, reinterpret_cast<LPARAM>(externalLexer->fnCL(lexerName)));
	}

	if (fileFormat._encoding != -1)
		_pscratchTilla->execute(SCI_SETCODEPAGE, SC_CP_UTF8);

	bool success = true;
	EolType format = EolType::unknown;
	int sciStatus = SC_STATUS_OK;
	wchar_t szException[64] = {'\0'};
	__try
	{
		// First allocate enough memory for the whole file (this will reduce memory copy during loading)
		_pscratchTilla->execute(SCI_ALLOCATE, WPARAM(bufferSizeRequested));
		sciStatus = static_cast<int>(_pscratchTilla->execute(SCI_GETSTATUS));
		if ((sciStatus > SC_STATUS_OK) && (sciStatus < SC_STATUS_WARN_START))
			throw std::runtime_error("Scintilla error");

		if (!copyFileContentToScintilla(_pscratchTilla, fp, data, fileSize, unicodeConvertor, fileFormat, format, sciStatus, DocumentFillPolicy::forEditing()))
			success = false;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		switch (sciStatus)
		{
			case SC_STATUS_OK:
				// either the Scintilla doesn't catch this exception or the error is in the Notepad++ code, report the exception anyway
#if defined(__GNUC__)
				// there is the std::current_exception() possibility, but getting the real exception code from there requires an ugly hack,
				// because of the std::exception_ptr has its members _Data1 (GetExceptionCode) and _Data2 (GetExceptionInformation) private
				::swprintf_s(szException, _countof(szException), L"unknown exception");
#else
				::swprintf_s(szException, _countof(szException), L"0x%X (SEH)", ::GetExceptionCode());
#endif
				break;
			case SC_STATUS_BADALLOC:
			{
				pNativeSpeaker->messageBox("FileMemoryAllocationFailed",
					_pNotepadPlus->_pEditView->getHSelf(),
					L"There is probably not enough contiguous free memory for the file being loaded by Notepad++.",
					L"Exception: File memory allocation failed",
					MB_OK | MB_APPLMODAL);
			}
			[[fallthrough]];
			case SC_STATUS_FAILURE:
			default:
				::swprintf_s(szException, _countof(szException), L"%d (Scintilla)", sciStatus);
				break;
		}

		if (sciStatus != SC_STATUS_BADALLOC)
		{
			pNativeSpeaker->messageBox("FileLoadingException",
				_pNotepadPlus->_pEditView->getHSelf(),
				L"An error occurred while loading the file!",
				L"Exception code: $STR_REPLACE$",
				MB_OK | MB_APPLMODAL,
				0,
				szException);
		}
		success = false;
	}

	fclose(fp);

	// broadcast the format
	if (format == EolType::unknown)
	{
		const NewDocDefaultSettings & ndds = (nppParam.getNppGUI()).getNewDocDefaultSettings(); // for ndds._format
		fileFormat._eolFormat = ndds._format;

		// for empty files, if the default for new files is UTF8, and "Apply to opened ANSI files" is set, apply it
		// if the system code page is UTF-8, empty files without a forced encoding must be UTF8
		if ((fileSize == 0) && (fileFormat._encoding < 1))
		{
			if ((ndds._unicodeMode == uniUTF8_NoBOM && ndds._openAnsiAsUtf8) || NppParameters::getInstance().isCurrentSystemCodepageUTF8())
				fileFormat._encoding = SC_CP_UTF8;
		}
	}
	else
	{
		fileFormat._eolFormat = format;
	}


	_pscratchTilla->execute(SCI_EMPTYUNDOBUFFER);
	_pscratchTilla->execute(SCI_SETSAVEPOINT);
	_pscratchTilla->execute(SCI_SETUNDOCOLLECTION, true);

	if (ro)
		_pscratchTilla->execute(SCI_SETREADONLY, true);

	_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, _scratchDocDefault);

	return success;
}

bool FileManager::copyFileContentToScintilla(ScintillaEditView* ingestView, FILE* fp, char* data, int64_t fileSize, Utf8_16_Read* unicodeConvertor, LoadedFileFormat& fileFormat, EolType& format, int& sciStatus, const DocumentFillPolicy& policy)
{
	size_t lenFile = 0;
	size_t lenConvert = 0;	//just in case conversion results in 0, but file not empty
	bool isFirstTime = true;
	int incompleteMultibyteChar = 0;
	bool hasBOM = false;

	do
	{
		lenFile = fread(data + incompleteMultibyteChar, 1, blockSize - incompleteMultibyteChar, fp) + incompleteMultibyteChar;
		if (ferror(fp) != 0)
		{
			return false;
		}

		if (lenFile == 0) break;

		if (isFirstTime)
		{
			NppParameters& nppParamInst = NppParameters::getInstance();
			const NppGUI& nppGui = nppParamInst.getNppGUI();

			//
			// Detect encoding
			//

			// check if file contain any BOM
			if (Utf8_16_Read::determineEncodingFromBOM((unsigned char*)data, lenFile) != uni8Bit)
			{
				// if file contains any BOM, then encoding will be erased,
				// and the document will be interpreted as UTF
				fileFormat._encoding = -1;
				hasBOM = true;
			}
			else if (fileFormat._encoding == -1)
			{
				if (nppGui._detectEncoding && !isAutoDetectEncodingDisabled4Loading)
					fileFormat._encoding = detectCodepage(data, lenFile);
			}

			//
			// Detect programming language
			//

			bool isLargeFile = fileSize >= nppGui._largeFileRestriction._largeFileSizeDefInByte;
			if (policy._detectLanguageFromContent && !isLargeFile && fileFormat._language == L_TEXT)
			{
				// check the language du fichier
				fileFormat._language = detectLanguageFromTextBeginning((unsigned char *)data, lenFile);
			}

			isFirstTime = false;
		}


		if (fileFormat._encoding != -1)
		{
			if (fileFormat._encoding == SC_CP_UTF8)
			{
				// Pass through UTF-8 (this does not check validity of characters, thus inserting a multi-byte character in two halfs is working)
				ingestView->execute(SCI_APPENDTEXT, lenFile, reinterpret_cast<LPARAM>(data));
			}
			else
			{
				WcharMbcsConvertor& wmc = WcharMbcsConvertor::getInstance();
				int newDataLen = 0;
				const char* newData = wmc.encode(fileFormat._encoding, SC_CP_UTF8, data, static_cast<int32_t>(lenFile), &newDataLen, &incompleteMultibyteChar);
				ingestView->execute(SCI_APPENDTEXT, newDataLen, reinterpret_cast<LPARAM>(newData));
			}

			if (format == EolType::unknown)
				format = getEOLFormatForm(data, lenFile, EolType::unknown);
		}
		else // (fileFormat._encoding == -1) => encoding not found yet or BOM found
		{
			NppParameters& nppParamInst = NppParameters::getInstance();
			lenConvert = unicodeConvertor->convert(data, lenFile);

			if (!nppParamInst.isCurrentSystemCodepageUTF8()) // Default mode: all other encodings
			{
				ingestView->execute(SCI_APPENDTEXT, lenConvert, reinterpret_cast<LPARAM>(unicodeConvertor->getNewBuf()));
				if (format == EolType::unknown)
					format = getEOLFormatForm(unicodeConvertor->getNewBuf(), unicodeConvertor->getNewSize(), EolType::unknown);
			}
			else // "Use Unicode UTF-8 for worldwide language support" option is enabled 
			{
				UniMode uniMode = unicodeConvertor->getEncoding();

				if (hasBOM || // uniUTF8, uni16BE, uni16LE
					uniMode == uni16BE_NoBOM || uniMode == uni16LE_NoBOM || uniMode == uniUTF8_NoBOM || uniMode == uni7Bit)
				{
					if (uniMode == uni7Bit)
						fileFormat._encoding = nppParamInst.currentSystemCodepage();

					ingestView->execute(SCI_APPENDTEXT, lenConvert, reinterpret_cast<LPARAM>(unicodeConvertor->getNewBuf()));

					if (format == EolType::unknown)
						format = getEOLFormatForm(unicodeConvertor->getNewBuf(), unicodeConvertor->getNewSize(), EolType::unknown);
				}
				else // if (uniMode == uni8Bit)
				{
					WcharMbcsConvertor& wmc = WcharMbcsConvertor::getInstance();
					int newDataLen = 0;
					fileFormat._encoding = nppParamInst.defaultCodepage();

					const char* newData = wmc.encode(fileFormat._encoding, SC_CP_UTF8, data, static_cast<int32_t>(lenFile), &newDataLen, &incompleteMultibyteChar);
					ingestView->execute(SCI_APPENDTEXT, newDataLen, reinterpret_cast<LPARAM>(newData));

					if (format == EolType::unknown)
						format = getEOLFormatForm(data, lenFile, EolType::unknown);
				}
			}
		}

		sciStatus = static_cast<int>(ingestView->execute(SCI_GETSTATUS));
		if ((sciStatus > SC_STATUS_OK) && (sciStatus < SC_STATUS_WARN_START))
			throw std::runtime_error("Scintilla error");

		if (incompleteMultibyteChar != 0)
		{
			// copy bytes to next buffer
			memcpy(data, data + blockSize - incompleteMultibyteChar, incompleteMultibyteChar);
		}
	}
	while (lenFile > 0);

	return true;
}

Document FileManager::createSearchDocument()
{
	if (!_pscratchTilla)
		return static_cast<Document>(NULL);

	return static_cast<Document>(_pscratchTilla->execute(SCI_CREATEDOCUMENT, 0,
		SC_DOCUMENTOPTION_STYLES_NONE | SC_DOCUMENTOPTION_TEXT_LARGE));
}

void FileManager::releaseSearchDocument(Document doc)
{
	if (!_pscratchTilla || !doc)
		return;

	_pscratchTilla->execute(SCI_RELEASEDOCUMENT, 0, doc);
}

SearchLoadResult FileManager::loadFileContentForSearch(const SearchFillRequest& request)
{
	SearchLoadResult result;
	if (!request._scratchDoc || !request._path || !request._ingestView)
		return result;

	ScintillaEditView* ingestView = request._ingestView;

	int64_t fileSize = request._knownSize;
	if (fileSize < 0)
	{
		WIN32_FILE_ATTRIBUTE_DATA attributes{};
		attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
		if (!::GetFileAttributesExW(request._path, GetFileExInfoStandard, &attributes)
			|| (attributes.dwFileAttributes == INVALID_FILE_ATTRIBUTES)
			|| (attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
		{
			return result;
		}

		LARGE_INTEGER size{};
		size.LowPart = attributes.nFileSizeLow;
		size.HighPart = attributes.nFileSizeHigh;
		fileSize = size.QuadPart;
	}

	NppParameters& nppParam = NppParameters::getInstance();
	if ((fileSize + std::min<int64_t>(1LL << 20, fileSize / 6)) > INT_MAX)
	{
		if (nppParam.archType() == IMAGE_FILE_MACHINE_I386)
			return result;
	}

	FILE* fp = _wfopen(request._path, L"rb");
	if (!fp)
		return result;

	char* data = new char[blockSize + 8]; // +8 for incomplete multibyte char

	Utf8_16_Read unicodeConvertor;
	LoadedFileFormat loadedFileFormat;
	loadedFileFormat._encoding = -1;
	loadedFileFormat._eolFormat = EolType::unknown;
	loadedFileFormat._language = L_TEXT;

	if (ingestView->execute(SCI_GETDOCPOINTER) != request._scratchDoc)
		ingestView->execute(SCI_SETDOCPOINTER, 0, request._scratchDoc);

	ingestView->execute(SCI_SETSTATUS, SC_STATUS_OK);
	if (ingestView->execute(SCI_GETREADONLY) != 0)
		ingestView->execute(SCI_SETREADONLY, false);

	ingestView->execute(SCI_CLEARALL);
	ingestView->execute(SCI_SETUNDOCOLLECTION, false);

	bool success = true;
	EolType format = EolType::unknown;
	int sciStatus = SC_STATUS_OK;

	ingestView->execute(SCI_ALLOCATE, WPARAM(fileSize));
	sciStatus = static_cast<int>(ingestView->execute(SCI_GETSTATUS));
	if ((sciStatus > SC_STATUS_OK) && (sciStatus < SC_STATUS_WARN_START))
	{
		success = false;
	}
	else
	{
		try
		{
			if (!copyFileContentToScintilla(ingestView, fp, data, fileSize, &unicodeConvertor, loadedFileFormat, format, sciStatus, DocumentFillPolicy::forSearching()))
				success = false;
		}
		catch (...)
		{
			success = false;
		}
	}

	fclose(fp);
	delete[] data;

	if (!success)
		return result;

	result._encoding = loadedFileFormat._encoding;
	result._unicodeMode = unicodeConvertor.getEncoding();
	resolveLoadedEncoding(result._encoding, result._unicodeMode);
	result._ok = true;
	return result;
}


BufferID FileManager::getBufferFromName(const wchar_t* name)
{
	for (auto buf : _buffers)
	{
		if (_wcsicmp(name, buf->getFullPathName()) == 0)
		{
			if (!(buf->_referees.empty()) && buf->_referees[0]->isVisible())
			{
				return buf->getID();
			}
		}
	}
	return BUFFER_INVALID;
}


BufferID FileManager::getBufferFromDocument(Document doc)
{
	for (size_t i = 0; i < _nbBufs; ++i)
	{
		if (_buffers[i]->_doc == doc)
			return _buffers[i]->_id;
	}
	return BUFFER_INVALID;
}


bool FileManager::createEmptyFile(const wchar_t* path)
{
	Win32_IO_File file(path);
	if (!file.isOpened())
	{
		if (file.getLastErrorCode() != ERROR_ACCESS_DENIED)
			return false;

		// ERROR_ACCESS_DENIED, try the same but elevated
		// (notepad++.exe #UAC-CREATEEMPTYFILE# new_empty_file_path)
		wstring strCmdLineParams = NPP_UAC_CREATEEMPTYFILE_SIGN;
		strCmdLineParams += L" \"";
		strCmdLineParams += path;
		strCmdLineParams += L"\"";
		DWORD dwNppUacOpError = invokeNppUacOp(strCmdLineParams);
		if (dwNppUacOpError != NO_ERROR)
			return false;
	}

	return true;
}


int FileManager::getFileNameFromBuffer(BufferID id, wchar_t * fn2copy)
{
	if (getBufferIndexByID(id) == -1)
		return -1;

	const Buffer* buf = getBufferByID(id);

	if (fn2copy)
		lstrcpy(fn2copy, buf->getFullPathName());

	return lstrlen(buf->getFullPathName());
}


size_t FileManager::docLength(Buffer* buffer) const
{
	Document curDoc = _pscratchTilla->execute(SCI_GETDOCPOINTER);
	_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, buffer->_doc);
	size_t docLen = _pscratchTilla->getCurrentDocLen();
	_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, curDoc);
	return docLen;
}


void FileManager::removeHotSpot(Buffer* buffer) const
{
	Document curDoc = _pscratchTilla->execute(SCI_GETDOCPOINTER);
	_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, buffer->_doc);

	_pscratchTilla->execute(SCI_SETINDICATORCURRENT, URL_INDIC);
	size_t docLen = _pscratchTilla->getCurrentDocLen();
	_pscratchTilla->execute(SCI_INDICATORCLEARRANGE, 0, docLen);

	_pscratchTilla->execute(SCI_SETDOCPOINTER, 0, curDoc);
}
