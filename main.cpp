#include "device.h"
#include "worker.h"
#include "wintypes.h"

#include "resource.h"

#include <commctrl.h>
#include <windowsx.h>
#include <winuser.h>

#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(linker,"\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

constexpr wchar_t kClassName[] = L"FSMSI_WINDOW_CLASS";
constexpr UINT WM_APP_ENUM_DONE = WM_APP + 1;
constexpr UINT WM_APP_APPLY_DONE = WM_APP + 2;

enum : int {
	ID_LIST = 2001,
	ID_SEARCH,
	ID_PRESENT_ONLY,
	ID_REFRESH,
	ID_EDIT,
	ID_REVERT,
	ID_APPLY,
	ID_STATUS,
	ID_PENDING,
};

enum class LoadState { Loading, Ready };

struct Column { const wchar_t* title; int width; };
const Column kColumns[] = {
	{ L"Device",   300 },
	{ L"Class",     90 },
	{ L"Mode",      60 },
	{ L"IRQ",      140 },
	{ L"MSI",       60 },
	{ L"Limit",     55 },
	{ L"Priority",  80 },
	{ L"Location", 220 },
};

struct Window {
	HWND hwnd = nullptr;
	HWND list = nullptr;
	HWND search = nullptr;
	HWND present = nullptr;
	HWND status = nullptr;
	HWND pending = nullptr;
	HWND refresh = nullptr;
	HWND edit = nullptr;
	HWND revert = nullptr;
	HWND apply = nullptr;

	LoadState state = LoadState::Loading;

	std::vector<PciDevice> devices;
	std::vector<int>       shown;
	std::wstring           filter;
	bool                   presentOnly = true;

	bool         applyOk = false;
	std::wstring applyMessage;
	int          applyCount = 0;
};

Window wnd;

static std::wstring lower(std::wstring s)
{
	for (wchar_t& c : s) c = towlower(c);
	return s;
}

static int dirtyCount()
{
	int n = 0;
	for (const PciDevice& d : wnd.devices) if (d.dirty()) ++n;
	return n;
}

static void setStatus(const std::wstring& text)
{
	if (wnd.status) SetWindowTextW(wnd.status, text.c_str());
}

static void refreshPendingLabel()
{
	const int n = dirtyCount();
	std::wstring text;
	if (n == 0) {
		text = L"No pending changes.";
	}
	else {
		text = std::to_wstring(n)
			+ (n == 1 ? L" device changed."
				: L" devices changed.");
	}
	if (wnd.pending) SetWindowTextW(wnd.pending, text.c_str());
	EnableWindow(wnd.apply, n > 0);
	EnableWindow(wnd.revert, n > 0);
}

static void applyFilter()
{
	wnd.shown.clear();
	const std::wstring needle = lower(wnd.filter);
	for (int i = 0; i < int(wnd.devices.size()); ++i) {
		const PciDevice& d = wnd.devices[size_t(i)];
		if (wnd.presentOnly && !d.present)
			continue;
		if (!needle.empty()) {
			const std::wstring hay =
				lower(d.name + L" " + d.deviceClass + L" " + d.location
					+ L" " + d.deviceId);
			if (hay.find(needle) == std::wstring::npos)
				continue;
		}
		wnd.shown.push_back(i);
	}
	ListView_SetItemCountEx(wnd.list, int(wnd.shown.size()), LVSICF_NOSCROLL);
	InvalidateRect(wnd.list, nullptr, TRUE);

	setStatus(std::to_wstring(wnd.shown.size()) + L" of "
		+ std::to_wstring(wnd.devices.size()) + L" devices shown.");
}

static void startEnumerate()
{
	wnd.state = LoadState::Loading;
	setStatus(L"Reading PCI devices...");
	EnableWindow(wnd.refresh, FALSE);

	Worker::shared().post([] {
		auto* result = new std::vector<PciDevice>(enumerateDevices());
		PostMessageW(wnd.hwnd, WM_APP_ENUM_DONE, 0,
			reinterpret_cast<LPARAM>(result));
		});
}

static void startApply()
{
	const int n = dirtyCount();
	if (n == 0)
		return;

	const std::wstring prompt =
		L"Write interrupt settings for " + std::to_wstring(n)
		+ (n == 1 ? L" device?" : L" devices?");
	if (MessageBoxW(wnd.hwnd, prompt.c_str(), L"fsmsi",
		MB_ICONWARNING | MB_OKCANCEL | MB_DEFBUTTON2) != IDOK)
		return;

	EnableWindow(wnd.apply, FALSE);
	setStatus(L"Writing...");

	auto* snapshot = new std::vector<PciDevice>(wnd.devices);
	Worker::shared().post([snapshot] {
		const DeviceResult<int> r = applyChanges(*snapshot);
		delete snapshot;
		if (r) {
			wnd.applyOk = true;
			wnd.applyCount = *r;
			wnd.applyMessage.clear();
		}
		else {
			wnd.applyOk = false;
			wnd.applyCount = 0;
			wnd.applyMessage = r.error().describe();
		}
		PostMessageW(wnd.hwnd, WM_APP_APPLY_DONE, 0, 0);
		});
}

static void revertPending()
{
	for (PciDevice& d : wnd.devices) {
		d.msiSupported = d.origMsiSupported;
		d.messageLimit = d.origMessageLimit;
		d.priority = d.origPriority;
	}
	refreshPendingLabel();
	InvalidateRect(wnd.list, nullptr, TRUE);
}

INT_PTR CALLBACK editProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
	static PciDevice* target = nullptr;

	switch (msg) {
	case WM_INITDIALOG: {
		target = reinterpret_cast<PciDevice*>(lp);
		SetDlgItemTextW(dlg, IDC_EDIT_DEVICE, target->name.c_str());
		CheckDlgButton(dlg, IDC_EDIT_MSI,
			target->msiSupported ? BST_CHECKED : BST_UNCHECKED);
		SetDlgItemInt(dlg, IDC_EDIT_LIMIT, UINT(target->messageLimit), FALSE);

		HWND combo = GetDlgItem(dlg, IDC_EDIT_PRIORITY);
		for (Priority p : { Priority::Undefined, Priority::Low,
			Priority::Normal, Priority::High })
			ComboBox_AddString(combo, priorityLabel(p));
		ComboBox_SetCurSel(combo, int(target->priority));
		return TRUE;
	}
	case WM_COMMAND:
		if (LOWORD(wp) == IDOK) {
			target->msiSupported = IsDlgButtonChecked(dlg, IDC_EDIT_MSI) == BST_CHECKED;
			BOOL ok = FALSE;
			const UINT limit = GetDlgItemInt(dlg, IDC_EDIT_LIMIT, &ok, FALSE);
			target->messageLimit = ok ? int(limit) : 0;
			const int sel = ComboBox_GetCurSel(GetDlgItem(dlg, IDC_EDIT_PRIORITY));
			target->priority = static_cast<Priority>(sel < 0 ? 0 : sel);
			EndDialog(dlg, IDOK);
			return TRUE;
		}
		if (LOWORD(wp) == IDCANCEL) {
			EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		break;
	default:
		break;
	}
	return FALSE;
}

static void editSelected()
{
	const int sel = ListView_GetNextItem(wnd.list, -1, LVNI_SELECTED);
	if (sel < 0 || sel >= int(wnd.shown.size()))
		return;
	PciDevice& d = wnd.devices[size_t(wnd.shown[size_t(sel)])];

	if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_EDIT),
		wnd.hwnd, editProc, reinterpret_cast<LPARAM>(&d)) == IDOK) {
		refreshPendingLabel();
		ListView_RedrawItems(wnd.list, sel, sel);
	}
}

static void layout()
{
	RECT rc{};
	GetClientRect(wnd.hwnd, &rc);
	const int pad = 10;
	const int rowH = 24;
	const int w = rc.right - rc.left;
	const int h = rc.bottom - rc.top;

	int x = pad;
	MoveWindow(wnd.search, x, pad, 240, rowH, TRUE);            x += 240 + pad;
	MoveWindow(wnd.present, x, pad + 3, 150, rowH, TRUE);       x += 150 + pad;
	MoveWindow(wnd.refresh, x, pad, 80, rowH, TRUE);

	const int btnW = 90;
	int rx = w - pad - btnW;
	MoveWindow(wnd.apply, rx, pad, btnW, rowH, TRUE);  rx -= btnW + 6;
	MoveWindow(wnd.revert, rx, pad, btnW, rowH, TRUE);  rx -= btnW + 6;
	MoveWindow(wnd.edit, rx, pad, btnW, rowH, TRUE);

	const int top = pad + rowH + pad;
	const int bottom = h - pad - rowH;
	MoveWindow(wnd.list, pad, top, w - 2 * pad, bottom - top - 6, TRUE);
	MoveWindow(wnd.status, pad, bottom, (w - 2 * pad) / 2, rowH, TRUE);
	MoveWindow(wnd.pending, pad + (w - 2 * pad) / 2, bottom, (w - 2 * pad) / 2, rowH,
		TRUE);
}

void fillRow(NMLVDISPINFOW* di)
{
	const int row = di->item.iItem;
	if (row < 0 || row >= int(wnd.shown.size()))
		return;
	const PciDevice& d = wnd.devices[size_t(wnd.shown[size_t(row)])];
	if (!(di->item.mask & LVIF_TEXT))
		return;

	static std::wstring scratch;
	switch (di->item.iSubItem) {
	case 0: scratch = d.present ? d.name : d.name + L"  (not present)"; break;
	case 1: scratch = d.deviceClass; break;
	case 2: scratch = d.modeText(); break;
	case 3: scratch = d.irqText(); break;
	case 4: scratch = d.hasMsiKey ? (d.msiSupported ? L"On" : L"Off") : L"-"; break;
	case 5: scratch = d.messageLimit > 0 ? std::to_wstring(d.messageLimit)
		: std::wstring(L"default"); break;
	case 6: scratch = priorityLabel(d.priority); break;
	case 7: scratch = d.location; break;
	default: scratch.clear(); break;
	}

	if (di->item.iSubItem == 0 && d.dirty())
		scratch = L"* " + scratch;

	di->item.pszText = const_cast<LPWSTR>(scratch.c_str());
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_CREATE: {
		wnd.hwnd = hwnd;
		HINSTANCE inst = GetModuleHandleW(nullptr);

		wnd.search = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(ID_SEARCH), inst, nullptr);
		SendMessageW(wnd.search, EM_SETCUEBANNER, TRUE,
			reinterpret_cast<LPARAM>(L"Filter by name, class or slot"));

		wnd.present = CreateWindowExW(0, L"BUTTON", L"Present devices only",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(ID_PRESENT_ONLY), inst, nullptr);
		Button_SetCheck(wnd.present, BST_CHECKED);

		wnd.refresh = CreateWindowExW(0, L"BUTTON", L"Refresh",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(ID_REFRESH), inst, nullptr);
		wnd.edit = CreateWindowExW(0, L"BUTTON", L"Edit...",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(ID_EDIT), inst, nullptr);
		wnd.revert = CreateWindowExW(0, L"BUTTON", L"Discard",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(ID_REVERT), inst, nullptr);
		wnd.apply = CreateWindowExW(0, L"BUTTON", L"Write",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(ID_APPLY), inst, nullptr);

		wnd.list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
			WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL
			| LVS_OWNERDATA | LVS_SHOWSELALWAYS,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(ID_LIST), inst, nullptr);
		ListView_SetExtendedListViewStyle(wnd.list,
			LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);

		for (int i = 0; i < int(std::size(kColumns)); ++i) {
			LVCOLUMNW col{};
			col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
			col.pszText = const_cast<LPWSTR>(kColumns[i].title);
			col.cx = kColumns[i].width;
			col.iSubItem = i;
			ListView_InsertColumn(wnd.list, i, &col);
		}

		wnd.status = CreateWindowExW(0, L"STATIC", L"",
			WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
			reinterpret_cast<HMENU>(ID_STATUS), inst, nullptr);
		wnd.pending = CreateWindowExW(0, L"STATIC", L"",
			WS_CHILD | WS_VISIBLE | SS_RIGHT, 0, 0, 0, 0, hwnd,
			reinterpret_cast<HMENU>(ID_PENDING), inst, nullptr);

		HFONT font = reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
		NONCLIENTMETRICSW ncm{};
		ncm.cbSize = sizeof(ncm);
		if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
			font = CreateFontIndirectW(&ncm.lfMessageFont);
		for (HWND c : { wnd.search, wnd.present, wnd.refresh, wnd.edit, wnd.revert,
			wnd.apply, wnd.list, wnd.status, wnd.pending })
			SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

		refreshPendingLabel();
		startEnumerate();
		return 0;
	}

	case WM_SIZE:
		layout();
		return 0;

	case WM_GETMINMAXINFO: {
		auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
		mmi->ptMinTrackSize.x = 900;
		mmi->ptMinTrackSize.y = 420;
		return 0;
	}

	case WM_APP_ENUM_DONE: {
		auto* result = reinterpret_cast<std::vector<PciDevice>*>(lp);
		wnd.devices = std::move(*result);
		delete result;
		wnd.state = LoadState::Ready;
		EnableWindow(wnd.refresh, TRUE);
		applyFilter();
		refreshPendingLabel();
		return 0;
	}

	case WM_APP_APPLY_DONE: {
		EnableWindow(wnd.apply, TRUE);
		if (wnd.applyOk) {
			MessageBoxW(hwnd,
				(std::to_wstring(wnd.applyCount)
					+ L" device(s) written. Restart Windows for the new interrupt "
					L"settings to take effect.").c_str(),
				L"fsmsi", MB_ICONINFORMATION | MB_OK);
			startEnumerate();
		}
		else {
			MessageBoxW(hwnd, wnd.applyMessage.c_str(), L"fsmsi",
				MB_ICONERROR | MB_OK);
			setStatus(L"Nothing was written.");
		}
		return 0;
	}

	case WM_NOTIFY: {
		auto* nm = reinterpret_cast<LPNMHDR>(lp);
		if (nm->idFrom != ID_LIST)
			break;
		if (nm->code == LVN_GETDISPINFOW) {
			fillRow(reinterpret_cast<NMLVDISPINFOW*>(lp));
			return 0;
		}
		if (nm->code == NM_DBLCLK) {
			editSelected();
			return 0;
		}
		break;
	}

	case WM_COMMAND: {
		const int id = LOWORD(wp);
		if (id == ID_SEARCH && HIWORD(wp) == EN_CHANGE) {
			wchar_t buf[256] = {};
			GetWindowTextW(wnd.search, buf, int(std::size(buf)));
			wnd.filter = buf;
			applyFilter();
			return 0;
		}
		if (id == ID_PRESENT_ONLY) {
			wnd.presentOnly = Button_GetCheck(wnd.present) == BST_CHECKED;
			applyFilter();
			return 0;
		}
		if (id == ID_REFRESH) {
			if (dirtyCount() > 0
				&& MessageBoxW(hwnd,
					L"Discard pending changes and re-read from registry?",
					L"fsmsi", MB_ICONQUESTION | MB_OKCANCEL) != IDOK)
				return 0;
			startEnumerate();
			return 0;
		}
		if (id == ID_EDIT) { editSelected(); return 0; }
		if (id == ID_REVERT) { revertPending(); return 0; }
		if (id == ID_APPLY) { startApply(); return 0; }
		break;
	}

	case WM_CLOSE:
		if (dirtyCount() > 0
			&& MessageBoxW(hwnd,
				L"There are changes that have not been written. Close anyway?",
				L"fsmsi", MB_ICONQUESTION | MB_OKCANCEL | MB_DEFBUTTON2) != IDOK)
			return 0;
		DestroyWindow(hwnd);
		return 0;

	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;

	default:
		break;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int show)
{
	INITCOMMONCONTROLSEX icc{};
	icc.dwSize = sizeof(icc);
	icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
	InitCommonControlsEx(&icc);

	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = wndProc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
	wc.lpszClassName = kClassName;
	if (!RegisterClassExW(&wc))
		return 1;

	HWND hwnd = CreateWindowExW(
		0, kClassName, L"fsmsi - PCI interrupt utility",
		WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1180, 620,
		nullptr, nullptr, inst, nullptr);
	if (!hwnd)
		return 1;

	ShowWindow(hwnd, show);
	UpdateWindow(hwnd);

	MSG msg{};
	while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
		if (IsDialogMessageW(hwnd, &msg))
			continue;
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}
	return int(msg.wParam);
}
