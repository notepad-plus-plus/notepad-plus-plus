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


#include "VerticalFileSwitcher.h"

#include <windows.h>

#include <commctrl.h>
#include <shlwapi.h>
#include <windowsx.h>

#include <algorithm>
#include <string>

#include "Buffer.h"
#include "DockingDlgInterface.h"
#include "Notepad_plus_msgs.h"
#include "NppConstants.h"
#include "NppDarkMode.h"
#include "Parameters.h"
#include "TaskListDlg.h"
#include "VerticalFileSwitcherListView.h"
#include "VerticalFileSwitcher_rc.h"
#include "dockingResource.h"
#include "dpiManagerV2.h"
#include "localization.h"
#include "menuCmdID.h"
#include "resource.h"

enum VFSLstMenuItemId
{
	CLMNEXT_ID = 1,
	CLMNPATH_ID,
	SEP_POS,
	LVGROUPS_ID
};

COLORREF VerticalFileSwitcher::_bgColor = 0xFFFFFF;

static int CALLBACK ListViewCompareProc(LPARAM lParam1, LPARAM lParam2, LPARAM lParamSort)
{
	const sortCompareData* sortData = reinterpret_cast<sortCompareData*>(lParamSort);
	wchar_t str1[MAX_PATH] = { '\0' };
	wchar_t str2[MAX_PATH] = { '\0' };

	ListView_GetItemText(sortData->hListView, lParam1, sortData->columnIndex, str1, sizeof(str1));
	ListView_GetItemText(sortData->hListView, lParam2, sortData->columnIndex, str2, sizeof(str2));

	int result = lstrcmp(str1, str2);

	if (sortData->sortDirection == SortDirection::UP)
		return result;

	return (0 - result);
}

LRESULT CALLBACK VerticalFileSwitcher::ListViewParentNotifyProc(
	HWND hWnd,
	UINT uMsg,
	WPARAM wParam,
	LPARAM lParam,
	UINT_PTR uIdSubclass,
	[[maybe_unused]] DWORD_PTR dwRefData
)
{
	switch (uMsg)
	{
		case WM_NCDESTROY:
		{
			::RemoveWindowSubclass(hWnd, VerticalFileSwitcher::ListViewParentNotifyProc, uIdSubclass);
			break;
		}

		case WM_MBUTTONUP:
		{
			// Redirect the message to parent
			::SendMessage(::GetParent(hWnd), WM_PARENTNOTIFY, WM_MBUTTONUP, lParam);
			return 0;
		}

		default:
			break;
	}
	return ::DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

void VerticalFileSwitcher::startColumnSort()
{
	// reset sorting if exts column was just disabled
	HWND colHeader = reinterpret_cast<HWND>(SendMessage(_fileListView.getHSelf(), LVM_GETHEADER, 0, 0));
	const auto columnCount = static_cast<int>(SendMessage(colHeader, HDM_GETITEMCOUNT, 0, 0));
	if (_lastSortingColumn >= columnCount)
	{
		_lastSortingColumn = 0;
		_lastSortingDirection = SortDirection::NONE;
	}

	if (_lastSortingDirection != SortDirection::NONE)
	{
		sortCompareData sortData = {_fileListView.getHSelf(), _lastSortingColumn, _lastSortingDirection};
		ListView_SortItemsEx(_fileListView.getHSelf(), ListViewCompareProc, reinterpret_cast<LPARAM>(&sortData));
	}
	
	updateHeaderArrow();
}

LRESULT VerticalFileSwitcher::listViewNotifyCustomDraw(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, const VerticalFileSwitcherListView& flv)
{
	auto lplvcd = reinterpret_cast<LPNMLVCUSTOMDRAW>(lParam);

	switch (lplvcd->nmcd.dwDrawStage)
	{
		case CDDS_PREPAINT:
		{
			if ((lplvcd->dwItemType == LVCDI_GROUP) && NppDarkMode::isThemeDark())
			{
				RECT rcHeader{};
				ListView_GetGroupRect(lplvcd->nmcd.hdr.hwndFrom, lplvcd->nmcd.dwItemSpec, LVGGR_HEADER, &rcHeader);

				const auto oldClr = ::SetDCBrushColor(lplvcd->nmcd.hdc, VerticalFileSwitcher::_bgColor);
				::FillRect(lplvcd->nmcd.hdc, &rcHeader, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
				::SetDCBrushColor(lplvcd->nmcd.hdc, oldClr);
			}
			return CDRF_NOTIFYITEMDRAW;
		}

		case CDDS_ITEMPREPAINT:
		{
			const HWND hList = lplvcd->nmcd.hdr.hwndFrom;
			const RECT& rcRow = lplvcd->nmcd.rc;

			const bool isThemeDark = NppDarkMode::isThemeDark();
			const bool isSelected = ListView_GetItemState(hList, lplvcd->nmcd.dwItemSpec, LVIS_SELECTED) == LVIS_SELECTED;
			const bool isHot = (lplvcd->nmcd.uItemState & CDIS_HOT) == CDIS_HOT;

			const int colorID = flv.getDocColor(lplvcd->nmcd.dwItemSpec);

			COLORREF bgColor = 0xFFFFFF;
			bool applyColor = false;

			if (colorID != -1)
			{
				bgColor = NppParameters::getInstance().getIndividualTabColor(colorID, isThemeDark, false);
				applyColor = true;
			}
			else if (isThemeDark && (isSelected || isHot))
			{
				bgColor = isSelected ? NppDarkMode::getCtrlBackgroundColor() : NppDarkMode::getHotBackgroundColor();
				applyColor = true;
			}

			if (applyColor)
			{
				if (isThemeDark)
				{
					lplvcd->clrText = NppDarkMode::getTextColor();
				}

				lplvcd->clrTextBk = bgColor;

				const auto oldClr = ::SetDCBrushColor(lplvcd->nmcd.hdc, bgColor);
				const auto hBrush = static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));

				const HWND hHeader = ListView_GetHeader(hList);
				const int nCol = Header_GetItemCount(hHeader);

				const LONG paddingLeft = isThemeDark ? 1 : 0;
				const LONG paddingRight = isThemeDark ? 2 : 1;

				RECT rcSubitem{
					rcRow.left
					, rcRow.top
					, rcRow.left + ListView_GetColumnWidth(hList, 0) - paddingRight
					, rcRow.bottom
				};
				::FillRect(lplvcd->nmcd.hdc, &rcSubitem, hBrush);

				for (int i = 1; i < nCol; ++i)
				{
					if (Header_GetItemRect(hHeader, i, &rcSubitem) == FALSE)
					{
						continue;
					}

					::MapWindowPoints(hHeader, hList, reinterpret_cast<POINT*>(&rcSubitem), 2);
					rcSubitem.top = rcRow.top;
					rcSubitem.bottom = rcRow.bottom;

					rcSubitem.left -= paddingLeft;
					rcSubitem.right -= paddingRight;
					::FillRect(lplvcd->nmcd.hdc, &rcSubitem, hBrush);
				}

				::SetDCBrushColor(lplvcd->nmcd.hdc, oldClr);
			}

			if (isSelected)
			{
				::DrawFocusRect(lplvcd->nmcd.hdc, &rcRow);
			}
			else if (isHot)
			{
				::FrameRect(lplvcd->nmcd.hdc, &rcRow, isThemeDark ? NppDarkMode::getHotEdgeBrush() : ::GetSysColorBrush(COLOR_WINDOWTEXT));
			}

			return CDRF_DODEFAULT;
		}

		default:
			break;
	}
	return ::DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

LRESULT CALLBACK VerticalFileSwitcher::FileSwitcherNotifySubclass(
	HWND hWnd,
	UINT uMsg,
	WPARAM wParam,
	LPARAM lParam,
	UINT_PTR uIdSubclass,
	DWORD_PTR dwRefData
)
{
	const VerticalFileSwitcher* vfs = reinterpret_cast<VerticalFileSwitcher*>(dwRefData);

	switch (uMsg)
	{
		case WM_NCDESTROY:
		{
			::RemoveWindowSubclass(hWnd, VerticalFileSwitcher::FileSwitcherNotifySubclass, uIdSubclass);
			break;
		}

		case WM_NOTIFY:
		{
			auto nmhdr = reinterpret_cast<LPNMHDR>(lParam);
			switch (nmhdr->code)
			{
				case NM_CUSTOMDRAW:
				{
					if (nmhdr->idFrom == IDC_LIST_DOCLIST)
					{
						return VerticalFileSwitcher::listViewNotifyCustomDraw(hWnd, uMsg, wParam, lParam, vfs->_fileListView);
					}
					break;
				}
			}
			break;
		}
	}
	return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

void VerticalFileSwitcher::setBackgroundColor(COLORREF bgColour)
{
	_fileListView.setBackgroundColor(bgColour);

	auto r = GetRValue(bgColour);
	auto g = GetGValue(bgColour);
	auto b = GetBValue(bgColour);

	NppParameters& nppParam = NppParameters::getInstance();
	if ((nppParam.getNppGUI()._tabStatus & TAB_ALTICONS) == 0 && NppDarkMode::isEnabled())
	{
		static constexpr double lightnessThreshold = 50.0 - 3.0;
		setImageList((NppDarkMode::calculatePerceivedLightness(bgColour) < lightnessThreshold)
			!= (NppDarkMode::calculatePerceivedLightness(_bgColor) < lightnessThreshold));
	}

	static constexpr int luminenceIncrementBy = 333; // 33.3 %

	// main color is blue
	// but difference must be high
	// can have similar blue color as header
	static constexpr int difference = 12;
	const auto bAdjusted = static_cast<BYTE>(std::max<int>(0, static_cast<int>(b) - difference));
	if (bAdjusted > r && bAdjusted > g)
	{
		// using values from NppDarkMode.cpp
		// from double calculatePerceivedLighness(COLORREF c)
		// double luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b;
		// values multiplied by 1024 and then shift result by 10 - "fake" divide by 1024
		// for performance
		const auto grayscale = static_cast<BYTE>((r * 218 + g * 732 + b * 74) >> 10);
		_bgColor = ::ColorAdjustLuma(RGB(grayscale, grayscale, grayscale), luminenceIncrementBy, TRUE);
	}
	else
	{
		_bgColor = ::ColorAdjustLuma(bgColour, luminenceIncrementBy, TRUE);
	}
}

bool VerticalFileSwitcher::setImageList(bool changeIconSet)
{
	static constexpr std::array lightIcoIDs{ IDI_SAVED_ICON, IDI_UNSAVED_ICON, IDI_READONLY_ICON, IDI_READONLYSYS_ICON, IDI_MONITORING_ICON };
	static constexpr std::array darkIcoIDs{ IDI_SAVED_DM_ICON, IDI_UNSAVED_DM_ICON, IDI_READONLY_DM_ICON, IDI_READONLYSYS_DM_ICON, IDI_MONITORING_DM_ICON };
	static constexpr std::array altIcoIDs{ IDI_SAVED_ALT_ICON, IDI_UNSAVED_ALT_ICON, IDI_READONLY_ALT_ICON, IDI_READONLYSYS_ALT_ICON, IDI_MONITORING_ICON };

	auto getImageIds = [&]()
	{
		NppParameters& nppParam = NppParameters::getInstance();
		if ((nppParam.getNppGUI()._tabStatus & TAB_ALTICONS) != 0)
		{
			return &altIcoIDs;
		}

		if (NppDarkMode::isEnabled() && NppDarkMode::isThemeDark())
		{
			return &darkIcoIDs;
		}

		return &lightIcoIDs;
	};

	const int nbImage = static_cast<int>(lightIcoIDs.size());

	const int imgSize = g_TabIconSize;
	const int dpiImgSize = DPIManagerV2::scale(imgSize, _hSelf);

	if (_hImaLst != nullptr)
	{
		int prevImageSize = 0;
		::ImageList_GetIconSize(_hImaLst, &prevImageSize, nullptr);
		if (prevImageSize == dpiImgSize && !changeIconSet)
		{
			return false;
		}
	}

	HIMAGELIST hImgLstNew = ::ImageList_Create(dpiImgSize, dpiImgSize, ILC_COLOR32 | ILC_MASK, nbImage, 0);
	if (hImgLstNew == nullptr)
	{
		return false;
	}

	for (const int id : *getImageIds())
	{
		HICON hIcon = nullptr;
		DPIManagerV2::loadIcon(_hInst, MAKEINTRESOURCE(id), dpiImgSize, dpiImgSize, &hIcon, LR_LOADMAP3DCOLORS | LR_LOADTRANSPARENT);

		if (hIcon == nullptr)
		{
			::ImageList_Destroy(hImgLstNew);
			return false;
		}

		const int icoIdx = ::ImageList_AddIcon(hImgLstNew, hIcon);
		::DestroyIcon(hIcon);
		if (icoIdx == -1)
		{
			::ImageList_Destroy(hImgLstNew);
			return false;
		}
	}

	HIMAGELIST hImgLstOld = _fileListView.setImageList(hImgLstNew);
	_hImaLst = hImgLstNew;

	if (hImgLstOld != nullptr && hImgLstOld != hImgLstNew)
	{
		::ImageList_Destroy(hImgLstOld);
	}

	return true;
}

intptr_t CALLBACK VerticalFileSwitcher::run_dlgProc(UINT message, WPARAM wParam, LPARAM lParam)
{
	switch (message)
	{
		case WM_INITDIALOG:
		{
			VerticalFileSwitcher::initPopupMenus();

			_fileListView.init(_hInst, _hSelf, IDC_LIST_DOCLIST, _hImaLst);
			setFontForChild(_fileListView.getHSelf());
			_fileListView.initList();
			_fileListView.display();

			::SetWindowSubclass(_hSelf, VerticalFileSwitcher::FileSwitcherNotifySubclass, static_cast<UINT_PTR>(SubclassID::first), reinterpret_cast<DWORD_PTR>(this));
			::SetWindowSubclass(_fileListView.getHSelf(), VerticalFileSwitcher::ListViewParentNotifyProc, static_cast<UINT_PTR>(SubclassID::first), 0);

			return TRUE;
		}

		case NPPM_INTERNAL_REFRESHDARKMODE:
		{
			_fileListView.setDarkTheme();
			return TRUE;
		}

		// Different from WM_MBUTTONDOWN, WM_MBUTTONUP message is not sent to parent hwnd by WIN32 API
		// So we subclass listview to redirect WM_MBUTTONUP via WM_PARENTNOTIFY (as WM_MBUTTONDOWN)
		case WM_PARENTNOTIFY:
		{
			switch (wParam)
			{
				case WM_LBUTTONDOWN:
				{
					// A drop suppresses the click that ends the drag; clear that guard at the
					// start of every new gesture so it can never swallow a real click.
					_ignoreNextClick = false;
					break;
				}

				case WM_MBUTTONUP:
				{
					// Get item ID under cursor
					LVHITTESTINFO hitInfo{};
					hitInfo.pt.x = GET_X_LPARAM(lParam);
					hitInfo.pt.y = GET_Y_LPARAM(lParam);

					::ClientToScreen(getHSelf(), &hitInfo.pt);
					::ScreenToClient(_fileListView.getHSelf(), &hitInfo.pt);
					ListView_HitTest(_fileListView.getHSelf(), &hitInfo);
			
					if (hitInfo.iItem != -1)
					{
						// Get the actual item info from the ID
						auto odi = _fileListView.getOpenedDocInfo(static_cast<size_t>(hitInfo.iItem));

						// Close the document
						closeDoc(odi);

						return TRUE;
					}
				}
			}

			break;
		}


		case WM_MOUSEMOVE:
		{
			if (!_isDragging)
				break;

			const HWND hList = _fileListView.getHSelf();
			const POINT mousePoint{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			RECT clientRect{};
			::GetClientRect(getHSelf(), &clientRect);
			const bool isInsidePanel = ::PtInRect(&clientRect, mousePoint) != FALSE;

			LVHITTESTINFO hitInfo{};
			hitInfo.pt = mousePoint;
			::ClientToScreen(getHSelf(), &hitInfo.pt);
			::ScreenToClient(hList, &hitInfo.pt);
			ListView_HitTest(hList, &hitInfo);

			const bool isOnItem = hitInfo.iItem != -1
				&& (hitInfo.flags & (LVHT_ONITEMLABEL | LVHT_ONITEMICON | LVHT_ONITEMSTATEICON)) != 0;
			if (!isInsidePanel || !isOnItem)
			{
				::SetCursor(::LoadCursor(_hInst, MAKEINTRESOURCE(IDC_DRAG_INTERDIT_TAB)));
				ListView_SetItemState(hList, -1, 0, LVIS_DROPHILITED);
			}
			else
			{
				ListView_SetItemState(hList, -1, 0, LVIS_DROPHILITED);
				ListView_SetItemState(hList, hitInfo.iItem, LVIS_DROPHILITED, LVIS_DROPHILITED);
				::SetCursor(::LoadCursor(_hInst, MAKEINTRESOURCE(IDC_DRAG_TAB)));
			}
			return TRUE;
		}

		case WM_LBUTTONUP:
		{
			if (!_isDragging)
				break;

			_isDragging = false;
			::ReleaseCapture();
			::SetCursor(::LoadCursor(NULL, IDC_ARROW));

			const HWND hList = _fileListView.getHSelf();
			const int target = ListView_GetNextItem(hList, -1, LVIS_DROPHILITED);
			ListView_SetItemState(hList, -1, 0, LVIS_DROPHILITED);
			if (target != -1)
				performDocDrop(target);
			return TRUE;
		}

		case WM_CAPTURECHANGED:
		{
			if (!_isDragging)
				break;

			_isDragging = false;
			ListView_SetItemState(_fileListView.getHSelf(), -1, 0, LVIS_DROPHILITED);
			::SetCursor(::LoadCursor(NULL, IDC_ARROW));
			return TRUE;
		}

		case WM_NOTIFY:
		{
			switch (reinterpret_cast<LPNMHDR>(lParam)->code)
			{
				case DMN_CLOSE:
				{
					::SendMessage(_hParent, WM_COMMAND, IDM_VIEW_DOCLIST, 0);
					return TRUE;
				}

				case NM_DBLCLK:
				{
					const auto lpnmitem = reinterpret_cast<LPNMITEMACTIVATE>(lParam);
					int i = lpnmitem->iItem;
					if (i == -1)
					{
						::SendMessage(_hParent, WM_COMMAND, IDM_FILE_NEW, 0);
					}
					return TRUE;
				}

				case LVN_BEGINDRAG:
				{
					if (_lastSortingDirection != SortDirection::NONE || nbSelectedFiles() == 0)
						return TRUE;

					::SetCapture(getHSelf());
					_isDragging = true;
					::SetCursor(::LoadCursor(_hInst, MAKEINTRESOURCE(IDC_DRAG_TAB)));
					return TRUE;
				}

				case NM_CLICK:
				{
					if (_ignoreNextClick)
					{
						_ignoreNextClick = false;
						return TRUE;
					}

					if (::GetKeyState(VK_CONTROL) < 0 || ::GetKeyState(VK_SHIFT) < 0)
						return TRUE;

					const auto lpnmitem = reinterpret_cast<LPNMITEMACTIVATE>(lParam);
					int nbItem = ListView_GetItemCount(_fileListView.getHSelf());
					int i = lpnmitem->iItem;
					if (i == -1 || i >= nbItem)
						return TRUE;

					auto odi = _fileListView.getOpenedDocInfo(static_cast<size_t>(i));
					activateDoc(odi);
					return TRUE;
				}

				case NM_RCLICK :
				{
					// Switch to the right document
					const auto lpnmitem = reinterpret_cast<LPNMITEMACTIVATE>(lParam);

					if (lpnmitem->hdr.hwndFrom != _fileListView.getHSelf())
					{
						colHeaderRClick = true;
						return TRUE;
					}

					int nbItem = ListView_GetItemCount(_fileListView.getHSelf());

					if (nbSelectedFiles() == 1)
					{
						int i = lpnmitem->iItem;
						if (i == -1 || i >= nbItem)
							return TRUE;

						auto odi = _fileListView.getOpenedDocInfo(static_cast<size_t>(i));
						activateDoc(odi);
					}

					if (nbSelectedFiles() >= 1)
					{
						// Redirect NM_RCLICK message to Notepad_plus handle
						NMHDR nmhdr{};
						nmhdr.code = reinterpret_cast<LPNMHDR>(lParam)->code; //NM_RCLICK
						nmhdr.hwndFrom = _hSelf;
						nmhdr.idFrom = ::GetDlgCtrlID(nmhdr.hwndFrom);
						::SendMessage(_hParent, WM_NOTIFY, nmhdr.idFrom, reinterpret_cast<LPARAM>(&nmhdr));
					}
					return TRUE;
				}

				case LVN_GETINFOTIP:
				{
					const auto pGetInfoTip = reinterpret_cast<LPNMLVGETINFOTIP>(lParam);
					int i = pGetInfoTip->iItem;
					if (i == -1)
						return TRUE;
					std::wstring fn = getFullFilePath(static_cast<size_t>(i));
					lstrcpyn(pGetInfoTip->pszText, fn.c_str(), pGetInfoTip->cchTextMax);
					return TRUE;
				}

				case LVN_COLUMNCLICK:
				{
					const auto pnmLV = reinterpret_cast<LPNMLISTVIEW>(lParam);
					_lastSortingDirection = setHeaderOrder(pnmLV->iSubItem);
					_lastSortingColumn = pnmLV->iSubItem;
					if (_lastSortingDirection != SortDirection::NONE)
					{
						startColumnSort();
					}
					else
					{
						_fileListView.reload();
						updateHeaderArrow();
					}
					return TRUE;
				}
				case HDN_DIVIDERDBLCLICK:
				case HDN_ENDTRACK:
				{
					NppParameters& nppParams = NppParameters::getInstance();
					NativeLangSpeaker* pNativeSpeaker = nppParams.getNativeLangSpeaker();
					
					const auto test = reinterpret_cast<LPNMHEADERW>(lParam);
					HWND hwndHD = ListView_GetHeader(_fileListView.getHSelf());
					wchar_t HDtext[MAX_PATH] = { '\0' };
					HDITEM hdi = {};
					hdi.mask = HDI_TEXT | HDI_WIDTH;
					hdi.pszText = HDtext;
					hdi.cchTextMax = MAX_PATH;
					Header_GetItem(hwndHD, test->iItem, &hdi);

					// storing column width data
					if (hdi.pszText == pNativeSpeaker->getAttrNameStr(L"Ext.", FS_ROOTNODE, FS_CLMNEXT))
						nppParams.getNppGUI()._fileSwitcherExtWidth = _dpiManager.unscale(hdi.cxy);
					else if (hdi.pszText == pNativeSpeaker->getAttrNameStr(L"Path", FS_ROOTNODE, FS_CLMNPATH))
						nppParams.getNppGUI()._fileSwitcherPathWidth = _dpiManager.unscale(hdi.cxy);

					return TRUE;
				}
				case LVN_KEYDOWN:
				{
					switch (reinterpret_cast<LPNMLVKEYDOWN>(lParam)->wVKey)
					{
						case VK_RETURN:
						{
							int i = ListView_GetSelectionMark(_fileListView.getHSelf());
							if (i == -1)
								return TRUE;

							auto odi = _fileListView.getOpenedDocInfo(static_cast<size_t>(i));
							activateDoc(odi);
							return TRUE;
						}
						default:
							break;
					}
				}
				break;

				default:
					break;
			}
		}
		return TRUE;

		case WM_SIZE:
		{
			const int width = LOWORD(lParam);
			const int height = HIWORD(lParam);
			_fileListView.reSizeToWH(width, height);
			break;
		}

		case WM_CONTEXTMENU:
		{
			if (nbSelectedFiles() == 0 || colHeaderRClick)
			{
				::TrackPopupMenu(_hGlobalMenu, 
					NppParameters::getInstance().getNativeLangSpeaker()->isRTL() ? TPM_RIGHTALIGN | TPM_LAYOUTRTL : TPM_LEFTALIGN,
					GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), 0, _hSelf, NULL);
				colHeaderRClick = false;
			}
			return TRUE;
		}

		case WM_COMMAND:
		{
			popupMenuCmd(LOWORD(wParam));
			break;
		}

		case WM_DESTROY:
		{
			_fileListView.destroy();
			::DestroyMenu(_hGlobalMenu);
			if (_hImaLst != nullptr)
			{
				::ImageList_Destroy(_hImaLst);
				_hImaLst = nullptr;
			}
			break;
		}

		default:
			break;
	}
	return DockingDlgInterface::run_dlgProc(message, wParam, lParam);
}

void VerticalFileSwitcher::initPopupMenus()
{
	NativeLangSpeaker* pNativeSpeaker = NppParameters::getInstance().getNativeLangSpeaker();
	const NppGUI& nppGUI = NppParameters::getInstance().getNppGUI();

	std::wstring extStr = pNativeSpeaker->getAttrNameStr(L"Ext.", FS_ROOTNODE, FS_CLMNEXT);
	std::wstring pathStr = pNativeSpeaker->getAttrNameStr(L"Path", FS_ROOTNODE, FS_CLMNPATH);
	std::wstring groupStr = pNativeSpeaker->getAttrNameStr(L"Group by View", FS_ROOTNODE, FS_LVGROUPS);

	_hGlobalMenu = ::CreatePopupMenu();
	::InsertMenu(_hGlobalMenu, CLMNEXT_ID, MF_BYCOMMAND | MF_STRING, CLMNEXT_ID, extStr.c_str());
	::InsertMenu(_hGlobalMenu, CLMNPATH_ID, MF_BYCOMMAND | MF_STRING, CLMNPATH_ID, pathStr.c_str());
	::InsertMenu(_hGlobalMenu, SEP_POS, MF_BYCOMMAND | MF_SEPARATOR, 0, nullptr);
	::InsertMenu(_hGlobalMenu, LVGROUPS_ID, MF_BYCOMMAND | MF_STRING, LVGROUPS_ID, groupStr.c_str());

	bool isExtColumn = nppGUI._fileSwitcherWithoutExtColumn;
	::CheckMenuItem(_hGlobalMenu, CLMNEXT_ID, MF_BYCOMMAND | (isExtColumn ? MF_UNCHECKED : MF_CHECKED));
	bool isPathColumn = nppGUI._fileSwitcherWithoutPathColumn;
	::CheckMenuItem(_hGlobalMenu, CLMNPATH_ID, MF_BYCOMMAND | (isPathColumn ? MF_UNCHECKED : MF_CHECKED));
	bool isListViewGroups = nppGUI._fileSwitcherDisableListViewGroups;
	::CheckMenuItem(_hGlobalMenu, LVGROUPS_ID, MF_BYCOMMAND | (isListViewGroups ? MF_UNCHECKED : MF_CHECKED));
}

void VerticalFileSwitcher::popupMenuCmd(int cmdID)
{
	switch (cmdID)
	{
		case CLMNEXT_ID:
		{
			bool& isExtColumn = NppParameters::getInstance().getNppGUI()._fileSwitcherWithoutExtColumn;
			isExtColumn = !isExtColumn;
			::CheckMenuItem(_hGlobalMenu, CLMNEXT_ID, MF_BYCOMMAND | (isExtColumn ? MF_UNCHECKED : MF_CHECKED));
			reload();
		}
		break;
		case CLMNPATH_ID:
		{
			bool& isPathColumn = NppParameters::getInstance().getNppGUI()._fileSwitcherWithoutPathColumn;
			isPathColumn = !isPathColumn;
			::CheckMenuItem(_hGlobalMenu, CLMNPATH_ID, MF_BYCOMMAND | (isPathColumn ? MF_UNCHECKED : MF_CHECKED));
			reload();
		}
		break;
		case LVGROUPS_ID:
		{
			bool& isListViewGroups = NppParameters::getInstance().getNppGUI()._fileSwitcherDisableListViewGroups;
			isListViewGroups = !isListViewGroups;
			::CheckMenuItem(_hGlobalMenu, LVGROUPS_ID, MF_BYCOMMAND | (isListViewGroups ? MF_UNCHECKED : MF_CHECKED));
			reload();
		}
		break;
	}
}

void VerticalFileSwitcher::display(bool toShow) const
{
	DockingDlgInterface::display(toShow);
	_fileListView.ensureVisibleCurrentItem();	// without this call the current item may stay above visible area after the program startup
}

void VerticalFileSwitcher::performDocDrop(int targetItem)
{
	OpenedDocInfo* odi = _fileListView.getOpenedDocInfo(static_cast<size_t>(targetItem));
	const int targetView = odi->_iView;
	const BufferID targetBuffer = static_cast<BufferID>(odi->_bufID);

	std::vector<BufferViewInfo> selectedFiles;
	for (const auto& file : _fileListView.getSelectedFiles())
	{
		if (file._iView != targetView)
			continue;
		if (file._bufID == targetBuffer)
			return;
		selectedFiles.push_back(file);
	}
	if (selectedFiles.empty())
		return;

	auto getDocIndex = [&](BufferID bufferID)
	{
		const auto docPosInfo = static_cast<int>(::SendMessage(_hParent, NPPM_GETPOSFROMBUFFERID, reinterpret_cast<WPARAM>(bufferID), targetView));
		if (docPosInfo == -1)
			return -1;
		return (docPosInfo << 2) >> 2;
	};

	struct DraggedDoc
	{
		BufferID _bufID;
		int _index;
	};

	const int initialTargetIndex = getDocIndex(targetBuffer);
	if (initialTargetIndex == -1)
		return;

	std::vector<DraggedDoc> above;
	std::vector<DraggedDoc> below;
	for (const auto& file : selectedFiles)
	{
		const int index = getDocIndex(file._bufID);
		if (index == -1)
			continue;
		if (index < initialTargetIndex)
			above.push_back({ file._bufID, index });
		else if (index > initialTargetIndex)
			below.push_back({ file._bufID, index });
	}

	auto sortByIndex = [](const DraggedDoc& lhs, const DraggedDoc& rhs)
	{
		return lhs._index < rhs._index;
	};
	std::sort(above.begin(), above.end(), sortByIndex);
	std::sort(below.begin(), below.end(), sortByIndex);

	bool anyMoved = false;
	bool moveFailed = false;
	BufferID lastBuffer = targetBuffer;
	int lastTo = -1;

	// The first destination is the target's current index: removing a source above
	// the target then leaves that source immediately after the target.
	int placed = -1;
	for (const auto& doc : above)
	{
		const int from = getDocIndex(doc._bufID);
		const int targetIndex = getDocIndex(targetBuffer);
		if (targetIndex == -1)
		{
			moveFailed = true;
			break;
		}
		const int to = targetIndex + placed + 1;
		if (from == -1 || from == to)
			continue;

		if (!::SendMessage(_hParent, NPPM_INTERNAL_MOVEDOC, targetView, MAKELONG(from, to)))
		{
			moveFailed = true;
			break;
		}
		anyMoved = true;
		lastBuffer = doc._bufID;
		lastTo = to;
		++placed;
	}

	if (!moveFailed)
	{
		for (const auto& doc : below)
		{
			const int from = getDocIndex(doc._bufID);
			const int to = getDocIndex(targetBuffer);
			if (to == -1)
				break;
			if (from == -1 || from == to)
				continue;

			if (!::SendMessage(_hParent, NPPM_INTERNAL_MOVEDOC, targetView, MAKELONG(from, to)))
			{
				break;
			}
			anyMoved = true;
			lastBuffer = doc._bufID;
			lastTo = to;
		}
	}

	if (!anyMoved)
		return;

	// Remember where the drop target is drawn, to keep it there after the list reload
	const HWND hList = _fileListView.getHSelf();
	RECT targetRectBefore{};
	const bool hasTargetRect = ListView_GetItemRect(hList, targetItem, &targetRectBefore, LVIR_BOUNDS) != FALSE;

	// Activate first: the order-changed notification reloads the list, and the reload
	// scrolls to the current document. Doing it in this order means that scroll targets
	// the document just dropped instead of the one that was current before the drag.
	const int lastIndex = getDocIndex(lastBuffer);
	if (lastIndex != -1)
		::SendMessage(_hParent, NPPM_ACTIVATEDOC, targetView, lastIndex);
	::SendMessage(_hParent, NPPM_INTERNAL_DOCORDERCHANGED, 0, lastTo);

	// The reload resets the scroll position: scroll the drop target back to where it was drawn
	RECT targetRectAfter{};
	const int targetItemAfter = _fileListView.find(targetBuffer, targetView);
	if (hasTargetRect && targetItemAfter != -1 && ListView_GetItemRect(hList, targetItemAfter, &targetRectAfter, LVIR_BOUNDS))
		ListView_Scroll(hList, 0, targetRectAfter.top - targetRectBefore.top);
	_fileListView.ensureVisibleCurrentItem();

	_ignoreNextClick = true;
}

void VerticalFileSwitcher::activateDoc(OpenedDocInfo *odi) const
{
	int view = odi->_iView;
	BufferID bufferID = static_cast<BufferID>(odi->_bufID);
	
	auto currentView = ::SendMessage(_hParent, NPPM_GETCURRENTVIEW, 0, 0);
	BufferID currentBufID = reinterpret_cast<BufferID>(::SendMessage(_hParent, NPPM_GETCURRENTBUFFERID, 0, 0));

	if (bufferID == currentBufID && view == currentView)
		return;
	
	const auto docPosInfo = static_cast<int>(::SendMessage(_hParent, NPPM_GETPOSFROMBUFFERID, reinterpret_cast<WPARAM>(bufferID), view));
	int view2set = docPosInfo >> 30;
	int index2Switch = (docPosInfo << 2) >> 2;

	::SendMessage(_hParent, NPPM_ACTIVATEDOC, view2set, index2Switch);
}

void VerticalFileSwitcher::closeDoc(OpenedDocInfo *odi) const
{
	int view = odi->_iView;
	BufferID bufferID = static_cast<BufferID>(odi->_bufID);
		
	const auto docPosInfo = static_cast<int>(::SendMessage(_hParent, NPPM_GETPOSFROMBUFFERID, reinterpret_cast<WPARAM>(bufferID), view));
	int view2set = docPosInfo >> 30;
	int index2Switch = (docPosInfo << 2) >> 2;

	::SendMessage(_hParent, NPPM_INTERNAL_CLOSEDOC, view2set, index2Switch);
}

SortDirection VerticalFileSwitcher::setHeaderOrder(int columnIndex)
{
	HWND hListView = _fileListView.getHSelf();
	LVCOLUMN lvc{};
	lvc.mask = LVCF_FMT;
	
	//strip HDF_SORTUP and HDF_SORTDOWN from old sort column
	if (_lastSortingColumn != columnIndex && _lastSortingDirection != SortDirection::NONE)
	{
		HWND colHeader = reinterpret_cast<HWND>(SendMessage(hListView, LVM_GETHEADER, 0, 0));
		const auto columnCount = static_cast<int>(::SendMessage(colHeader, HDM_GETITEMCOUNT, 0, 0));
		if (_lastSortingColumn < columnCount)
		{
			// Get current fmt
			SendMessage(hListView, LVM_GETCOLUMN, _lastSortingColumn, reinterpret_cast<LPARAM>(&lvc));
			
			// remove both sort-up and sort-down
			lvc.fmt = lvc.fmt & (~HDF_SORTUP) & (~HDF_SORTDOWN);
			SendMessage(hListView, LVM_SETCOLUMN, _lastSortingColumn, reinterpret_cast<LPARAM>(&lvc));
		}
		
		_lastSortingDirection = SortDirection::NONE;
	}
	
	if (_lastSortingDirection == SortDirection::NONE)
	{
		return SortDirection::UP;
	}
	
	if (_lastSortingDirection == SortDirection::UP)
	{
		return SortDirection::DOWN;
	}

	//if (_lastSortingDirection == SortDirection::DOWN)
	return SortDirection::NONE;
}

void VerticalFileSwitcher::updateHeaderArrow()
{
	HWND hListView = _fileListView.getHSelf();
	LVCOLUMN lvc{};
	lvc.mask = LVCF_FMT;
	
	SendMessage(hListView, LVM_GETCOLUMN, _lastSortingColumn, reinterpret_cast<LPARAM>(&lvc));
	
	if (_lastSortingDirection == SortDirection::UP)
	{
		lvc.fmt = (lvc.fmt | HDF_SORTUP) & ~HDF_SORTDOWN;
		SendMessage(hListView, LVM_SETCOLUMN, _lastSortingColumn, reinterpret_cast<LPARAM>(&lvc));
	}
	else if (_lastSortingDirection == SortDirection::DOWN)
	{
		lvc.fmt = (lvc.fmt & ~HDF_SORTUP) | HDF_SORTDOWN;
		SendMessage(hListView, LVM_SETCOLUMN, _lastSortingColumn, reinterpret_cast<LPARAM>(&lvc));
	}
	else if (_lastSortingDirection == SortDirection::NONE)
	{
		lvc.fmt = lvc.fmt & (~HDF_SORTUP) & (~HDF_SORTDOWN);
		SendMessage(hListView, LVM_SETCOLUMN, _lastSortingColumn, reinterpret_cast<LPARAM>(&lvc));
	}
}
