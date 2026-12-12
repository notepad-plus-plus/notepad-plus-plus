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


#include "BabyGridAccessible.h"

#include <uiautomation.h>

#include <algorithm>
#include <iterator>
#include <string>

#include "BabyGrid.h"

namespace
{
	// UIAutomationCore.dll is loaded only once a UI Automation client (a screen reader for example) asks for the grid
	using PfnUiaReturnRawElementProvider = LRESULT(WINAPI*)(HWND, WPARAM, LPARAM, IRawElementProviderSimple*);
	using PfnUiaHostProviderFromHwnd = HRESULT(WINAPI*)(HWND, IRawElementProviderSimple**);
	using PfnUiaRaiseAutomationEvent = HRESULT(WINAPI*)(IRawElementProviderSimple*, EVENTID);
	using PfnUiaRaiseStructureChangedEvent = HRESULT(WINAPI*)(IRawElementProviderSimple*, StructureChangeType, int*, int);
	using PfnUiaClientsAreListening = BOOL(WINAPI*)();

	PfnUiaReturnRawElementProvider pfnUiaReturnRawElementProvider = nullptr;
	PfnUiaHostProviderFromHwnd pfnUiaHostProviderFromHwnd = nullptr;
	PfnUiaRaiseAutomationEvent pfnUiaRaiseAutomationEvent = nullptr;
	PfnUiaRaiseStructureChangedEvent pfnUiaRaiseStructureChangedEvent = nullptr;
	PfnUiaClientsAreListening pfnUiaClientsAreListening = nullptr;

	template <typename P>
	bool loadFn(HMODULE handle, P& pointer, const char* name) noexcept
	{
		if (auto* proc = ::GetProcAddress(handle, name); proc != nullptr)
		{
			pointer = reinterpret_cast<P>(reinterpret_cast<INT_PTR>(proc));
			return true;
		}
		return false;
	}

	bool isUiaCoreLoaded()
	{
		static const bool isLoaded = []() -> bool {
			HMODULE hUiaCore = ::LoadLibraryEx(L"UIAutomationCore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
			return hUiaCore != nullptr
				&& loadFn(hUiaCore, pfnUiaReturnRawElementProvider, "UiaReturnRawElementProvider")
				&& loadFn(hUiaCore, pfnUiaHostProviderFromHwnd, "UiaHostProviderFromHwnd")
				&& loadFn(hUiaCore, pfnUiaRaiseAutomationEvent, "UiaRaiseAutomationEvent")
				&& loadFn(hUiaCore, pfnUiaRaiseStructureChangedEvent, "UiaRaiseStructureChangedEvent")
				&& loadFn(hUiaCore, pfnUiaClientsAreListening, "UiaClientsAreListening");
		}();
		return isLoaded;
	}

	constexpr HRESULT uiaElementNotAvailable = static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
	constexpr HRESULT uiaInvalidOperation = static_cast<HRESULT>(UIA_E_INVALIDOPERATION);

	constexpr ProviderOptions uiaProviderOptions = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);

	void setVariantBool(VARIANT* pVariant, bool value)
	{
		pVariant->vt = VT_BOOL;
		pVariant->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
	}

	void setVariantInt(VARIANT* pVariant, int value)
	{
		pVariant->vt = VT_I4;
		pVariant->lVal = value;
	}
}

class BabyGridUiaRowProvider;

// Provider of the grid itself, exposed as a list (the UI Automation fragment root)
class BabyGridUiaProvider final : public IRawElementProviderSimple, public IRawElementProviderFragment, public IRawElementProviderFragmentRoot, public ISelectionProvider
{
public:
	explicit BabyGridUiaProvider(HWND hGrid) : _hGrid(hGrid)
	{
	}

	void disconnect()
	{
		_hGrid = nullptr;
	}

	bool isAlive() const
	{
		return _hGrid != nullptr;
	}

	bool hasFocus() const
	{
		return isAlive() && ::GetFocus() == _hGrid;
	}

	bool isEnabled() const
	{
		return isAlive() && ::IsWindowEnabled(_hGrid);
	}

	// The rows version changes when all the rows are replaced (filter, other shortcuts category...):
	// the row providers of the previous versions are not available anymore, so they cannot become other rows.
	void invalidateRows()
	{
		++_rowsVersion;
	}

	unsigned int getRowsVersion() const
	{
		return _rowsVersion;
	}

	int getRowCount() const
	{
		return sendGridMessage(BGM_GETROWS);
	}

	int getCurrentRow() const
	{
		return sendGridMessage(BGM_GETROW);
	}

	bool isValidRow(int row) const
	{
		return isAlive() && row >= 1 && row <= getRowCount();
	}

	std::wstring getRowText(int row) const;
	RECT getRowScreenRect(int row) const;
	void selectRow(int row) const;
	void focusRow(int row) const;

	// returns a new provider for the row, the caller owns the reference
	BabyGridUiaRowProvider* createRowProvider(int row);

	// IUnknown
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppInterface) override;
	ULONG STDMETHODCALLTYPE AddRef() override;
	ULONG STDMETHODCALLTYPE Release() override;

	// IRawElementProviderSimple
	HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override;
	HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID patternId, IUnknown** pRetVal) override;
	HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID propertyId, VARIANT* pRetVal) override;
	HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** pRetVal) override;

	// IRawElementProviderFragment
	HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment** pRetVal) override;
	HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override;
	HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* pRetVal) override;
	HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal) override;
	HRESULT STDMETHODCALLTYPE SetFocus() override;
	HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal) override;

	// IRawElementProviderFragmentRoot
	HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** pRetVal) override;
	HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** pRetVal) override;

	// ISelectionProvider
	HRESULT STDMETHODCALLTYPE GetSelection(SAFEARRAY** pRetVal) override;
	HRESULT STDMETHODCALLTYPE get_CanSelectMultiple(BOOL* pRetVal) override;
	HRESULT STDMETHODCALLTYPE get_IsSelectionRequired(BOOL* pRetVal) override;

private:
	~BabyGridUiaProvider() = default;

	int sendGridMessage(UINT message, WPARAM wParam = 0, LPARAM lParam = 0) const
	{
		return static_cast<int>(::SendMessage(_hGrid, message, wParam, lParam));
	}

	HWND _hGrid = nullptr;
	unsigned int _rowsVersion = 0;
	LONG _refCount = 1;
};

// Provider of a grid row, exposed as a list item
class BabyGridUiaRowProvider final : public IRawElementProviderSimple, public IRawElementProviderFragment, public ISelectionItemProvider
{
public:
	BabyGridUiaRowProvider(BabyGridUiaProvider* pGrid, int row) : _pGrid(pGrid), _rowsVersion(pGrid->getRowsVersion()), _row(row)
	{
		_pGrid->AddRef();
	}

	// IUnknown
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppInterface) override;
	ULONG STDMETHODCALLTYPE AddRef() override;
	ULONG STDMETHODCALLTYPE Release() override;

	// IRawElementProviderSimple
	HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override;
	HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID patternId, IUnknown** pRetVal) override;
	HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID propertyId, VARIANT* pRetVal) override;
	HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** pRetVal) override;

	// IRawElementProviderFragment
	HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment** pRetVal) override;
	HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** pRetVal) override;
	HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* pRetVal) override;
	HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal) override;
	HRESULT STDMETHODCALLTYPE SetFocus() override;
	HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal) override;

	// ISelectionItemProvider
	HRESULT STDMETHODCALLTYPE Select() override;
	HRESULT STDMETHODCALLTYPE AddToSelection() override;
	HRESULT STDMETHODCALLTYPE RemoveFromSelection() override;
	HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* pRetVal) override;
	HRESULT STDMETHODCALLTYPE get_SelectionContainer(IRawElementProviderSimple** pRetVal) override;

private:
	~BabyGridUiaRowProvider()
	{
		_pGrid->Release();
	}

	bool isAvailable() const
	{
		return _rowsVersion == _pGrid->getRowsVersion() && _pGrid->isValidRow(_row);
	}

	BabyGridUiaProvider* _pGrid = nullptr;
	unsigned int _rowsVersion = 0;
	int _row = 0;
	LONG _refCount = 1;
};


//
// BabyGridUiaProvider
//

std::wstring BabyGridUiaProvider::getRowText(int row) const
{
	// the row is read as its non-empty cells separated by commas, e.g. "Copy, Ctrl+C, Edit"
	std::wstring rowText;
	const int nbCols = sendGridMessage(BGM_GETCOLS);
	for (int col = 1; col <= nbCols; ++col)
	{
		if (sendGridMessage(BGM_GETCOLWIDTH, static_cast<WPARAM>(col)) <= 0) // hidden column
			continue;

		BGCELL cell;
		cell.row = row;
		cell.col = col;
		wchar_t cellText[BGCELLDATA_BUFFERLEN]{};
		::SendMessage(_hGrid, BGM_GETCELLDATA, reinterpret_cast<WPARAM>(&cell), reinterpret_cast<LPARAM>(cellText));
		if (cellText[0] == L'\0')
			continue;

		if (!rowText.empty())
			rowText += L", ";
		rowText += cellText;
	}
	return rowText;
}

RECT BabyGridUiaProvider::getRowScreenRect(int row) const
{
	// returns an empty rectangle if the row is scrolled out of the grid view
	RECT rcRow{};
	if (!isValidRow(row))
		return rcRow;

	const int homeRow = sendGridMessage(BGM_GETHOMEROW);
	const int rowHeight = sendGridMessage(BGM_GETROWHEIGHT);
	if (row < homeRow || rowHeight <= 0)
		return rcRow;

	RECT rcClient{};
	::GetClientRect(_hGrid, &rcClient);
	const int rowTop = sendGridMessage(BGM_GETTITLEHEIGHT) + sendGridMessage(BGM_GETHEADERROWHEIGHT) + (row - homeRow) * rowHeight;
	if (rowTop >= rcClient.bottom)
		return rcRow;

	rcRow.left = rcClient.left;
	rcRow.top = rowTop;
	rcRow.right = rcClient.right;
	rcRow.bottom = std::min<LONG>(rowTop + rowHeight, rcClient.bottom);
	::MapWindowPoints(_hGrid, HWND_DESKTOP, reinterpret_cast<LPPOINT>(&rcRow), 2);
	return rcRow;
}

void BabyGridUiaProvider::selectRow(int row) const
{
	if (row == getCurrentRow())
		return;

	::SendMessage(_hGrid, BGM_SETCURSORPOS, static_cast<WPARAM>(row), static_cast<LPARAM>(sendGridMessage(BGM_GETCOL)));
	::SendMessage(_hGrid, BGM_NOTIFYROWCHANGED, 0, 0);
}

void BabyGridUiaProvider::focusRow(int row) const
{
	::SetFocus(_hGrid);
	selectRow(row);
}

BabyGridUiaRowProvider* BabyGridUiaProvider::createRowProvider(int row)
{
	return new BabyGridUiaRowProvider(this, row);
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::QueryInterface(REFIID riid, void** ppInterface)
{
	if (!ppInterface)
		return E_INVALIDARG;

	if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple))
		*ppInterface = static_cast<IRawElementProviderSimple*>(this);
	else if (riid == __uuidof(IRawElementProviderFragment))
		*ppInterface = static_cast<IRawElementProviderFragment*>(this);
	else if (riid == __uuidof(IRawElementProviderFragmentRoot))
		*ppInterface = static_cast<IRawElementProviderFragmentRoot*>(this);
	else if (riid == __uuidof(ISelectionProvider))
		*ppInterface = static_cast<ISelectionProvider*>(this);
	else
	{
		*ppInterface = nullptr;
		return E_NOINTERFACE;
	}

	AddRef();
	return S_OK;
}

ULONG STDMETHODCALLTYPE BabyGridUiaProvider::AddRef()
{
	return static_cast<ULONG>(::InterlockedIncrement(&_refCount));
}

ULONG STDMETHODCALLTYPE BabyGridUiaProvider::Release()
{
	const LONG refCount = ::InterlockedDecrement(&_refCount);
	if (refCount == 0)
		delete this;
	return static_cast<ULONG>(refCount);
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::get_ProviderOptions(ProviderOptions* pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = uiaProviderOptions;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::GetPatternProvider(PATTERNID patternId, IUnknown** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	if (!isAlive())
		return uiaElementNotAvailable;

	if (patternId == UIA_SelectionPatternId)
	{
		*pRetVal = static_cast<ISelectionProvider*>(this);
		AddRef();
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::GetPropertyValue(PROPERTYID propertyId, VARIANT* pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	pRetVal->vt = VT_EMPTY;
	if (!isAlive())
		return uiaElementNotAvailable;

	// the other properties are provided by the host window
	switch (propertyId)
	{
		case UIA_ControlTypePropertyId:
		{
			setVariantInt(pRetVal, UIA_ListControlTypeId);
			break;
		}

		case UIA_IsKeyboardFocusablePropertyId:
		{
			setVariantBool(pRetVal, true);
			break;
		}

		default:
			break;
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::get_HostRawElementProvider(IRawElementProviderSimple** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	if (!isAlive())
		return uiaElementNotAvailable;

	return pfnUiaHostProviderFromHwnd(_hGrid, pRetVal);
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::Navigate(NavigateDirection direction, IRawElementProviderFragment** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	if (!isAlive())
		return uiaElementNotAvailable;

	// the parent and the siblings of the grid are provided by the host window
	const int nbRows = getRowCount();
	if (nbRows > 0)
	{
		if (direction == NavigateDirection_FirstChild)
			*pRetVal = createRowProvider(1);
		else if (direction == NavigateDirection_LastChild)
			*pRetVal = createRowProvider(nbRows);
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::GetRuntimeId(SAFEARRAY** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr; // provided by the host window
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::get_BoundingRectangle(UiaRect* pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = UiaRect{}; // provided by the host window
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::SetFocus()
{
	if (!isAlive())
		return uiaElementNotAvailable;

	::SetFocus(_hGrid);
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = this;
	AddRef();
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	if (!isAlive())
		return uiaElementNotAvailable;

	POINT pt{ static_cast<LONG>(x), static_cast<LONG>(y) };
	::ScreenToClient(_hGrid, &pt);

	const int rowsTop = sendGridMessage(BGM_GETTITLEHEIGHT) + sendGridMessage(BGM_GETHEADERROWHEIGHT);
	const int rowHeight = sendGridMessage(BGM_GETROWHEIGHT);
	if (pt.y >= rowsTop && rowHeight > 0)
	{
		const int row = sendGridMessage(BGM_GETHOMEROW) + static_cast<int>(pt.y - rowsTop) / rowHeight;
		if (isValidRow(row))
		{
			*pRetVal = createRowProvider(row);
			return S_OK;
		}
	}

	// the point is on the header or below the last row
	*pRetVal = this;
	AddRef();
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::GetFocus(IRawElementProviderFragment** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	if (!isAlive())
		return uiaElementNotAvailable;

	// when the grid has the focus, the focus is on its current row
	const int currentRow = getCurrentRow();
	if (hasFocus() && isValidRow(currentRow))
		*pRetVal = createRowProvider(currentRow);

	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::GetSelection(SAFEARRAY** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	if (!isAlive())
		return uiaElementNotAvailable;

	const int currentRow = getCurrentRow();
	const bool hasSelection = isValidRow(currentRow);
	SAFEARRAY* pSelection = ::SafeArrayCreateVector(VT_UNKNOWN, 0, hasSelection ? 1UL : 0UL);
	if (!pSelection)
		return E_OUTOFMEMORY;

	if (hasSelection)
	{
		BabyGridUiaRowProvider* pRow = createRowProvider(currentRow);
		LONG index = 0;
		const HRESULT hr = ::SafeArrayPutElement(pSelection, &index, static_cast<IRawElementProviderSimple*>(pRow));
		pRow->Release();
		if (FAILED(hr))
		{
			::SafeArrayDestroy(pSelection);
			return hr;
		}
	}

	*pRetVal = pSelection;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::get_CanSelectMultiple(BOOL* pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = FALSE;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaProvider::get_IsSelectionRequired(BOOL* pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = TRUE;
	return S_OK;
}


//
// BabyGridUiaRowProvider
//

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::QueryInterface(REFIID riid, void** ppInterface)
{
	if (!ppInterface)
		return E_INVALIDARG;

	if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple))
		*ppInterface = static_cast<IRawElementProviderSimple*>(this);
	else if (riid == __uuidof(IRawElementProviderFragment))
		*ppInterface = static_cast<IRawElementProviderFragment*>(this);
	else if (riid == __uuidof(ISelectionItemProvider))
		*ppInterface = static_cast<ISelectionItemProvider*>(this);
	else
	{
		*ppInterface = nullptr;
		return E_NOINTERFACE;
	}

	AddRef();
	return S_OK;
}

ULONG STDMETHODCALLTYPE BabyGridUiaRowProvider::AddRef()
{
	return static_cast<ULONG>(::InterlockedIncrement(&_refCount));
}

ULONG STDMETHODCALLTYPE BabyGridUiaRowProvider::Release()
{
	const LONG refCount = ::InterlockedDecrement(&_refCount);
	if (refCount == 0)
		delete this;
	return static_cast<ULONG>(refCount);
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::get_ProviderOptions(ProviderOptions* pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = uiaProviderOptions;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::GetPatternProvider(PATTERNID patternId, IUnknown** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	if (!isAvailable())
		return uiaElementNotAvailable;

	if (patternId == UIA_SelectionItemPatternId)
	{
		*pRetVal = static_cast<ISelectionItemProvider*>(this);
		AddRef();
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::GetPropertyValue(PROPERTYID propertyId, VARIANT* pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	pRetVal->vt = VT_EMPTY;
	if (!isAvailable())
		return uiaElementNotAvailable;

	switch (propertyId)
	{
		case UIA_ControlTypePropertyId:
		{
			setVariantInt(pRetVal, UIA_ListItemControlTypeId);
			break;
		}

		case UIA_NamePropertyId:
		{
			pRetVal->bstrVal = ::SysAllocString(_pGrid->getRowText(_row).c_str());
			if (pRetVal->bstrVal)
				pRetVal->vt = VT_BSTR;
			break;
		}

		case UIA_IsKeyboardFocusablePropertyId:
		{
			setVariantBool(pRetVal, true);
			break;
		}

		case UIA_HasKeyboardFocusPropertyId:
		{
			setVariantBool(pRetVal, _pGrid->hasFocus() && _row == _pGrid->getCurrentRow());
			break;
		}

		case UIA_IsEnabledPropertyId:
		{
			setVariantBool(pRetVal, _pGrid->isEnabled());
			break;
		}

		case UIA_IsOffscreenPropertyId:
		{
			const RECT rcRow = _pGrid->getRowScreenRect(_row);
			setVariantBool(pRetVal, ::IsRectEmpty(&rcRow) != FALSE);
			break;
		}

		case UIA_PositionInSetPropertyId:
		{
			setVariantInt(pRetVal, _row);
			break;
		}

		case UIA_SizeOfSetPropertyId:
		{
			setVariantInt(pRetVal, _pGrid->getRowCount());
			break;
		}

		default:
			break;
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::get_HostRawElementProvider(IRawElementProviderSimple** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr; // a row has no window of its own
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::Navigate(NavigateDirection direction, IRawElementProviderFragment** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	if (!isAvailable())
		return uiaElementNotAvailable;

	switch (direction)
	{
		case NavigateDirection_Parent:
		{
			*pRetVal = _pGrid;
			_pGrid->AddRef();
			break;
		}

		case NavigateDirection_NextSibling:
		{
			if (_pGrid->isValidRow(_row + 1))
				*pRetVal = _pGrid->createRowProvider(_row + 1);
			break;
		}

		case NavigateDirection_PreviousSibling:
		{
			if (_pGrid->isValidRow(_row - 1))
				*pRetVal = _pGrid->createRowProvider(_row - 1);
			break;
		}

		default: // a row has no child
			break;
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::GetRuntimeId(SAFEARRAY** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	if (!isAvailable())
		return uiaElementNotAvailable;

	int runtimeId[]{ UiaAppendRuntimeId, static_cast<int>(_rowsVersion), _row };
	SAFEARRAY* pRuntimeId = ::SafeArrayCreateVector(VT_I4, 0, static_cast<ULONG>(std::size(runtimeId)));
	if (!pRuntimeId)
		return E_OUTOFMEMORY;

	for (LONG i = 0; i < static_cast<LONG>(std::size(runtimeId)); ++i)
	{
		const HRESULT hr = ::SafeArrayPutElement(pRuntimeId, &i, &runtimeId[i]);
		if (FAILED(hr))
		{
			::SafeArrayDestroy(pRuntimeId);
			return hr;
		}
	}

	*pRetVal = pRuntimeId;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::get_BoundingRectangle(UiaRect* pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = UiaRect{};
	if (!isAvailable())
		return uiaElementNotAvailable;

	const RECT rcRow = _pGrid->getRowScreenRect(_row);
	pRetVal->left = rcRow.left;
	pRetVal->top = rcRow.top;
	pRetVal->width = rcRow.right - rcRow.left;
	pRetVal->height = rcRow.bottom - rcRow.top;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::GetEmbeddedFragmentRoots(SAFEARRAY** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = nullptr;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::SetFocus()
{
	if (!isAvailable())
		return uiaElementNotAvailable;

	_pGrid->focusRow(_row);
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::get_FragmentRoot(IRawElementProviderFragmentRoot** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = _pGrid;
	_pGrid->AddRef();
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::Select()
{
	if (!isAvailable())
		return uiaElementNotAvailable;

	_pGrid->selectRow(_row);
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::AddToSelection()
{
	if (!isAvailable())
		return uiaElementNotAvailable;

	// only one row can be selected
	return _row == _pGrid->getCurrentRow() ? S_OK : uiaInvalidOperation;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::RemoveFromSelection()
{
	if (!isAvailable())
		return uiaElementNotAvailable;

	// a row is always selected
	return _row == _pGrid->getCurrentRow() ? uiaInvalidOperation : S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::get_IsSelected(BOOL* pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = FALSE;
	if (!isAvailable())
		return uiaElementNotAvailable;

	*pRetVal = _row == _pGrid->getCurrentRow() ? TRUE : FALSE;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE BabyGridUiaRowProvider::get_SelectionContainer(IRawElementProviderSimple** pRetVal)
{
	if (!pRetVal)
		return E_INVALIDARG;

	*pRetVal = _pGrid;
	_pGrid->AddRef();
	return S_OK;
}


//
// BabyGridAccessible
//

LRESULT BabyGridAccessible::onGetObject(HWND hGrid, WPARAM wParam, LPARAM lParam)
{
	if (static_cast<long>(lParam) == static_cast<long>(UiaRootObjectId) && isUiaCoreLoaded())
	{
		if (!_pProvider)
		{
			_pProvider = new BabyGridUiaProvider(hGrid);

			// the client may ask for the grid only after the grid got the focus: let it know about the focused row
			notifyCurrentRowChanged(hGrid);
		}

		return pfnUiaReturnRawElementProvider(hGrid, wParam, lParam, _pProvider);
	}
	return ::DefWindowProc(hGrid, WM_GETOBJECT, wParam, lParam);
}

void BabyGridAccessible::notifyCurrentRowChanged(HWND hGrid)
{
	// nothing to do if no UI Automation client uses the grid
	if (_pProvider)
		postEvents(hGrid);
}

void BabyGridAccessible::notifyRowsReplaced(HWND hGrid)
{
	if (!_pProvider)
		return;

	_pProvider->invalidateRows();
	_areRowsReplaced = true;
	postEvents(hGrid);
}

void BabyGridAccessible::postEvents(HWND hGrid)
{
	// the events already on their way will be raised with the state of the grid at that time
	if (!_isEventPending)
		_isEventPending = ::PostMessage(hGrid, BGM_RAISEUIAEVENTS, 0, 0) != FALSE;
}

void BabyGridAccessible::raiseEvents()
{
	const bool areRowsReplaced = _areRowsReplaced;
	_isEventPending = false;
	_areRowsReplaced = false;
	if (!_pProvider || !pfnUiaClientsAreListening())
		return;

	// the clients have to get the new rows
	if (areRowsReplaced)
		pfnUiaRaiseStructureChangedEvent(_pProvider, StructureChangeType_ChildrenInvalidated, nullptr, 0);

	if (!_pProvider->hasFocus())
		return;

	const int currentRow = _pProvider->getCurrentRow();
	if (!_pProvider->isValidRow(currentRow))
		return;

	// the current row is both the selected item and the focused item of the list
	BabyGridUiaRowProvider* pRow = _pProvider->createRowProvider(currentRow);
	pfnUiaRaiseAutomationEvent(pRow, UIA_SelectionItem_ElementSelectedEventId);
	pfnUiaRaiseAutomationEvent(pRow, UIA_AutomationFocusChangedEventId);
	pRow->Release();
}

void BabyGridAccessible::release(HWND hGrid)
{
	_isEventPending = false;
	_areRowsReplaced = false;
	if (!_pProvider)
		return;

	// the clients still holding the grid providers will get UIA_E_ELEMENTNOTAVAILABLE from now on
	pfnUiaReturnRawElementProvider(hGrid, 0, 0, nullptr);
	_pProvider->disconnect();
	_pProvider->Release();
	_pProvider = nullptr;
}
