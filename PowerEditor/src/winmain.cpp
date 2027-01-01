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


#include <windows.h>

#include <chrono>
#include <cstdlib>
#include <cwchar>
#include <exception>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <tlhelp32.h>

#include "Common.h"
#include "FileInterface.h"
#include "MiniDumper.h" //Write dump files
#include "Notepad_plus_Window.h"
#include "Notepad_plus_msgs.h"
#include "NppConstants.h"
#include "NppDarkMode.h"
#include "Parameters.h"
#include "Processus.h"
#include "Win32Exception.h" //Win32 exception
#include "dpiManagerV2.h"
#include "resource.h"
#include "verifySignedfile.h"

typedef std::vector<std::wstring> ParamVector;


namespace
{


void allowForbidPrivilegeMessages(const Notepad_plus_Window& notepad_plus_plus, winVer winVer)
{
	#ifndef MSGFLT_ADD
	const DWORD MSGFLT_ADD = 1;
	const DWORD MSGFLT_REMOVE = 2;
	#endif
	#ifndef MSGFLT_ALLOW
	const DWORD MSGFLT_ALLOW = 1;
	const DWORD MSGFLT_DISALLOW = 2;
	#endif
	// Tell UAC that lower integrity processes are allowed to send WM_COPYDATA (or other) messages to this process (or window)
	// This (WM_COPYDATA) allows opening new files to already opened elevated Notepad++ process via explorer context menu.
	if (winVer >= WV_VISTA || winVer == WV_UNKNOWN)
	{
		HMODULE hDll = GetModuleHandle(L"user32.dll");
		if (hDll)
		{
			// According to MSDN ChangeWindowMessageFilter may not be supported in future versions of Windows,
			// that is why we use ChangeWindowMessageFilterEx if it is available (windows version >= Win7).
			if (winVer == WV_VISTA)
			{
				typedef BOOL (WINAPI *MESSAGEFILTERFUNC)(UINT message,DWORD dwFlag);

				MESSAGEFILTERFUNC func = (MESSAGEFILTERFUNC)::GetProcAddress( hDll, "ChangeWindowMessageFilter" );

				if (func)
				{
					func(WM_COPYDATA, MSGFLT_ADD);
					func(NPPM_INTERNAL_RESTOREFROMMINIMIZED, MSGFLT_ADD);

					func(WM_COMMAND, MSGFLT_REMOVE); // Disallow WM_COMMAND messages from lower integrity processes (for security reasons)
				}
			}
			else
			{
				typedef BOOL (WINAPI *MESSAGEFILTERFUNCEX)(HWND hWnd,UINT message,DWORD action,VOID* pChangeFilterStruct);

				MESSAGEFILTERFUNCEX funcEx = (MESSAGEFILTERFUNCEX)::GetProcAddress( hDll, "ChangeWindowMessageFilterEx" );

				if (funcEx)
				{
					funcEx(notepad_plus_plus.getHSelf(), WM_COPYDATA, MSGFLT_ALLOW, NULL);
					funcEx(notepad_plus_plus.getHSelf(), NPPM_INTERNAL_RESTOREFROMMINIMIZED, MSGFLT_ALLOW, NULL);

					funcEx(notepad_plus_plus.getHSelf(), WM_COMMAND, MSGFLT_DISALLOW, NULL); // Disallow WM_COMMAND messages from lower integrity processes (for security reasons)
				}
			}
		}
	}
}

// parseCommandLine() takes command line arguments part string, cuts arguments by using white space as separator.
// Only white space in double quotes will be kept, such as file path argument or '-settingsDir=' argument (ex.: -settingsDir="c:\my settings\my folder\")
// if '-z' is present, the 3rd argument after -z won't be cut - ie. all the space will also be kept
// ex.: '-notepadStyleCmdline -z "C:\WINDOWS\system32\NOTEPAD.EXE" C:\my folder\my file with whitespace.txt' will be separated to: 
// 1. "-notepadStyleCmdline"
// 2. "-z"
// 3. "C:\WINDOWS\system32\NOTEPAD.EXE"
// 4. "C:\my folder\my file with whitespace.txt" 
void parseCommandLine(const wchar_t* commandLine, ParamVector& paramVector)
{
	if (!commandLine)
		return;
	
	wchar_t* cmdLine = new wchar_t[lstrlen(commandLine) + 1];
	lstrcpy(cmdLine, commandLine);

	wchar_t* cmdLinePtr = cmdLine;

	bool isBetweenFileNameQuotes = false;
	bool isStringInArg = false;
	bool isInWhiteSpace = true;

	int zArg = 0; // for "-z" argument: Causes Notepad++ to ignore the next command line argument (a single word, or a phrase in quotes).
	              // The only intended and supported use for this option is for the Notepad Replacement syntax.

	bool shouldBeTerminated = false; // If "-z" argument has been found, zArg value will be increased from 0 to 1.
	                                 // then after processing next argument of "-z", zArg value will be increased from 1 to 2.
	                                 // when zArg == 2 shouldBeTerminated will be set to true - it will trigger the treatment which consider the rest as a argument, with or without white space(s).

	size_t commandLength = lstrlen(cmdLinePtr);
	std::vector<wchar_t *> args;
	for (size_t i = 0; i < commandLength && !shouldBeTerminated; ++i)
	{
		switch (cmdLinePtr[i])
		{
			case '\"': //quoted filename, ignore any following whitespace
			{
				if (!isStringInArg && !isBetweenFileNameQuotes && i > 0 && cmdLinePtr[i-1] == '=')
				{
					isStringInArg = true;
				}
				else if (isStringInArg)
				{
					isStringInArg = false;
				}
				else if (!isBetweenFileNameQuotes)	//" will always be treated as start or end of param, in case the user forgot to add an space
				{
					args.push_back(cmdLinePtr + i + 1);	//add next param(since zero terminated original, no overflow of +1)
					isBetweenFileNameQuotes = true;
					cmdLinePtr[i] = 0;

					if (zArg == 1)
					{
						++zArg; // zArg == 2
					}
				}
				else //if (isBetweenFileNameQuotes)
				{
					isBetweenFileNameQuotes = false;
					//because we don't want to leave in any quotes in the filename, remove them now (with zero terminator)
					cmdLinePtr[i] = 0;
				}
				isInWhiteSpace = false;
			}
			break;

			case '\t': //also treat tab as whitespace
			case ' ':
			{
				isInWhiteSpace = true;
				if (!isBetweenFileNameQuotes && !isStringInArg)
				{
					cmdLinePtr[i] = 0;		//zap spaces into zero terminators, unless its part of a filename

					size_t argsLen = args.size();
					if (argsLen > 0 && lstrcmp(args[argsLen-1], L"-z") == 0)
						++zArg; // "-z" argument is found: change zArg value from 0 (initial) to 1
				}
			}
			break;

			default: //default wchar_t, if beginning of word, add it
			{
				if (!isBetweenFileNameQuotes && !isStringInArg && isInWhiteSpace)
				{
					args.push_back(cmdLinePtr + i);	//add next param
					if (zArg == 2)
					{
						shouldBeTerminated = true; // stop the processing, and keep the rest string as it in the vector
					}

					isInWhiteSpace = false;
				}
			}
		}
	}
	paramVector.assign(args.begin(), args.end());
	delete[] cmdLine;
}

// Converts /p or /P to -quickPrint if it exists as the first parameter
// This seems to mirror Notepad's behaviour
void convertParamsToNotepadStyle(ParamVector& params)
{
	for (auto it = params.begin(); it != params.end(); ++it)
	{
		if (lstrcmp(it->c_str(), L"/p") == 0 || lstrcmp(it->c_str(), L"/P") == 0)
		{
			it->assign(L"-quickPrint");
		}
	}
}

bool isInList(const wchar_t *token2Find, ParamVector& params, bool eraseArg = true)
{
	for (auto it = params.begin(); it != params.end(); ++it)
	{
		if (lstrcmp(token2Find, it->c_str()) == 0)
		{
			if (eraseArg) params.erase(it);
			return true;
		}
	}
	return false;
}

bool getParamVal(wchar_t c, ParamVector & params, std::wstring & value)
{
	value = L"";
	size_t nbItems = params.size();

	for (size_t i = 0; i < nbItems; ++i)
	{
		const wchar_t * token = params.at(i).c_str();
		if (token[0] == '-' && lstrlen(token) >= 2 && token[1] == c) //dash, and enough chars
		{
			value = (token+2);
			if (value.empty())
				return false;

			params.erase(params.begin() + i);
			return true;
		}
	}
	return false;
}

bool getParamValFromString(const wchar_t *str, ParamVector & params, std::wstring & value)
{
	value = L"";
	size_t nbItems = params.size();

	for (size_t i = 0; i < nbItems; ++i)
	{
		const wchar_t * token = params.at(i).c_str();
		std::wstring tokenStr = token;
		size_t pos = tokenStr.find(str);
		if (pos != std::wstring::npos && pos == 0)
		{
			value = (token + lstrlen(str));
			if (value.empty())
				return false;

			params.erase(params.begin() + i);
			return true;
		}
	}
	return false;
}

LangType getLangTypeFromParam(ParamVector & params)
{
	std::wstring langStr;
	if (!getParamVal('l', params, langStr))
		return L_EXTERNAL;
	return NppParameters::getLangIDFromStr(langStr.c_str());
}

std::wstring getLocalizationPathFromParam(ParamVector & params)
{
	std::wstring locStr;
	if (!getParamVal('L', params, locStr))
		return L"";
	locStr = stringToLower(stringReplace(locStr, L"_", L"-")); // convert to lowercase format with "-" as separator
	return NppParameters::getLocPathFromStr(locStr);
}

intptr_t getNumberFromParam(char paramName, ParamVector & params, bool & isParamePresent)
{
	std::wstring numStr;
	if (!getParamVal(paramName, params, numStr))
	{
		isParamePresent = false;
		return -1;
	}
	isParamePresent = true;

	long long res = -1;
	try {
		res = std::stoll(numStr);
	}
	catch (const std::invalid_argument&) // not a number
	{
		return -1;
	}
	catch (const std::out_of_range&) // number is too large
	{
		return -1;
	}
	catch (...)
	{
		return -1;
	}

	return static_cast<intptr_t>(res);
}

std::wstring getEasterEggNameFromParam(ParamVector & params, unsigned char & type)
{
	std::wstring EasterEggName;
	if (!getParamValFromString(L"-qn=", params, EasterEggName))  // get internal easter egg
	{
		if (!getParamValFromString(L"-qt=", params, EasterEggName)) // get user quote from cmdline argument
		{
			if (!getParamValFromString(L"-qf=", params, EasterEggName)) // get user quote from a content of file
				return L"";
			else
			{
				type = 2; // quote content in file
			}
		}
		else
			type = 1; // commandline quote
	}
	else
		type = 0; // easter egg

	if (EasterEggName.c_str()[0] == '"' && EasterEggName.c_str()[EasterEggName.length() - 1] == '"')
	{
		EasterEggName = EasterEggName.substr(1, EasterEggName.length() - 2);
	}

	if (type == 2)
		EasterEggName = relativeFilePathToFullFilePath(EasterEggName.c_str());

	return EasterEggName;
}

int getGhostTypingSpeedFromParam(ParamVector & params)
{
	std::wstring speedStr;
	if (!getParamValFromString(L"-qSpeed", params, speedStr))
		return -1;

	int speed = -1;
	try {
		speed = std::stoi(speedStr, 0);
	}
	catch (...)
	{
		return -1;
	}

	if (speed <= 0 || speed > 3)
		return -1;

	return speed;
}

const wchar_t FLAG_MULTI_INSTANCE[] = L"-multiInst";
const wchar_t FLAG_NO_PLUGIN[] = L"-noPlugin";
const wchar_t FLAG_READONLY[] = L"-ro"; // for current cmdline file(s) only
const wchar_t FLAG_FULL_READONLY[] = L"-fullReadOnly"; // user still can manually toggle OFF the R/O-state of N++ tabs, so saving of the tab filebuffers is possible
const wchar_t FLAG_FULL_READONLY_SAVING_FORBIDDEN[] = L"-fullReadOnlySavingForbidden"; // user cannot toggle R/O-state of N++ tabs, impossible to save opened tab filebuffers
const wchar_t FLAG_NOSESSION[] = L"-nosession";
const wchar_t FLAG_NOTABBAR[] = L"-notabbar";
const wchar_t FLAG_SYSTRAY[] = L"-systemtray";
const wchar_t FLAG_LOADINGTIME[] = L"-loadingTime";
const wchar_t FLAG_HELP[] = L"--help";
const wchar_t FLAG_ALWAYS_ON_TOP[] = L"-alwaysOnTop";
const wchar_t FLAG_OPENSESSIONFILE[] = L"-openSession";
const wchar_t FLAG_RECURSIVE[] = L"-r";
const wchar_t FLAG_FUNCLSTEXPORT[] = L"-export=functionList";
const wchar_t FLAG_PRINTANDQUIT[] = L"-quickPrint";
const wchar_t FLAG_NOTEPAD_COMPATIBILITY[] = L"-notepadStyleCmdline";
const wchar_t FLAG_OPEN_FOLDERS_AS_WORKSPACE[] = L"-openFoldersAsWorkspace";
const wchar_t FLAG_SETTINGS_DIR[] = L"-settingsDir=";
const wchar_t FLAG_TITLEBAR_ADD[] = L"-titleAdd=";
const wchar_t FLAG_TITLEBAR_PREFIX[] = L"-titlePrefix=";
const wchar_t FLAG_APPLY_UDL[] = L"-udl=";
const wchar_t FLAG_PLUGIN_MESSAGE[] = L"-pluginMessage=";
const wchar_t FLAG_MONITOR_FILES[] = L"-monitor";
const wchar_t FLAG_MONITORING_MODE[] = L"-monitoringMode";

static void doException(Notepad_plus_Window& notepad_plus_plus, SYSTEMTIME stExc, std::wstring& strExcBuf, const UINT cExcBufReservedMinLen)
{
	Win32Exception::removeHandler(); // disable exception handler after exception, we don't want corrupt data structures to crash the exception handler
	::MessageBoxW(Notepad_plus_Window::gNppHWND,
		L"Notepad++ will attempt to save any unsaved data.\r\nHowever, data loss is very likely.",
		L"Notepad++ Recovery initiating",
		MB_OK | MB_ICONINFORMATION);

	const DWORD dwTempPathLen = ::GetTempPathW(cExcBufReservedMinLen, strExcBuf.data()); // always normalized with backslash at the end
	if (dwTempPathLen == 0) // GetTempPath never returns more than MAX_PATH+1
	{
		strExcBuf = L"Failed to get TEMP location for the recovery output! (error " + std::to_wstring(::GetLastError()) + L")";
		::MessageBoxW(Notepad_plus_Window::gNppHWND, strExcBuf.c_str(), L"Notepad++ Recovery failure", MB_OK | MB_ICONERROR);
	}
	else
	{
		if ((cExcBufReservedMinLen - dwTempPathLen) < (_countof(L"Notepad++_RECOVERY_yyyymmdd_hhmmss") - 1))
		{
			::MessageBoxW(Notepad_plus_Window::gNppHWND,
				L"Failed to establish location for the recovery output, string buffer too small!",
				L"Notepad++ Recovery failure", MB_OK | MB_ICONERROR);
		}
		else
		{
			int nWCharsWritten = wsprintfW(strExcBuf.data() + dwTempPathLen, L"Notepad++_RECOVERY_%04u%02u%02u_%02u%02u%02u",
				stExc.wYear, stExc.wMonth, stExc.wDay, stExc.wHour, stExc.wMinute, stExc.wSecond);

			if (nWCharsWritten == (_countof(L"Notepad++_RECOVERY_yyyymmdd_hhmmss") - 1))
				strExcBuf.resize(dwTempPathLen + nWCharsWritten);
			else
				strExcBuf.resize(dwTempPathLen - 1); // -1 ... strip the GetTempPathW ending backslash

			bool res = notepad_plus_plus.emergency(strExcBuf.c_str());
			if (res)
			{
				strExcBuf +=
					L"\\\r\n\r\nNotepad++ was able to successfully recover some unsaved documents to the destination above, or nothing to be saved could be found.";
				::MessageBoxW(Notepad_plus_Window::gNppHWND, strExcBuf.c_str(), L"Notepad++ Recovery success", MB_OK | MB_ICONINFORMATION);
			}
			else
			{
				::MessageBoxW(Notepad_plus_Window::gNppHWND,
					L"Unfortunately, Notepad++ was not able to save your work. We are sorry for any data lost.",
					L"Notepad++ Recovery failure", MB_OK | MB_ICONERROR);
			}
		}
	}
}

// Looks for -z arguments and strips command line arguments following those, if any
void stripIgnoredParams(ParamVector & params)
{
	for (auto it = params.begin(); it != params.end(); )
	{
		if (lstrcmp(it->c_str(), L"-z") == 0)
		{
			auto nextIt = std::next(it);
			if ( nextIt != params.end() )
			{
				params.erase(nextIt);
			}
			it = params.erase(it);
		}
		else
		{
			++it;
		}
	}
}

bool launchUpdater(const std::wstring& updaterFullPath, const std::wstring& updaterDir)
{
	NppParameters& nppParameters = NppParameters::getInstance();
	NppGUI& nppGui = nppParameters.getNppGUI();

	// check if update interval elapsed
	Date today(0);
	if (today < nppGui._autoUpdateOpt._nextUpdateDate)
		return false;

	std::wstring updaterParams;
	nppParameters.buildGupParams(updaterParams);

	Process updater(updaterFullPath.c_str(), updaterParams.c_str(), updaterDir.c_str());
	updater.run();

	// Update next update date
	if (nppGui._autoUpdateOpt._intervalDays < 0) // Make sure interval days value is positive
		nppGui._autoUpdateOpt._intervalDays = 0 - nppGui._autoUpdateOpt._intervalDays;
	nppGui._autoUpdateOpt._nextUpdateDate = Date(nppGui._autoUpdateOpt._intervalDays);

	return true;
}


DWORD nppUacSave(const wchar_t* protectedFilePath2Save, size_t size, const wchar_t* wszOnetimeGuid)
{
	if ( (lstrlenW(protectedFilePath2Save) == 0) || (lstrlenW(wszOnetimeGuid) == 0)) // safe check (lstrlen returns 0 for possible nullptr)
		return ERROR_INVALID_PARAMETER;

	std::wstring uniqueMappingName = NPP_MAPPING_PREFIX;
	uniqueMappingName += wszOnetimeGuid;
	HANDLE hMapping = ::OpenFileMappingW(FILE_MAP_READ, FALSE, uniqueMappingName.c_str());
	if (!hMapping)
		return ::GetLastError();

	DWORD dwRetCode = NO_ERROR;

	// copy the content out of the section, then release it
	std::string content;
	void* p = ::MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, size);
	if (!p)
	{
		dwRetCode = ::GetLastError();
	}
	else
	{
		try {
			content.assign(static_cast<const char*>(p), size);
		}
		catch (const std::exception&) { dwRetCode = ERROR_NOT_ENOUGH_MEMORY; }
		::UnmapViewOfFile(p);
		p = nullptr;
	}
	::CloseHandle(hMapping);
	hMapping = NULL;

	if (dwRetCode != NO_ERROR)
		return dwRetCode;

	bool isOutputReadOnly = false;
	bool isOutputHidden = false;
	bool isOutputSystem = false;
	WIN32_FILE_ATTRIBUTE_DATA attributes{};
	attributes.dwFileAttributes = INVALID_FILE_ATTRIBUTES;
	if (getFileAttributesExWithTimeout(protectedFilePath2Save, &attributes))
	{
		if (attributes.dwFileAttributes != INVALID_FILE_ATTRIBUTES && !(attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
		{
			isOutputReadOnly = (attributes.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
			isOutputHidden = (attributes.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0;
			isOutputSystem = (attributes.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) != 0;
			if (isOutputReadOnly) attributes.dwFileAttributes &= ~FILE_ATTRIBUTE_READONLY;
			if (isOutputHidden) attributes.dwFileAttributes &= ~FILE_ATTRIBUTE_HIDDEN;
			if (isOutputSystem) attributes.dwFileAttributes &= ~FILE_ATTRIBUTE_SYSTEM;
			if (isOutputReadOnly || isOutputHidden || isOutputSystem)
				::SetFileAttributes(protectedFilePath2Save, attributes.dwFileAttributes); // temporarily remove the problematic ones
		}
	}

	dwRetCode = writeFileContentEx(protectedFilePath2Save, content.data(), content.size());

	// set back the possible original file attributes
	if (isOutputReadOnly || isOutputHidden || isOutputSystem)
	{
		if (isOutputReadOnly) attributes.dwFileAttributes |= FILE_ATTRIBUTE_READONLY;
		if (isOutputHidden) attributes.dwFileAttributes |= FILE_ATTRIBUTE_HIDDEN;
		if (isOutputSystem) attributes.dwFileAttributes |= FILE_ATTRIBUTE_SYSTEM;
		::SetFileAttributes(protectedFilePath2Save, attributes.dwFileAttributes);
	}

	return dwRetCode;
}

DWORD nppUacSetFileAttributes(const DWORD dwFileAttribs, const wchar_t* wszFilePath)
{
	if (lstrlenW(wszFilePath) == 0) // safe check (lstrlen returns 0 for possible nullptr)
		return ERROR_INVALID_PARAMETER;
	if (!doesFileExist(wszFilePath))
		return ERROR_FILE_NOT_FOUND;
	if (dwFileAttribs == INVALID_FILE_ATTRIBUTES || (dwFileAttribs & FILE_ATTRIBUTE_DIRECTORY))
		return ERROR_INVALID_PARAMETER;

	if (!::SetFileAttributes(wszFilePath, dwFileAttribs))
		return ::GetLastError();

	return ERROR_SUCCESS;
}

DWORD nppUacMoveFile(const wchar_t* wszOriginalFilePath, const wchar_t* wszNewFilePath)
{
	if ((lstrlenW(wszOriginalFilePath) == 0) || (lstrlenW(wszNewFilePath) == 0)) // safe check (lstrlen returns 0 for possible nullptr)
		return ERROR_INVALID_PARAMETER;
	if (!doesFileExist(wszOriginalFilePath))
		return ERROR_FILE_NOT_FOUND;

	if (!::MoveFileEx(wszOriginalFilePath, wszNewFilePath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH))
		return ::GetLastError();
	else
		return ERROR_SUCCESS;
}

DWORD nppUacCreateEmptyFile(const wchar_t* wszNewEmptyFilePath)
{
	if (lstrlenW(wszNewEmptyFilePath) == 0) // safe check (lstrlen returns 0 for possible nullptr)
		return ERROR_INVALID_PARAMETER;
	if (doesFileExist(wszNewEmptyFilePath))
		return ERROR_FILE_EXISTS;

	Win32_IO_File file(wszNewEmptyFilePath);
	if (!file.isOpened())
		return file.getLastErrorCode();

	return ERROR_SUCCESS;
}

// Checks the parent process if it is the same notepad++.exe module.
bool isParentProcessThisNotepadPlusPlusModule()
{
	DWORD currentPid = ::GetCurrentProcessId();
	DWORD parentPid = 0;

	HANDLE hSnap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (hSnap == INVALID_HANDLE_VALUE)
		return false;

	PROCESSENTRY32W pe32{};
	pe32.dwSize = sizeof(pe32);

	bool found = false;
	if (::Process32FirstW(hSnap, &pe32))
	{
		do
		{
			if (pe32.th32ProcessID == currentPid)
			{
				parentPid = pe32.th32ParentProcessID;
				found = true;
				break;
			}
		} while (::Process32NextW(hSnap, &pe32));
	}
	::CloseHandle(hSnap);

	if (!found || parentPid == 0)
		return false;

	HANDLE hParent = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parentPid);
	if (hParent == nullptr)
		return false; // parent gone or inaccessible

	wchar_t parentPath[MAX_PATH] {};
	DWORD parentPathLen = MAX_PATH;
	bool gotPath = ::QueryFullProcessImageNameW(hParent, 0, parentPath, &parentPathLen) != 0;
	if (!gotPath)
	{
		::CloseHandle(hParent);
		return false;
	}

	wchar_t selfImagePath[MAX_PATH] = {};
	DWORD dwSizeSelf = MAX_PATH;
	if (!::QueryFullProcessImageNameW(::GetCurrentProcess(), 0, selfImagePath, &dwSizeSelf))
	{
		::CloseHandle(hParent);
		return false;
	}

	::CloseHandle(hParent);

	if (_wcsicmp(parentPath, selfImagePath) == 0)
	{
		return true;
	}
	else
	{
		return false; // parent is not this notepad++.exe module
	}
}


} // namespace


std::chrono::steady_clock::time_point g_nppStartTimePoint{};

static std::vector<NppDigest> g_pendingIpcDigests;
static LRESULT CALLBACK IpcSenderProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	if (msg == WM_COPYDATA)
	{
		const auto* c = reinterpret_cast<const COPYDATASTRUCT*>(lp);

		// Check if the message is a confirmation of a previously sent IPC message
		if (c && c->lpData && c->dwData == NPP_COPYDATA_CONFIRM && c->cbData == sizeof(NppDigest))
		{
			// Find the digest matches any of the pending IPC digests
			for (auto it = g_pendingIpcDigests.begin(); it != g_pendingIpcDigests.end(); ++it)
			{
				// If the digest matches, remove it from the pending list and return a confirmation code
				if (memcmp(it->data(), c->lpData, sizeof(NppDigest)) == 0)
				{
					g_pendingIpcDigests.erase(it);     // one-shot: a confirmation can't be replayed
					return NPP_CONFIRM_MAGIC;
				}
			}
		}

		return 0;
	}
	return ::DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE /*hPrevInstance*/, _In_ PWSTR pCmdLine, _In_ int /*nShowCmd*/)
{
	g_nppStartTimePoint = std::chrono::steady_clock::now();
	
	// Notepad++ UAC OPS /////////////////////////////////////////////////////////////////////////////////////////////
	if ((lstrlenW(pCmdLine) > 0) && (__argc >= 2)) // safe (if pCmdLine is NULL, lstrlen returns 0)
	{
		const std::wstring nppUacOpSign = __wargv[1];
		if (nppUacOpSign.starts_with(NPP_UAC_OP_PREFIX))
		{
			// Check the parent caller to ensure it is Notepad++ and not some other process
			if (!isParentProcessThisNotepadPlusPlusModule())
			{
				::MessageBox(Notepad_plus_Window::gNppHWND, L"The parent process is not Notepad++. Aborting the operation for security reasons.", L"Notepad++ UAC OPS Warning", MB_OK | MB_ICONERROR);
				return static_cast<int>(ERROR_ACCESS_DENIED);
			}

			if ((__argc == 5) && (nppUacOpSign == NPP_UAC_SAVE_SIGN))
			{
				// __wargv[x]: 2 ... protectedFilePath2Save, 3 ... content size in bytes, 4 ... one-time GUID
				DWORD dwError = NO_ERROR;
				try {
					const size_t contentSize = static_cast<size_t>(std::stoull(std::wstring(__wargv[3])));
					dwError = nppUacSave(__wargv[2], contentSize, __wargv[4]);
				}
				catch ([[maybe_unused]] const std::exception& e)
				{
					dwError = ERROR_INVALID_PARAMETER; // conversion error (check e.what() for details)
				}
				return static_cast<int>(dwError);
			}

			if ((__argc == 4) && (nppUacOpSign == NPP_UAC_SETFILEATTRIBUTES_SIGN))
			{
				// __wargv[x]: 2 ... dwFileAttributes (string), 3  ...  filePath
				try {
					return static_cast<int>(nppUacSetFileAttributes(static_cast<DWORD>(std::stoul(std::wstring(__wargv[2]))), __wargv[3]));
				}
				catch ([[maybe_unused]] const std::exception& e)
				{
					return static_cast<int>(ERROR_INVALID_PARAMETER); // conversion error (check e.what() for details)
				}
			}

			if ((__argc == 4) && (nppUacOpSign == NPP_UAC_MOVEFILE_SIGN))
			{
				// __wargv[x]: 2 ... originalFilePath, 3  ...  newFilePath
				return static_cast<int>(nppUacMoveFile(__wargv[2], __wargv[3]));
			}

			if ((__argc == 3) && (nppUacOpSign == NPP_UAC_CREATEEMPTYFILE_SIGN))
			{
				// __wargv[x]: 2 ... newEmptyFilePath
				return static_cast<int>(nppUacCreateEmptyFile(__wargv[2]));
			}

			return static_cast<int>(ERROR_INVALID_PARAMETER);
		}
	} // Notepad++ UAC OPS////////////////////////////////////////////////////////////////////////////////////////////

	bool TheFirstOne = true;
	::SetLastError(NO_ERROR);
	::CreateMutex(NULL, false, L"nppInstance");
	if (::GetLastError() == ERROR_ALREADY_EXISTS)
		TheFirstOne = false;

	std::wstring cmdLineString = pCmdLine ? pCmdLine : L"";
	ParamVector params;
	parseCommandLine(pCmdLine, params);


	// Convert commandline to notepad-compatible format, if applicable
	// For treating "-notepadStyleCmdline" "/P" and "-z"
	stripIgnoredParams(params);
	if ( isInList(FLAG_NOTEPAD_COMPATIBILITY, params) )
	{
		convertParamsToNotepadStyle(params);
	}

	bool isParamePresent;
	bool isMultiInst = isInList(FLAG_MULTI_INSTANCE, params);
	bool doFunctionListExport = isInList(FLAG_FUNCLSTEXPORT, params);
	bool doPrintAndQuit = isInList(FLAG_PRINTANDQUIT, params);

	CmdLineParams cmdLineParams;
	cmdLineParams._displayCmdLineArgs = isInList(FLAG_HELP, params);
	cmdLineParams._isNoTab = isInList(FLAG_NOTABBAR, params);
	cmdLineParams._isNoPlugin = isInList(FLAG_NO_PLUGIN, params);
	cmdLineParams._isReadOnly = isInList(FLAG_READONLY, params);
	cmdLineParams._isFullReadOnly = isInList(FLAG_FULL_READONLY, params);
	cmdLineParams._isFullReadOnlySavingForbidden = isInList(FLAG_FULL_READONLY_SAVING_FORBIDDEN, params);
	cmdLineParams._isNoSession = isInList(FLAG_NOSESSION, params);
	cmdLineParams._isPreLaunch = isInList(FLAG_SYSTRAY, params);
	cmdLineParams._alwaysOnTop = isInList(FLAG_ALWAYS_ON_TOP, params);
	cmdLineParams._showLoadingTime = isInList(FLAG_LOADINGTIME, params);
	cmdLineParams._isSessionFile = isInList(FLAG_OPENSESSIONFILE, params);
	cmdLineParams._isRecursive = isInList(FLAG_RECURSIVE, params);
	cmdLineParams._openFoldersAsWorkspace = isInList(FLAG_OPEN_FOLDERS_AS_WORKSPACE, params);
	cmdLineParams._monitorFiles = isInList(FLAG_MONITOR_FILES, params);
	cmdLineParams._monitoringMode = isInList(FLAG_MONITORING_MODE, params);

	cmdLineParams._langType = getLangTypeFromParam(params);
	cmdLineParams._localizationPath = getLocalizationPathFromParam(params);
	cmdLineParams._easterEggName = getEasterEggNameFromParam(params, cmdLineParams._quoteType);
	cmdLineParams._ghostTypingSpeed = getGhostTypingSpeedFromParam(params);

	std::wstring pluginMessage;
	if (getParamValFromString(FLAG_PLUGIN_MESSAGE, params, pluginMessage))
	{
		if (pluginMessage.length() >= 2 && (pluginMessage.front() == '"' && pluginMessage.back() == '"'))
		{
			pluginMessage = pluginMessage.substr(1, pluginMessage.length() - 2);
		}
		cmdLineParams._pluginMessage = pluginMessage;
	}

	// getNumberFromParam should be run at the end, to not consuming the other params
	cmdLineParams._line2go = getNumberFromParam('n', params, isParamePresent);
	cmdLineParams._column2go = getNumberFromParam('c', params, isParamePresent);
	cmdLineParams._pos2go = getNumberFromParam('p', params, isParamePresent);
	cmdLineParams._point.x = static_cast<LONG>(getNumberFromParam('x', params, cmdLineParams._isPointXValid));
	cmdLineParams._point.y = static_cast<LONG>(getNumberFromParam('y', params, cmdLineParams._isPointYValid));

	NppParameters& nppParameters = NppParameters::getInstance();

	nppParameters.setCmdLineString(cmdLineString);

	std::wstring path;
	if (getParamValFromString(FLAG_SETTINGS_DIR, params, path))
	{
		// path could contain double quotes if path contains white space
		if (path.c_str()[0] == '"' && path.c_str()[path.length() - 1] == '"')
		{
			path = path.substr(1, path.length() - 2);
		}
		nppParameters.setCmdSettingsDir(path);
	}

	std::wstring titleBarAdditional;
	if (getParamValFromString(FLAG_TITLEBAR_ADD, params, titleBarAdditional))
	{
		if (titleBarAdditional.length() >= 2)
		{
			if (titleBarAdditional.front() == '"' && titleBarAdditional.back() == '"')
			{
				titleBarAdditional = titleBarAdditional.substr(1, titleBarAdditional.length() - 2);
			}
		}
		nppParameters.setTitleBarAdd(titleBarAdditional);
	}

	std::wstring titleBarPrefix;
	if (getParamValFromString(FLAG_TITLEBAR_PREFIX, params, titleBarPrefix))
	{
		if (titleBarPrefix.length() >= 2)
		{
			if (titleBarPrefix.front() == '"' && titleBarPrefix.back() == '"')
			{
				titleBarPrefix = titleBarPrefix.substr(1, titleBarPrefix.length() - 2);
			}
		}
		nppParameters.setTitleBarPre(titleBarPrefix);
	}

	std::wstring udlName;
	if (getParamValFromString(FLAG_APPLY_UDL, params, udlName))
	{
		if (udlName.length() >= 2)
		{
			if (udlName.front() == '"' && udlName.back() == '"')
			{
				udlName = udlName.substr(1, udlName.length() - 2);
			}
		}
		cmdLineParams._udlName = udlName;
	}

	if (cmdLineParams._localizationPath != L"")
	{
		// setStartWithLocFileName() should be called before parameters are loaded
		nppParameters.setStartWithLocFileName(cmdLineParams._localizationPath);
	}

	nppParameters.load();

	NppGUI & nppGui = nppParameters.getNppGUI();

	NppDarkMode::initDarkMode();
	DPIManagerV2::initDpiAPI();

	bool doUpdateNpp = nppGui._autoUpdateOpt._doAutoUpdate != NppGUI::autoupdate_disabled;
	bool updateAtExit = nppGui._autoUpdateOpt._doAutoUpdate == NppGUI::autoupdate_on_exit;
	bool doUpdatePluginList = nppGui._autoUpdateOpt._doAutoUpdate != NppGUI::autoupdate_disabled;

	if (doFunctionListExport || doPrintAndQuit) // export functionlist feature will serialize functionlist on the disk, then exit Notepad++. So it's important to not launch into existing instance, and keep it silent.
	{
		isMultiInst = true;
		doUpdateNpp = doUpdatePluginList = false;
		cmdLineParams._isNoSession = true;
	}

	nppParameters.setFunctionListExportBoolean(doFunctionListExport);
	nppParameters.setPrintAndExitBoolean(doPrintAndQuit);

	// override the settings if notepad style is present
	if (nppParameters.asNotepadStyle())
	{
		isMultiInst = true;
		cmdLineParams._isNoTab = true;
		cmdLineParams._isNoSession = true;
	}

	// override the settings if multiInst is chosen by user in the preference dialog
	const NppGUI & nppGUI = nppParameters.getNppGUI();
	if (nppGUI._multiInstSetting == multiInst)
	{
		isMultiInst = true;
		// Only the first launch remembers the session
		if (!TheFirstOne)
			cmdLineParams._isNoSession = true;
	}

	std::wstring quotFileNames = L"";
	// tell the running instance the FULL path to the new files to load
	size_t nbFilesToOpen = params.size();

	for (size_t i = 0; i < nbFilesToOpen; ++i)
	{
		const wchar_t * currentFile = params.at(i).c_str();
		if (currentFile[0])
		{
			//check if relative or full path. Relative paths don't have a colon for driveletter

			quotFileNames += L"\"";
			quotFileNames += relativeFilePathToFullFilePath(currentFile);
			quotFileNames += L"\" ";
		}
	}

	//Only after loading all the file paths set the working directory
	::SetCurrentDirectory(NppParameters::getInstance().getNppPath().c_str());	//force working directory to path of module, preventing lock

	// While using Explorer context menu "Edit with Notepad++" to open files into an existing Notepad++ instance
	if ((!isMultiInst) && (!TheFirstOne))
	{
		HWND hNotepad_plus = ::FindWindow(Notepad_plus_Window::getClassName(), NULL);
		for (int i = 0 ;!hNotepad_plus && i < 5 ; ++i)
		{
			Sleep(100);
			hNotepad_plus = ::FindWindow(Notepad_plus_Window::getClassName(), NULL);
		}

		if (hNotepad_plus)
		{
			// First of all, destroy static object NppParameters
			nppParameters.destroyInstance();

			// Restore the window, bring it to front, etc
			bool isInSystemTray = ::SendMessage(hNotepad_plus, NPPM_INTERNAL_RESTOREFROMMINIMIZED, 0, 0);

			if (!isInSystemTray)
			{
				int sw = 0;

				if (::IsZoomed(hNotepad_plus))
					sw = SW_MAXIMIZE;
				else if (::IsIconic(hNotepad_plus))
					sw = SW_RESTORE;

				if (sw != 0)
					::ShowWindow(hNotepad_plus, sw);
			}
			::SetForegroundWindow(hNotepad_plus);

			if (params.size() > 0                         // if there are files to open, use the WM_COPYDATA system
				|| !cmdLineParams._pluginMessage.empty()) // or pluginMessage is present, use the WM_COPYDATA system as well
			{
				static const wchar_t* className = L"NppIpcSenderWnd";
				WNDCLASSW wc{};
				wc.lpfnWndProc = IpcSenderProc;
				wc.hInstance = hInstance;
				wc.lpszClassName = className;
				RegisterClassW(&wc);

				// HWND_MESSAGE: message-only window, never visible, no taskbar entry
				HWND hIpcSender = CreateWindowExW(0, className, L"", 0, 0, 0, 0, 0,	HWND_MESSAGE, NULL, hInstance, NULL);
				::ChangeWindowMessageFilterEx(hIpcSender, WM_COPYDATA, MSGFLT_ALLOW, nullptr);

				CmdLineParamsDTO dto = CmdLineParamsDTO::FromCmdLineParams(cmdLineParams);

				COPYDATASTRUCT paramData{};
				paramData.dwData = COPYDATA_PARAMS;
				paramData.lpData = &dto;
				paramData.cbData = sizeof(dto);

				COPYDATASTRUCT cmdLineData{};
				cmdLineData.dwData = COPYDATA_FULL_CMDLINE;
				cmdLineData.lpData = (void*)cmdLineString.c_str();
				cmdLineData.cbData = static_cast<DWORD>((cmdLineString.length() + 1) * sizeof(wchar_t));

				COPYDATASTRUCT fileNamesData{};
				fileNamesData.dwData = COPYDATA_FILENAMESW;
				fileNamesData.lpData = (void *)quotFileNames.c_str();
				fileNamesData.cbData = static_cast<DWORD>((quotFileNames.length() + 1) * sizeof(wchar_t));

				// store the digests of the data to be sent, so that we can verify the confirmation messages
				g_pendingIpcDigests.clear();
				for (const COPYDATASTRUCT* c : { &paramData, &cmdLineData, &fileNamesData })
				{
					NppDigest d;
					if (nppCopyDataDigest(c->dwData, c->lpData, c->cbData, d))
						g_pendingIpcDigests.push_back(d);
				}

				::SendMessage(hNotepad_plus, WM_COPYDATA, reinterpret_cast<WPARAM>(hIpcSender), reinterpret_cast<LPARAM>(&paramData));
				::SendMessage(hNotepad_plus, WM_COPYDATA, reinterpret_cast<WPARAM>(hIpcSender), reinterpret_cast<LPARAM>(&cmdLineData));
				::SendMessage(hNotepad_plus, WM_COPYDATA, reinterpret_cast<WPARAM>(hIpcSender), reinterpret_cast<LPARAM>(&fileNamesData));

				g_pendingIpcDigests.clear();
				::DestroyWindow(hIpcSender);
			}
			return 0;
		}
	}

	auto upNotepadWindow = std::make_unique<Notepad_plus_Window>();
	Notepad_plus_Window & notepad_plus_plus = *upNotepadWindow.get();

	std::wstring updaterDir = nppParameters.getNppPath();
	updaterDir += L"\\updater\\";

	std::wstring updaterFullPath = updaterDir + L"gup.exe";

	bool isUpExist = nppGui._doesExistUpdater = doesFileExist(updaterFullPath.c_str());

	// wingup doesn't work with the obsolete security layer (API) under xp since downloads are secured with SSL on notepad-plus-plus.org
	winVer ver = nppParameters.getWinVersion();
	bool isGtXP = ver > WV_XP;

	SecurityGuard securityGuard;
	bool isSignatureOK = securityGuard.checkModule(updaterFullPath, nm_gup);

	if (TheFirstOne && isUpExist && isGtXP && isSignatureOK && doUpdateNpp && !updateAtExit && !nppParameters.isNppAutoUpdateDisabled())
	{
		launchUpdater(updaterFullPath, updaterDir);
	}

	MSG msg{};
	msg.wParam = 0;
	Win32Exception::installHandler();
	MiniDumper mdump; // for debugging purposes
	bool isException = false;
	int iExceptionCode = 0;
	static constexpr int EXC_CODE_CPP = static_cast<int>(0xE06D7363u);
	static constexpr int EXC_CODE_UNKNOWN = static_cast<int>(0xC0000001u); // STATUS_UNSUCCESSFUL (better here than STATUS_UNHANDLED_EXCEPTION 0xC0000144)
	SYSTEMTIME stException{};
	static constexpr unsigned int cExcBufReservedMinLen = 1023;
	std::wstring strExcBuf(cExcBufReservedMinLen + 1, L'\0');
	try {
		notepad_plus_plus.init(hInstance, NULL, quotFileNames.c_str(), &cmdLineParams);
		allowForbidPrivilegeMessages(notepad_plus_plus, ver);
		bool going = true;
		while (going)
		{
			going = ::GetMessageW(&msg, NULL, 0, 0) != 0;
			if (going)
			{
				// if the message doesn't belong to the notepad_plus_plus's dialog
				if (!notepad_plus_plus.isDlgsMsg(&msg))
				{
					if (::TranslateAccelerator(notepad_plus_plus.getHSelf(), notepad_plus_plus.getAccTable(), &msg) == 0)
					{
						::TranslateMessage(&msg);
						::DispatchMessageW(&msg);
					}
				}
			}
		}
	}
	catch (int i)
	{
		::GetLocalTime(&stException);
		isException = true;
		iExceptionCode = i;
		strExcBuf = L"God Damned Exception: " + std::to_wstring(i);
		::MessageBoxW(Notepad_plus_Window::gNppHWND, strExcBuf.c_str(), L"Notepad++ Int Exception", MB_OK | MB_ICONERROR);
		doException(notepad_plus_plus, stException, strExcBuf, cExcBufReservedMinLen);
	}
	catch (std::runtime_error& ex)
	{
		::GetLocalTime(&stException);
		isException = true;
		iExceptionCode = EXC_CODE_CPP;
		::MessageBoxA(Notepad_plus_Window::gNppHWND, ex.what(), "Notepad++ Runtime Exception", MB_OK | MB_ICONERROR);
		doException(notepad_plus_plus, stException, strExcBuf, cExcBufReservedMinLen);
	}
	catch (const Win32Exception& ex)
	{
		::GetLocalTime(&stException);
		isException = true;
		iExceptionCode = static_cast<int>(ex.code());
		wsprintfW(strExcBuf.data(),
			L"An exception occurred. Notepad++ cannot recover and must be shut down!\r\n\r\nThe exception details are as follows:\r\nCode:\t0x%08X\r\nType:\t%S\r\nException address: 0x%p",
			ex.code(), ex.what(), ex.where());
		::MessageBoxW(Notepad_plus_Window::gNppHWND, strExcBuf.c_str(), L"Notepad++ Win32Exception", MB_OK | MB_ICONERROR);
		mdump.writeDump(ex.info(), stException);
		doException(notepad_plus_plus, stException, strExcBuf, cExcBufReservedMinLen);
	}
	catch (std::exception& ex)
	{
		::GetLocalTime(&stException);
		isException = true;
		iExceptionCode = EXC_CODE_CPP;
		::MessageBoxA(Notepad_plus_Window::gNppHWND, ex.what(), "Notepad++ General Exception", MB_OK | MB_ICONERROR);
		doException(notepad_plus_plus, stException, strExcBuf, cExcBufReservedMinLen);
	}
	catch (...) // this shouldn't ever have to happen
	{
		::GetLocalTime(&stException);
		isException = true;
		iExceptionCode = EXC_CODE_UNKNOWN;
		::MessageBoxW(Notepad_plus_Window::gNppHWND, L"An exception that we did not yet found its name is just caught!",
			L"Notepad++ Unknown Exception", MB_OK | MB_ICONERROR);
		doException(notepad_plus_plus, stException, strExcBuf, cExcBufReservedMinLen);
	}

	doUpdateNpp = nppGui._autoUpdateOpt._doAutoUpdate != NppGUI::autoupdate_disabled; // refresh, maybe user activated these opts in Preferences
	updateAtExit = nppGui._autoUpdateOpt._doAutoUpdate == NppGUI::autoupdate_on_exit; // refresh
	if (!isException && !nppParameters.isEndSessionCritical() && TheFirstOne && isUpExist && isGtXP && isSignatureOK && doUpdateNpp && updateAtExit)
	{
		if (launchUpdater(updaterFullPath, updaterDir))
		{
			// for updating the nextUpdateDate in the already saved config.xml
			nppParameters.createXmlTreeFromGUIParams();
			nppParameters.saveConfig_xml();
		}
	}

	return isException ? iExceptionCode : static_cast<int>(msg.wParam);
}
