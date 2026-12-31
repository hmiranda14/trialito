// Trialito.exe: the settings window without a DAW, and the permanent icon next to the
// Windows clock. "/startup" only shows the icon; without it the settings open as well.
#include "driver.h"

using namespace dad;

namespace {

constexpr UINT kNotify = WM_APP + 2;
constexpr UINT_PTR kStartupItem = 2, kQuitItem = 3;
constexpr UINT kRefreshMilliseconds = 2000;
const UINT kTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

HWND g_window = nullptr;
HICON g_icon = nullptr;
bool g_added = false;
std::wstring g_tip;

// The driver's own window, when a DAW has it open.
HWND daw() { return FindWindowW(driverWindowClass().c_str(), nullptr); }

// Hands the request to another window of ours, with the right to come to the front.
bool forward(HWND window, UINT_PTR item) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    AllowSetForegroundWindow(process);
    return PostMessageW(window, kOpenMessage, item, 0) != FALSE;
}

void openDevice(const DeviceConfig& device) {
    static bool open = false;
    if (open) return;
    open = true;
    SubDevice d;
    std::string error;
    if (d.open(device.clsid, g_window, error)) d.asio()->controlPanel();
    else MessageBoxW(nullptr, tr(L"That device does not respond. Check that it is on and connected.", L"Ese equipo no responde. Comprueba que esté encendido y conectado."),
                     L"Trialito", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
    open = false;
}

void open(UINT_PTR item) {
    // The DAW holds the devices: its copy of the driver has to open the windows.
    if (const HWND driver = daw(); driver && forward(driver, item)) return;
    if (item == kSettingsItem) {
        showPanel(nullptr, nullptr);
        return;
    }
    Config c;
    if (loadConfig(c) && item >= kDeviceItem && item < kDeviceItem + kDevices) openDevice(c.device[item - kDeviceItem]);
}

void refreshIcon() {
    wchar_t text[128] = L"";
    if (const HWND driver = daw()) GetWindowTextW(driver, text, 128);
    if (!text[0]) wcscpy_s(text, tr(L"Trialito\nNo DAW is using it now", L"Trialito\nNingún DAW lo está usando ahora"));
    const bool changed = g_tip != text;
    if (g_added && !changed) return;
    g_tip = text;
    NOTIFYICONDATAW d{};
    d.cbSize = sizeof(d);
    d.hWnd = g_window;
    d.uID = 1;
    d.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    d.uCallbackMessage = kNotify;
    d.hIcon = g_icon;
    wcsncpy_s(d.szTip, text, _TRUNCATE);
    if (g_added) {
        Shell_NotifyIconW(NIM_MODIFY, &d);
        return;
    }
    g_added = Shell_NotifyIconW(NIM_ADD, &d) != FALSE;  // the timer tries again
    d.uVersion = NOTIFYICON_VERSION_4;
    if (g_added) Shell_NotifyIconW(NIM_SETVERSION, &d);
}

void removeIcon() {
    NOTIFYICONDATAW d{};
    d.cbSize = sizeof(d);
    d.hWnd = g_window;
    d.uID = 1;
    if (g_added) Shell_NotifyIconW(NIM_DELETE, &d);
    g_added = false;
}

void menu(int x, int y) {
    loadLanguage();
    Config c;
    loadConfig(c);
    const HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, kSettingsItem, tr(L"Trialito settings…", L"Ajustes de Trialito…"));
    SetMenuDefaultItem(m, static_cast<UINT>(kSettingsItem), FALSE);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    for (int i = 0; i < kDevices; ++i)
        if (c.device[i].isSet()) AppendMenuW(m, MF_STRING, kDeviceItem + i, (tr(L"Settings of ", L"Ajustes de ") + menuText(c.device[i].name) + L"…").c_str());
    if (c.device[0].isSet() || c.device[1].isSet() || c.device[2].isSet()) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (startsWithWindows() ? MF_CHECKED : 0), kStartupItem, tr(L"Show this icon when Windows starts", L"Mostrar este icono al iniciar Windows"));
    AppendMenuW(m, MF_STRING, kQuitItem, tr(L"Close Trialito", L"Cerrar Trialito"));
    SetForegroundWindow(g_window);  // else the menu stays when clicking elsewhere
    const UINT_PTR choice = static_cast<UINT_PTR>(TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, x, y, g_window, nullptr));
    PostMessageW(g_window, WM_NULL, 0, 0);  // documented workaround: else the next menu may close at once
    DestroyMenu(m);
    if (choice == kStartupItem) saveStartsWithWindows(!startsWithWindows());
    else if (choice == kQuitItem) DestroyWindow(g_window);
    else if (choice != 0) open(choice);
}

LRESULT CALLBACK proc(HWND h, UINT message, WPARAM w, LPARAM l) {
    if (message == kTaskbarCreated) {
        removeIcon();
        refreshIcon();
        return 0;
    }
    switch (message) {
        case WM_TIMER: refreshIcon(); return 0;
        case kOpenMessage: open(w); return 0;
        case kNotify:
            if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT) open(kSettingsItem);
            else if (LOWORD(l) == WM_CONTEXTMENU) menu(static_cast<short>(LOWORD(w)), static_cast<short>(HIWORD(w)));
            return 0;
        case WM_DESTROY:
            removeIcon();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, message, w, l);
}

// Another Trialito.exe is already there, perhaps still starting.
void askRunningOne() {
    for (int i = 0; i < 50; ++i) {
        if (const HWND other = FindWindowW(appWindowClass().c_str(), nullptr)) {
            forward(other, kSettingsItem);
            return;
        }
        Sleep(100);
    }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int) {
    const bool startup = wcsstr(arguments, L"/startup") != nullptr;
    if (startup && !startsWithWindows()) return 0;
    const std::wstring name = appWindowClass();
    CreateMutexW(nullptr, FALSE, (L"Local\\" + name).c_str());  // held until the process ends
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!startup) askRunningOne();
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    loadLanguage();
    g_icon = loadTrayIcon();
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = proc;
    cls.hInstance = instance;
    cls.lpszClassName = name.c_str();
    RegisterClassExW(&cls);
    // Hidden but top level: message-only windows are not told when Explorer restarts.
    g_window = CreateWindowExW(WS_EX_TOOLWINDOW, name.c_str(), L"Trialito", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (!g_window) return 1;
    // Either side may be running as administrator.
    for (const UINT message : {kTaskbarCreated, kOpenMessage}) ChangeWindowMessageFilterEx(g_window, message, MSGFLT_ALLOW, nullptr);
    refreshIcon();
    SetTimer(g_window, 1, kRefreshMilliseconds, nullptr);
    if (!startup) PostMessageW(g_window, kOpenMessage, kSettingsItem, 0);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (g_icon) DestroyIcon(g_icon);
    CoUninitialize();
    return 0;
}
