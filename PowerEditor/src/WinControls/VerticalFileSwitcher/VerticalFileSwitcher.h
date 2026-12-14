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


#pragma once

#include <windows.h>

#include <string>
#include <vector>

#include "Buffer.h"
#include "DockingDlgInterface.h"
#include "TaskListDlg.h"
#include "VerticalFileSwitcher_rc.h"
#include "VerticalFileSwitcherListView.h"

#define FS_PROJECTPANELTITLE		L"Document List"

enum class SortDirection
{
	NONE = -1,
	UP,
	DOWN
};

struct sortCompareData {
  HWND hListView = nullptr;
  int columnIndex = 0;
  SortDirection sortDirection = SortDirection::UP;
};

class VerticalFileSwitcher : public DockingDlgInterface {
public:
	VerticalFileSwitcher() : DockingDlgInterface(IDD_DOCLIST) {}

	void init(HINSTANCE hInst, HWND hPere) override {
		DockingDlgInterface::init(hInst, hPere);
		setImageList();
	}

	void display(bool toShow = true) const override;

	void setParent(HWND parent2set){
		_hParent = parent2set;
	}

	//Activate document in scintilla by using the internal index
	void activateDoc(OpenedDocInfo *odi) const;

	void closeDoc(OpenedDocInfo *odi) const;

	int newItem(BufferID bufferID, int iView) {
		return _fileListView.newItem(bufferID, iView);
	}

	int closeItem(BufferID bufferID, int iView) {
		return _fileListView.closeItem(bufferID, iView);
	}

	void activateItem(BufferID bufferID, int iView) {
		_fileListView.activateItem(bufferID, iView);
	}

	void setItemIconStatus(BufferID bufferID) {
		_fileListView.setItemIconStatus(bufferID) ;
	}

	void setItemColor(BufferID bufferID) {
		_fileListView.setItemColor(bufferID);
	}

	std::wstring getFullFilePath(size_t i) const {
		return _fileListView.getFullFilePath(i);
	}

	SortDirection setHeaderOrder(int columnIndex);
	void updateHeaderArrow();

	int nbSelectedFiles() const {
		return _fileListView.nbSelectedFiles();
	}

	std::vector<BufferViewInfo> getSelectedFiles(bool reverse = false) const {
		return _fileListView.getSelectedFiles(reverse);
	}

	void startColumnSort();

	void reload(){
		_fileListView.reload();
		startColumnSort();
	}

	void updateTabOrder(){
		if (_lastSortingDirection == SortDirection::NONE) {
			_fileListView.reload();
		}
	}

	void setBackgroundColor(COLORREF bgColour) override;

	void setForegroundColor(COLORREF fgColour) override {
		_fileListView.setForegroundColor(fgColour);
	}

	bool setImageList(bool changeIconSet = true);

protected:
	HMENU _hGlobalMenu = nullptr;
	intptr_t CALLBACK run_dlgProc(UINT message, WPARAM wParam, LPARAM lParam) override;
	void initPopupMenus();
	void popupMenuCmd(int cmdID);

private:
	bool colHeaderRClick = false;
	int _lastSortingColumn = -1;
	SortDirection _lastSortingDirection = SortDirection::NONE;
	VerticalFileSwitcherListView _fileListView;
	HIMAGELIST _hImaLst = nullptr;
	bool _isDragging = false;
	BufferID _dragAnchorBufID = nullptr;
	int _dragAnchorView = -1;

	void performDocDrop(int targetItem);

	static COLORREF _bgColor;
	static LRESULT listViewNotifyCustomDraw(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, const VerticalFileSwitcherListView& flv);
	static LRESULT CALLBACK FileSwitcherNotifySubclass(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData);
	static LRESULT CALLBACK ListViewParentNotifyProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData);

	void onDpiChanged([[maybe_unused]] UINT prevDpi) override {
		setFontForChild(_fileListView.getHSelf());
		setImageList(false);
	}
};
