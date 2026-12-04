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


#pragma once

#include "Parameters.h"
#include <deque>

class RecentClosedFileList
{
public:
	static constexpr int MAX_NB_FILE = 10;

	void initMenu(HMENU hParentMenu, int idBase, int pos, Accelerator *pAccelerator);
	void updateMenu();

	void add(const wchar_t *fn);
	void clear();
	bool empty() const {
		return _entries.empty();
	}

	int getSize() const {
		return static_cast<int>(_entries.size());
	}

	std::wstring & getItem(int index);	//use 0-based index

private:
	struct Entry {
		std::wstring _path;
		SYSTEMTIME _closeTime;
	};

	std::deque<Entry> _entries;
	Accelerator *_pAccelerator = nullptr;

	// For the menu
	HMENU _hParentMenu = nullptr;
	HMENU _hMenu = nullptr;
	int _posBase = -1;
	int _idBase = -1;

	int find(const wchar_t *fn) const;
	std::wstring getDisplayText(int index) const;
};
