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

#include "Notepad_plus.h"
#include "Parameters.h"
#include "Window.h"
#include "dpiManagerV2.h"
#include "resource.h"

inline constexpr int splitterSize = 8;

class Notepad_plus_Window : public Window
{
public:
	void init(HINSTANCE hInst, HWND parent, const wchar_t* cmdLine, CmdLineParams* cmdLineParams);

	bool isDlgsMsg(MSG *msg) const;

	HACCEL getAccTable() const {
		return _notepad_plus_plus_core.getAccTable();
	}

	bool emergency(const std::wstring& emergencySavedDir) {
		return _notepad_plus_plus_core.emergency(emergencySavedDir);
	}

	bool isPrelaunch() const {
		return _isPrelaunch;
	}

	void setIsPrelaunch(bool val) {
		_isPrelaunch = val;
	}

	std::wstring getPluginListVerStr() const {
		return _notepad_plus_plus_core.getPluginListVerStr();
	}

	void destroy() override {
		if (_hIconAbsent)
			::DestroyIcon(_hIconAbsent);
		::DestroyWindow(_hSelf);
	}

	static const wchar_t * getClassName() {
		return _className;
	}

	HICON getAbsentIcoHandle() const {
		return _hIconAbsent;
	}

	static HWND gNppHWND;	//static handle to Notepad++ window, NULL if non-existent

	void setStartupBgColor(COLORREF BgColor);

	static void loadTrayIcon(HINSTANCE hinst, HICON* icon) {
		DPIManagerV2::loadIcon(hinst, MAKEINTRESOURCE(IDI_M30ICON), ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), icon);
	}

	bool addClipboardListener() {
		if (!_isClipboardListener)
		{
			_isClipboardListener = ::AddClipboardFormatListener(_hSelf);
#ifndef NDEBUG
			if (!_isClipboardListener)
			{
				std::wstring msg = L"AddClipboardFormatListener failed!\n\nErrorCode: ";
				msg += std::to_wstring(::GetLastError());
				::MessageBoxW(_hSelf, msg.c_str(), L"Notepad_plus_Window::addClipboardListener", MB_OK | MB_APPLMODAL | MB_ICONWARNING);
			}
#endif
		}
		return _isClipboardListener;
	}

	void removeClipboardListener() {
		if (_isClipboardListener)
		{
			_isClipboardListener = false;
#ifdef NDEBUG
			::RemoveClipboardFormatListener(_hSelf);
#else
			BOOL bRemoved = ::RemoveClipboardFormatListener(_hSelf);
			if (!bRemoved)
			{
				std::wstring msg = L"RemoveClipboardFormatListener failed!\n\nErrorCode: ";
				msg += std::to_wstring(::GetLastError());
				::MessageBoxW(_hSelf, msg.c_str(), L"Notepad_plus_Window::removeClipboardListener", MB_OK | MB_APPLMODAL | MB_ICONWARNING);
			}
#endif
		}
	}

private:
	Notepad_plus _notepad_plus_plus_core;
	static LRESULT CALLBACK Notepad_plus_Proc(HWND hwnd, UINT Message, WPARAM wParam, LPARAM lParam);
	LRESULT runProc(HWND hwnd, UINT Message, WPARAM wParam, LPARAM lParam);

	static constexpr wchar_t _className[32] = L"Notepad++";
	bool _isPrelaunch = false;
	bool _disablePluginsManager = false;

	QuoteParams _quoteParams; // keep the availability of quote parameters for thread using
	std::wstring _userQuote; // keep the availability of this string for thread using

	HICON _hIconAbsent = nullptr;

	bool _isClipboardListener = false;

	using Window::init;
};
