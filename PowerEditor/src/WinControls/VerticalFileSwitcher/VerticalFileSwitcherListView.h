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

#include <commctrl.h>

#include <concepts>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Buffer.h"
#include "NppDarkMode.h"
#include "TaskListDlg.h"
#include "Window.h"

#define FS_ROOTNODE					"DocList"
#define FS_CLMNNAME					"ColumnName"
#define FS_CLMNEXT					"ColumnExt"
#define FS_CLMNPATH					"ColumnPath"
#define FS_LVGROUPS					"ListGroups"


class VerticalFileSwitcherListView : public Window
{
public:
	VerticalFileSwitcherListView() = default;
	~VerticalFileSwitcherListView() override = default;

	virtual void init(HINSTANCE hInst, HWND hParent, UINT_PTR listViewID, HIMAGELIST hImaLst);
	void destroy() override;
	void initList();
	int newItem(BufferID bufferID, int iView);
	int closeItem(BufferID bufferID, int iView);
	void activateItem(BufferID bufferID, int iView);
	void setItemIconStatus(BufferID bufferID);
	std::wstring getFullFilePath(size_t i) const;
	void setItemColor(BufferID bufferID);
	
	void insertColumn(const wchar_t* name, int width, int index, bool fixedWidth = false);
	void resizeColumns(int totalWidth);
	void deleteColumn(size_t i) {
		ListView_DeleteColumn(_hSelf, i);
	}
	int nbSelectedFiles() const {
		return static_cast<int>(::SendMessage(_hSelf, LVM_GETSELECTEDCOUNT, 0, 0));
	}

	std::vector<BufferViewInfo> getSelectedFiles(bool reverse = false) const;
	void reload();
	void redrawItems();
	void ensureVisibleCurrentItem() const {
		ListView_EnsureVisible(_hSelf, _currentIndex, false);
	}

	void setBackgroundColor(COLORREF bgColour) {
		ListView_SetBkColor(_hSelf, bgColour);
		ListView_SetTextBkColor(_hSelf, bgColour);
		redraw(true);
	}

	void setForegroundColor(COLORREF fgColour) {
		ListView_SetTextColor(_hSelf, fgColour);
		redraw(true);
	}

	void reSizeToWH(int width, int height);

	void setDarkTheme() {
		NppDarkMode::setDarkListView(_hSelf);
		NppDarkMode::setDarkTooltips(_hSelf, NppDarkMode::ToolTipsType::listview);
	}

	HIMAGELIST setImageList(HIMAGELIST hImgLst) {
		return ListView_SetImageList(_hSelf, hImgLst, LVSIL_SMALL);
	}

	[[nodiscard]] OpenedDocInfo* getOpenedDocInfo(size_t index) const {
		LVITEM item{};
		item.mask = LVIF_PARAM;
		item.iItem = static_cast<int>(index);
		ListView_GetItem(_hSelf, &item);
		return _items.at(static_cast<size_t>(item.lParam))._odi.get();
	}

	[[nodiscard]] int getDocColor(size_t index) const {
		return getOpenedDocInfo(index)->_docColor;
	}

	[[nodiscard]] int isPinned(size_t index) const {
		return static_cast<Buffer*>(getOpenedDocInfo(index)->_bufID)->isPinned();
	}

	bool setPinColImg(size_t index, int iCol) const;

	[[nodiscard]] int geColCount() const noexcept {
		HWND hHeader = ListView_GetHeader(_hSelf);
		return (hHeader != nullptr) ? Header_GetItemCount(hHeader) : 0;
	}

protected:
	struct VFSItem
	{
		VFSItem() = delete;
		template<class... Args>
			requires std::constructible_from<OpenedDocInfo, Args&&...>
		explicit VFSItem(Args&&... args)
			: _odi(std::make_unique<OpenedDocInfo>(std::forward<Args>(args)...))
			, _path(std::filesystem::path(_odi->_fullPathName))
		{}

		~VFSItem() = default;

		VFSItem(const VFSItem&) = delete;
		VFSItem& operator=(const VFSItem&) = delete;

		VFSItem(VFSItem&&) noexcept = default;
		VFSItem& operator=(VFSItem&&) noexcept = default;

		std::unique_ptr<OpenedDocInfo> _odi;
		std::filesystem::path _path;

		std::wstring getFn(bool includeExt = false) const {
			return includeExt ? _path.filename().wstring() : _path.stem().wstring();
		}

		std::wstring getExt() const {
			return _path.has_extension() ? _path.extension().wstring() : L"";
		}

		std::wstring getDir() const {
			if (!_path.has_parent_path())
			{
				return L"";
			}

			std::wstring dir = _path.parent_path().wstring();
			if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/')
			{
				dir += L'\\';
			}

			return dir;
		}
	};

	static std::vector<VFSItem> _items;

	int _currentIndex = 0;

	using Window::init;
	using Window::reSizeToWH;

	int find(BufferID bufferID, int iView) const;
	int add(BufferID bufferID, int iView);
	void remove(int index);
	void removeAll();
	void selectCurrentItem() const {
		ListView_SetItemState(_hSelf, _currentIndex, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
	}
};
