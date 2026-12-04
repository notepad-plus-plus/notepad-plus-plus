// This file is part of Notepad++ project
// Copyright (C)2025 Don HO <don.h@free.fr>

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


#include "recentClosedFileList.h"
#include "menuCmdID.h"
#include "localization.h"

using namespace std;

void RecentClosedFileList::initMenu(HMENU hParentMenu, int idBase, int pos, Accelerator *pAccelerator)
{
	_hParentMenu = hParentMenu;
	_idBase = idBase;
	_posBase = pos;
	_pAccelerator = pAccelerator;

	// "Recently Closed Files" popup
	wstring recentlyClosedFiles;
	NativeLangSpeaker *pNativeLangSpeaker = NppParameters::getInstance().getNativeLangSpeaker();
	if (pNativeLangSpeaker)
		recentlyClosedFiles = pNativeLangSpeaker->getSubMenuEntryName("file-recentlyClosedFiles");
	if (recentlyClosedFiles == L"")
		recentlyClosedFiles = L"Recently &Closed Files";

	_hMenu = ::CreatePopupMenu();
	::InsertMenu(_hParentMenu, _posBase, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(_hMenu), recentlyClosedFiles.c_str());
	updateMenu();
}

void RecentClosedFileList::updateMenu()
{
	if (!_hMenu)
		return;

	//Remove all menu items
	for (int i = 0; i < getSize(); ++i)
	{
		::RemoveMenu(_hMenu, _idBase + i, MF_BYCOMMAND);
	}
	//Then readd them, so everything stays in sync
	for (int i = 0; i < getSize(); ++i)
	{
		::InsertMenu(_hMenu, i, MF_BYPOSITION, _idBase + i, getDisplayText(i).c_str());
	}

	if (_pAccelerator)
		_pAccelerator->updateFullMenu();
}

void RecentClosedFileList::add(const wchar_t *fn)
{
	int index = find(fn);
	if (index != -1)
		_entries.erase(_entries.begin() + index);	//already in list, bump to the top

	SYSTEMTIME closeTime;
	::GetLocalTime(&closeTime);

	Entry newEntry;
	newEntry._path = fn;
	newEntry._closeTime = closeTime;
	_entries.push_front(newEntry);

	while (_entries.size() > static_cast<size_t>(MAX_NB_FILE))
		_entries.pop_back();

	updateMenu();
}

void RecentClosedFileList::clear()
{
	_entries.clear();
	updateMenu();
}

int RecentClosedFileList::find(const wchar_t *fn) const
{
	for (size_t i = 0; i < _entries.size(); ++i)
	{
		if (_entries[i]._path == fn)
		{
			return static_cast<int>(i);
		}
	}
	return -1;
}

std::wstring & RecentClosedFileList::getItem(int index)
{
	return _entries.at(index)._path;	//if not found, throw
}

std::wstring RecentClosedFileList::getDisplayText(int index) const
{
	const Entry & entry = _entries.at(index);
	const SYSTEMTIME & st = entry._closeTime;

	wchar_t timeStr[64];
	// Windows date and time (local): " (yyyy-MM-dd HH:mm:ss)"
	::swprintf_s(timeStr, _countof(timeStr), L" (%04d-%02d-%02d %02d:%02d:%02d)",
		st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

	return entry._path + timeStr;
}
