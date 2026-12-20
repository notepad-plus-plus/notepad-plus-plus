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


#include "VerticalFileSwitcherListView.h"

#include <windows.h>

#include <commctrl.h>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Buffer.h"
#include "Notepad_plus_msgs.h"
#include "NppConstants.h"
#include "NppDarkMode.h"
#include "Parameters.h"
#include "TaskListDlg.h"
#include "Window.h"
#include "dpiManagerV2.h"
#include "localization.h"

static constexpr int kViewsLimit = 2; // only 2 views max can have same buffer
static constexpr int kPinImgPadding = 5;

std::vector<VerticalFileSwitcherListView::VFSItem> VerticalFileSwitcherListView::_items;

void VerticalFileSwitcherListView::init(HINSTANCE hInst, HWND hParent, UINT_PTR listViewID, HIMAGELIST hImaLst)
{
	Window::init(hInst, hParent);
	INITCOMMONCONTROLSEX icex{};

	// Ensure that the common control DLL is loaded. 
	icex.dwSize = sizeof(INITCOMMONCONTROLSEX);
	icex.dwICC  = ICC_LISTVIEW_CLASSES;
	InitCommonControlsEx(&icex);

	// Create the list-view window in report view with label editing enabled.
	static constexpr DWORD listViewStyles = LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS;

	_hSelf = ::CreateWindowExW(0, WC_LISTVIEW,
                                L"",
                                WS_CHILD | WS_BORDER | listViewStyles,
                                0,
                                0,
                                0,
                                0,
                                _hParent,
                                listViewID == 0 ? nullptr : reinterpret_cast<HMENU>(listViewID),
                                hInst,
                                nullptr);
	if (!_hSelf)
	{
		throw std::runtime_error("VerticalFileSwitcherListView::init : CreateWindowEx() function return null");
	}

	NppDarkMode::subclassListViewControl(_hSelf);

	ListView_SetExtendedListViewStyle(_hSelf, LVS_EX_SUBITEMIMAGES | LVS_EX_FULLROWSELECT | LVS_EX_BORDERSELECT | LVS_EX_INFOTIP | LVS_EX_DOUBLEBUFFER);
	setImageList(hImaLst);

	LVGROUP group{};
	constexpr size_t headerLen = 1;
	wchar_t header[headerLen] = L"";
	group.cbSize = sizeof(LVGROUP);
	group.mask = LVGF_HEADER | LVGF_GROUPID | LVGF_STATE;
	group.pszHeader = header;
	group.cchHeader = headerLen;
	group.iGroupId = MAIN_VIEW;
	group.state = LVGS_COLLAPSIBLE;
	ListView_InsertGroup(_hSelf, -1, &group);

	group.iGroupId = SUB_VIEW;
	ListView_InsertGroup(_hSelf, -1, &group);

	setDarkTheme();
}

void VerticalFileSwitcherListView::destroy()
{
	::DestroyWindow(_hSelf);
	_hSelf = nullptr;
	_items.clear();
} 

void VerticalFileSwitcherListView::reSizeToWH(int width, int height)
{
	::SetWindowPos(_hSelf, nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE); // SWP_NOMOVE must not be used due to RTL
	resizeColumns(width);
}

bool VerticalFileSwitcherListView::setPinColImg(size_t index, int iCol) const
{
	if ((NppParameters::getInstance().getNppGUI()._tabStatus & TAB_PINBUTTON) != TAB_PINBUTTON)
		return false;

	static constexpr int idxPinImg = 5;

	LVITEM item{};
	item.mask = LVIF_IMAGE;
	item.iItem = static_cast<int>(index);
	item.iSubItem = iCol;
	item.iImage = static_cast<Buffer*>(getOpenedDocInfo(index)->_bufID)->isPinned() ? idxPinImg : I_IMAGENONE;
	ListView_SetItem(_hSelf, &item);

	return true;
}

void VerticalFileSwitcherListView::initList()
{
	NppParameters& nppParams = NppParameters::getInstance();
	const NativeLangSpeaker *pNativeSpeaker = nppParams.getNativeLangSpeaker();
	const auto& nppGUI = nppParams.getNppGUI();

	const bool isListViewGroups = !nppGUI._fileSwitcherDisableListViewGroups;
	ListView_EnableGroupView(_hSelf, isListViewGroups ? TRUE : FALSE);

	const bool isPinColumn = (nppGUI._tabStatus & TAB_PINBUTTON) == TAB_PINBUTTON;
	const bool isExtColumn = !nppGUI._fileSwitcherWithoutExtColumn;
	const bool isPathColumn = !nppGUI._fileSwitcherWithoutPathColumn;

	const UINT dpi = DPIManagerV2::getDpiForWindow(_hParent);
	const int pinColWidth = DPIManagerV2::scale(g_TabPinBtnSize_DM + kPinImgPadding, dpi);
	const int extWidthDyn = DPIManagerV2::scale(nppGUI._fileSwitcherExtWidth, dpi);
	const int pathWidthDyn = DPIManagerV2::scale(nppGUI._fileSwitcherPathWidth, dpi);

	RECT rc{};
	::GetClientRect(_hParent, &rc);
	int nameWidth = rc.right - rc.left;
	int colIndex = 0;

	if (isExtColumn)
		nameWidth -= extWidthDyn;
	if (isPathColumn)
		nameWidth -= pathWidthDyn;
	if (isPinColumn)
		nameWidth -= pinColWidth;

	//add columns
	std::wstring nameStr = pNativeSpeaker->getAttrNameStr(L"Name", FS_ROOTNODE, FS_CLMNNAME);
	insertColumn(nameStr.c_str(), nameWidth, colIndex);

	if (isExtColumn)
	{
		std::wstring extStr = pNativeSpeaker->getAttrNameStr(L"Ext.", FS_ROOTNODE, FS_CLMNEXT);
		insertColumn(extStr.c_str(), extWidthDyn, ++colIndex); //2nd column
	}
	if (isPathColumn)
	{
		std::wstring pathStr = pNativeSpeaker->getAttrNameStr(L"Path", FS_ROOTNODE, FS_CLMNPATH);
		insertColumn(pathStr.c_str(), pathWidthDyn, ++colIndex); //2nd column if .ext is off
	}
	if (isPinColumn)
	{
		insertColumn(L"", pinColWidth, ++colIndex, true);
	}

	TaskListInfo taskListInfo;
	static HWND nppHwnd = ::GetParent(_hParent);
	::SendMessage(nppHwnd, WM_GETTASKLISTINFO, reinterpret_cast<WPARAM>(&taskListInfo), TRUE);

	auto& odiList = taskListInfo._openedDocInfoList;

	if (odiList.front()._iView != MAIN_VIEW) // main view items should always be first
	{
		const auto boundary = std::find_if(odiList.begin(), odiList.end(),
			[](const OpenedDocInfo& odi) { return odi._iView == MAIN_VIEW; });

		std::rotate(odiList.begin(), boundary, odiList.end());
	}

	// pinned items should be first
	std::ranges::stable_partition(
		odiList,
		[](void* bufID) { return static_cast<Buffer*>(bufID)->isPinned(); },
		&OpenedDocInfo::_bufID
	);

	const size_t len = odiList.size();
	_items.reserve(len);
	ListView_SetItemCount(_hSelf, len);

	for (size_t i = 0; i < len; ++i)
	{
		_items.emplace_back(odiList[i]);
		const auto& vfsItem = _items.back();

		std::wstring fn = vfsItem.getFn(!isExtColumn);
		std::wstring ext = vfsItem.getExt();
		std::wstring dir = vfsItem.getDir();

		LVITEM item{};
		item.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM | LVIF_GROUPID;

		item.pszText = fn.data();
		item.iItem = static_cast<int>(i);
		item.iSubItem = 0;
		item.iImage = vfsItem._odi->_status;
		item.iGroupId = vfsItem._odi->_iView;
		item.lParam = static_cast<LPARAM>(i);

		ListView_InsertItem(_hSelf, &item);

		int colIndex2 = 0;

		if (isExtColumn)
		{
			ListView_SetItemText(_hSelf, i, ++colIndex2, ext.data());
		}
		if (isPathColumn)
		{
			ListView_SetItemText(_hSelf, i, ++colIndex2, dir.data());
		}
		setPinColImg(i, ++colIndex2);
	}
	_currentIndex = taskListInfo._currentIndex;
	selectCurrentItem();
	ensureVisibleCurrentItem();	// without this call the current item may become invisible after adding/removing columns
}

void VerticalFileSwitcherListView::reload()
{
	// Suppress redraws for performance. We target _hParent to prevent scroll bar flickering.
	::SendMessage(_hSelf, WM_SETREDRAW, false, 0);
	::SendMessage(_hParent, WM_SETREDRAW, false, 0);
	removeAll();
	initList();

	RECT rc{};
	::GetClientRect(_hParent, &rc);
	resizeColumns(rc.right - rc.left);
	::SendMessage(_hParent, WM_SETREDRAW, true, 0);
	::SendMessage(_hSelf, WM_SETREDRAW, true, 0);

	redrawItems();
	ensureVisibleCurrentItem();
}

void VerticalFileSwitcherListView::redrawItems()
{
	int nbItem = ListView_GetItemCount(_hSelf);
	ListView_RedrawItems(_hSelf, 0, nbItem - 1);
}

int VerticalFileSwitcherListView::newItem(BufferID bufferID, int iView)
{
	int i = find(bufferID, iView);
	if (i == -1)
	{
		i = add(bufferID, iView);
	}
	return i;
}

void VerticalFileSwitcherListView::setItemIconStatus(BufferID bufferID)
{
	const Buffer* buf = bufferID;

	const std::wstring fullPath = buf->getFullPathName();

	const bool isExtColumn = !NppParameters::getInstance().getNppGUI()._fileSwitcherWithoutExtColumn;
	const bool isPathColumn = !NppParameters::getInstance().getNppGUI()._fileSwitcherWithoutPathColumn;

	std::wstring fn;
	std::wstring ext;
	std::wstring dir;

	int limit = kViewsLimit;

	LVITEM item{};
	const int nbItem = ListView_GetItemCount(_hSelf);
	for (int i = 0; i < nbItem; ++i)
	{
		item.mask = LVIF_PARAM;
		item.iItem = i;
		ListView_GetItem(_hSelf, &item);

		auto& vfsItem = _items.at(static_cast<size_t>(item.lParam));
		if (vfsItem._odi->_bufID != bufferID)
		{
			continue;
		}

		item.mask = LVIF_IMAGE;
		item.iSubItem = 0;
		item.iImage = buf->getIconStatusIdx();

		int colIndex = 0;
		if (vfsItem._odi->_fullPathName != fullPath)
		{
			vfsItem._odi->_fullPathName = fullPath;
			vfsItem._path = fullPath;

			fn = vfsItem.getFn(!isExtColumn);
			item.mask |= LVIF_TEXT;
			item.pszText = fn.data();

			if (isExtColumn)
			{
				ext = vfsItem.getExt();
				ListView_SetItemText(_hSelf, i, ++colIndex, ext.data());
			}

			if (isPathColumn)
			{
				dir = vfsItem.getDir();
				ListView_SetItemText(_hSelf, i, ++colIndex, dir.data());
			}
		}
		else
		{
			if (isExtColumn)
			{
				++colIndex;
			}

			if (isPathColumn)
			{
				++colIndex;
			}
		}

		setPinColImg(i, ++colIndex);

		ListView_SetItem(_hSelf, &item);

		if (--limit <= 0)
		{
			break;
		}
	}
}

void VerticalFileSwitcherListView::setItemColor(BufferID bufferID)
{
	const Buffer* buf = bufferID;

	int limit = kViewsLimit;

	LVITEM item{};
	const int nbItem = ListView_GetItemCount(_hSelf);
	for (int i = 0; i < nbItem; ++i)
	{
		item.mask = LVIF_PARAM;
		item.iItem = i;
		ListView_GetItem(_hSelf, &item);
		const auto& odi = _items.at(static_cast<size_t>(item.lParam))._odi;
		if (odi->_bufID != bufferID)
		{
			continue;
		}

		odi->_docColor = buf->getDocColorId();
		ListView_RedrawItems(_hSelf, i, i);

		if (--limit <= 0)
		{
			break;
		}
	}
}

std::wstring VerticalFileSwitcherListView::getFullFilePath(size_t i) const
{
	const size_t nbItem = _items.size();
	if (i >= nbItem)
		return L"";

	return getOpenedDocInfo(i)->_fullPathName;
}

int VerticalFileSwitcherListView::closeItem(BufferID bufferID, int iView)
{
	int i = find(bufferID, iView);
	if (i != -1)
		remove(i);
	return i;
}

void VerticalFileSwitcherListView::activateItem(BufferID bufferID, int iView)
{
	// Suppress redraws while we're resetting states
	::SendMessage(_hSelf, WM_SETREDRAW, false, 0);

	// Clean all selection
	int nbItem = ListView_GetItemCount(_hSelf);
	for (int i = 0; i < nbItem; ++i)
		ListView_SetItemState(_hSelf, i, 0, LVIS_FOCUSED|LVIS_SELECTED);

	_currentIndex = newItem(bufferID, iView);
	selectCurrentItem();
	// Have to enable redraw to be able to move selection to the current item
	::SendMessage(_hSelf, WM_SETREDRAW, true, 0);

	redrawItems();
	ensureVisibleCurrentItem();
}

int VerticalFileSwitcherListView::add(BufferID bufferID, int iView)
{
	_currentIndex = ListView_GetItemCount(_hSelf);
	Buffer *buf = bufferID;
	const NppGUI& nppGUI = NppParameters::getInstance().getNppGUI();

	_items.emplace_back(iView, 0, buf->getFullPathName(), 0, bufferID, -1);
	const auto& vfsItem = _items.back();

	ListView_SetItemCount(_hSelf, _items.size());

	const bool isExtColumn = !nppGUI._fileSwitcherWithoutExtColumn;
	const bool isPathColumn = !nppGUI._fileSwitcherWithoutPathColumn;

	std::wstring fn = vfsItem.getFn(!isExtColumn);
	std::wstring ext = vfsItem.getExt();
	std::wstring dir = vfsItem.getDir();

	LVITEM item{};
	item.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM | LVIF_GROUPID;

	item.pszText = fn.data();
	item.iItem = _currentIndex;
	item.iSubItem = 0;
	item.iImage = buf->getIconStatusIdx();
	item.iGroupId = iView;
	item.lParam = static_cast<LPARAM>(_currentIndex);

	ListView_InsertItem(_hSelf, &item);

	int colIndex = 0;
	if (isExtColumn)
	{
		ListView_SetItemText(_hSelf, _currentIndex, ++colIndex, ext.data());
	}
	if (isPathColumn)
	{
		ListView_SetItemText(_hSelf, _currentIndex, ++colIndex, dir.data());
	}

	setPinColImg(_currentIndex, ++colIndex);

	selectCurrentItem();

	return _currentIndex;
}

void VerticalFileSwitcherListView::remove(int index)
{
	LVITEM item{};
	item.mask = LVIF_PARAM;
	item.iItem = index;
	ListView_GetItem(_hSelf, &item);

	const size_t vfsItemIdx = static_cast<size_t>(item.lParam);

	ListView_DeleteItem(_hSelf, index);
	_items.erase(_items.begin() + vfsItemIdx);
	ListView_SetItemCount(_hSelf, _items.size());

	const int nbItem = ListView_GetItemCount(_hSelf);

	for (int i = 0; i < nbItem; ++i)
	{
		item.iItem = i;
		ListView_GetItem(_hSelf, &item);

		if (item.lParam > static_cast<LPARAM>(vfsItemIdx))
		{
			--item.lParam;
			ListView_SetItem(_hSelf, &item);
		}
	}
}

void VerticalFileSwitcherListView::removeAll()
{
	ListView_DeleteAllItems(_hSelf);
	_items.clear();

	const int columnCount = geColCount();
	for (int i = 0; i < columnCount; ++i)
	{
		ListView_DeleteColumn(_hSelf, 0);
	}
}

int VerticalFileSwitcherListView::find(BufferID bufferID, int iView) const
{
	const Buffer* buf = bufferID;

	LVITEM item{};
	const int nbItem = ListView_GetItemCount(_hSelf);
	for (int i = 0; i < nbItem; ++i)
	{
		item.mask = LVIF_PARAM;
		item.iItem = i;
		ListView_GetItem(_hSelf, &item);
		if (const auto& odi = _items.at(static_cast<size_t>(item.lParam))._odi;
			odi->_bufID == buf && odi->_iView == iView)
		{
			return i;
		}
	}
	return -1;
}

void VerticalFileSwitcherListView::insertColumn(const wchar_t* name, int width, int index, bool fixedWidth)
{
	LVCOLUMN lvColumn{};
 
	lvColumn.mask = LVCF_TEXT | LVCF_WIDTH;
	lvColumn.cx = width;
	lvColumn.pszText = const_cast<wchar_t*>(name);

	if (fixedWidth)
	{
		lvColumn.mask |= LVCF_FMT;
		lvColumn.fmt = LVCFMT_FIXED_WIDTH;
	}

	ListView_InsertColumn(_hSelf, index, &lvColumn);
}

void VerticalFileSwitcherListView::resizeColumns(int totalWidth)
{
	const auto& nppGUI = NppParameters::getInstance().getNppGUI();

	const bool isPinColumn = (nppGUI._tabStatus & TAB_PINBUTTON) == TAB_PINBUTTON;
	const bool isExtColumn = !nppGUI._fileSwitcherWithoutExtColumn;
	const bool isPathColumn = !nppGUI._fileSwitcherWithoutPathColumn;

	const UINT dpi = DPIManagerV2::getDpiForWindow(_hParent);

	int totalColWidthDynExceptName = 0;
	int colIndex = 0;

	if (isExtColumn)
	{
		const int extWidthDyn = DPIManagerV2::scale(nppGUI._fileSwitcherExtWidth, dpi);
		totalColWidthDynExceptName += extWidthDyn;
		ListView_SetColumnWidth(_hSelf, ++colIndex, extWidthDyn);
	}

	if (isPathColumn)
	{
		const int pathWidthDyn = DPIManagerV2::scale(nppGUI._fileSwitcherPathWidth, dpi);
		totalColWidthDynExceptName += pathWidthDyn;
		ListView_SetColumnWidth(_hSelf, ++colIndex, pathWidthDyn);
	}

	if (isPinColumn)
	{
		const int pinColWidth = DPIManagerV2::scale(g_TabPinBtnSize_DM + kPinImgPadding, dpi);
		totalColWidthDynExceptName += pinColWidth;
		ListView_SetColumnWidth(_hSelf, ++colIndex, pinColWidth);
	}

	const auto style = ::GetWindowLongPtr(_hSelf, GWL_STYLE);
	if ((style & WS_VSCROLL) == WS_VSCROLL)
	{
		totalColWidthDynExceptName += DPIManagerV2::getSystemMetricsForDpi(SM_CXVSCROLL, dpi);
	}

	ListView_SetColumnWidth(_hSelf, 0, totalWidth - totalColWidthDynExceptName);
}

std::vector<BufferViewInfo> VerticalFileSwitcherListView::getSelectedFiles(bool reverse) const
{
	std::vector<BufferViewInfo> files;
	const int nbItem = ListView_GetItemCount(_hSelf);
	for (int i = 0; i < nbItem; ++i)
	{
		int isSelected = ListView_GetItemState(_hSelf, i, LVIS_SELECTED);
		bool isChosen = reverse?isSelected != LVIS_SELECTED:isSelected == LVIS_SELECTED;
		if (isChosen)
		{
			const auto& odi = getOpenedDocInfo(static_cast<size_t>(i));
			files.emplace_back(static_cast<BufferID>(odi->_bufID), odi->_iView);
		}
	}

	return files;
}
