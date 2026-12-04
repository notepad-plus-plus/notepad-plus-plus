// This file is part of Notepad++ project
// Copyright (C)2006 Jens Lorenz <jens.plugin.npp@gmx.de>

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

#include <vector>

#include "Docking.h"
#include "DockingCont.h"
#include "Window.h"

#define DSPC_CLASS_NAME L"dockingManager"
#define	CONT_MAP_MAX	50

class DockingSplitter;

class DockingManager : public Window
{
public:
	DockingManager();
	~DockingManager() override;

	void init(HINSTANCE hInst, HWND hParent, Window ** ppWin);
	void reSizeTo(RECT & rc) override;

	void setClientWnd(Window ** ppWin) {
		_ppWindow = ppWin;
		_ppMainWindow = ppWin;
	}

	void showFloatingContainers(bool show);

	void updateContainerInfo(HWND hClient);
	void createDockableDlg(DockedWidgetData data, int iCont = CONT_LEFT, bool isVisible = false);
	void setActiveTab(int iCont, int iItem);
	void showDockableDlg(HWND hDlg, BOOL view);
	void showDockableDlg(wchar_t* pszName, BOOL view);

	DockingCont* toggleActiveWidget(DockingCont* pContSrc, UINT message, BOOL bNew = FALSE, LPRECT rcFloat = NULL);
	DockingCont* toggleVisWidget(DockingCont* pContSrc, UINT message, LPRECT rcFloat = NULL);

	void toggleActiveWidget(DockingCont* pContSrc, DockingCont* pContTgt);
	void toggleVisWidget(DockingCont* pContSrc, DockingCont* pContTgt);

	// get number of container
	int getContainerIndex(DockingCont* pCont); 

	// get all container in vector
	std::vector<DockingCont*> & getContainerInfo() {
		return _vContainer;
	}

	// get dock data (sized areas)
	void getDockInfo(tDockMgr* pDockData) const {
		*pDockData	= _dockData;
	}

	int getDockedContSize(int iCont);
	void setDockedContSize(int iCont, int iSize);
	void destroy() override;
	void resize();

private:
	Window						**_ppWindow = nullptr;
	RECT						_rcWork = {};
	RECT						_rect = {};
	Window						**_ppMainWindow = nullptr;
	std::vector<DockingCont*>	_vContainer;
	tDockMgr					_dockData;
	static BOOL					_isRegistered;
	BOOL						_isInitialized = FALSE;
	int							_iContMap[CONT_MAP_MAX] = { 0 };
	std::vector<DockingSplitter*>	_vSplitter;

	using Window::init;

	static LRESULT CALLBACK staticWinProc(HWND hwnd, UINT Message, WPARAM wParam, LPARAM lParam);
	LRESULT runProc(HWND hwnd, UINT Message, WPARAM wParam, LPARAM lParam);

	void	toggleWidget(DockingCont* pContSrc, DockingCont* pContTgt, DockedWidgetData TbData);

	// test if container exists
	BOOL doesContExist(size_t iCont);
	int	 findEmptyContainerIndex();
	LRESULT SendNotify(HWND hWnd, UINT message);

	// DPI-scaled splitter bar width (base value SPLITTER_WIDTH at 96 DPI)
	int getSplitterWidth() const {
		return DPIManagerV2::scale(SPLITTER_WIDTH, _hSelf);
	}
};
