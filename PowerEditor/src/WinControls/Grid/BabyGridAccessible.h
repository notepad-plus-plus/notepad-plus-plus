// This file is part of Notepad++ project
// Copyright (C)2026 Don HO <don.h@free.fr>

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

#include <windows.h>

class BabyGridUiaProvider;

// UI Automation support of BabyGrid, so screen readers (NVDA, Narrator...) can read and navigate the grid:
// the grid is exposed as a list, and each grid row as a list item named with the texts of the row cells.
class BabyGridAccessible final
{
public:
	BabyGridAccessible() = default;
	~BabyGridAccessible() = default;
	BabyGridAccessible(const BabyGridAccessible&) = delete;
	BabyGridAccessible& operator=(const BabyGridAccessible&) = delete;

	// WM_GETOBJECT handler of the grid
	LRESULT onGetObject(HWND hGrid, WPARAM wParam, LPARAM lParam);

	// To call when the current row has changed or when the grid gets the focus.
	// The UI Automation events are raised later on BGM_RAISEUIAEVENTS, when the grid has scrolled to the current row.
	void notifyCurrentRowChanged(HWND hGrid);

	// To call when all the rows are removed (BGM_CLEARGRID), before the grid is filled again.
	// The rows given before to the clients become not available, and the clients are told to get the new rows on BGM_RAISEUIAEVENTS.
	void notifyRowsReplaced(HWND hGrid);

	// BGM_RAISEUIAEVENTS handler of the grid
	void raiseEvents();

	// WM_DESTROY handler of the grid
	void release(HWND hGrid);

private:
	void postEvents(HWND hGrid);

	BabyGridUiaProvider* _pProvider = nullptr;
	bool _isEventPending = false;
	bool _areRowsReplaced = false;
};
