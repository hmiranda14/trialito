// Settings window, opened from the DAW's "Control Panel" button or the Start menu.
#define ISOLATION_AWARE_ENABLED 1
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>

#include "driver.h"

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace dad {
namespace {

constexpr wchar_t kTitle[] = L"Trialito - ASIO\u00AE 3 Audio Devices";
constexpr int kIconResource = 1;  // see version.rc
constexpr UINT kChangeLanguage = WM_APP + 1;

enum Id { kDevice = 100, kInputs = 110, kOutputs = 120, kSettings = 130, kClock = 140, kMargin, kAlign, kStatus, kLanguage };

struct Panel {
    HWND window = nullptr, owner = nullptr;
    DualDriver* driver = nullptr;
    std::vector<InstalledDriver> drivers;
    Config config;
    HFONT font = nullptr, bold = nullptr;
    int dpi = 96;
    bool saved = false, done = false, disabledOwner = false;

    int px(int v) const { return MulDiv(v, dpi, 96); }
    HWND item(int id) const { return GetDlgItem(window, id); }

    HWND add(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = -1, bool strong = false) const {
        const HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), window,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), reinterpret_cast<HINSTANCE>(&__ImageBase), nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(strong ? bold : font), TRUE);
        return c;
    }

    static std::wstring deviceLabel(int i) { return tr(L"Device ", L"Equipo ") + std::to_wstring(i + 1); }

    void build() {
        const DWORD combo = CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, check = BS_AUTOCHECKBOX | WS_TABSTOP, button = BS_PUSHBUTTON | WS_TABSTOP;
        for (int i = 0; i < kDevices; ++i) {
            const int y = 16 + i * 92;
            add(L"STATIC", deviceLabel(i).c_str(), 0, 20, y, 200, 20, -1, true);
            const HWND list = add(L"COMBOBOX", L"", combo, 20, y + 24, 330, 300, kDevice + i);
            ComboBox_AddString(list, tr(L"(none)", L"(ninguno)"));
            for (const auto& d : drivers) ComboBox_AddString(list, d.name.c_str());
            add(L"BUTTON", tr(L"Device settings…", L"Ajustes del equipo…"), button, 360, y + 23, 140, 27, kSettings + i);
            add(L"BUTTON", tr(L"Use its inputs (record)", L"Usar sus entradas (grabar)"), check, 20, y + 56, 210, 22, kInputs + i);
            add(L"BUTTON", tr(L"Use its outputs (listen)", L"Usar sus salidas (escuchar)"), check, 240, y + 56, 230, 22, kOutputs + i);
        }

        add(L"STATIC", tr(L"Main clock", L"Reloj principal"), 0, 20, 300, 130, 20);
        const HWND clock = add(L"COMBOBOX", L"", combo, 160, 296, 340, 200, kClock);
        ComboBox_AddString(clock, tr(L"Automatic: the first that records", L"Automático: el primero que graba"));
        for (int i = 0; i < kDevices; ++i) ComboBox_AddString(clock, deviceLabel(i).c_str());
        add(L"STATIC", tr(L"Safety margin", L"Margen de seguridad"), 0, 20, 332, 135, 20);
        const HWND margin = add(L"COMBOBOX", L"", combo, 160, 328, 340, 200, kMargin);
        for (const wchar_t* t : {tr(L"Low: less latency, more demanding", L"Mínimo: menos latencia, más exigente"), tr(L"Balanced (recommended)", L"Equilibrado (recomendado)"), tr(L"High: for very heavy projects", L"Alto: para proyectos muy cargados")}) ComboBox_AddString(margin, t);
        add(L"BUTTON", tr(L"Align the devices when they record or play together", L"Alinear los equipos cuando se graben o suenen a la vez"), check, 20, 362, 480, 22, kAlign);

        add(L"STATIC", tr(L"Status", L"Estado"), 0, 20, 396, 200, 20, -1, true);
        add(L"STATIC", L"", SS_NOPREFIX, 20, 418, 480, 116, kStatus);
        add(L"BUTTON", tr(L"Save", L"Guardar"), BS_DEFPUSHBUTTON | WS_TABSTOP, 290, 548, 100, 30, IDOK);
        add(L"BUTTON", tr(L"Cancel", L"Cancelar"), button, 400, 548, 100, 30, IDCANCEL);
        add(L"STATIC", tr(L"ASIO is a registered trademark of Steinberg Media Technologies GmbH.", L"ASIO es una marca registrada de Steinberg Media Technologies GmbH."),
            SS_NOPREFIX, 20, 540, 255, 46);
        const HWND language = add(L"COMBOBOX", L"", combo, 400, 8, 100, 200, kLanguage);
        for (const wchar_t* t : {L"English", L"Español"}) ComboBox_AddString(language, t);
        ComboBox_SetCurSel(language, isSpanish() ? 1 : 0);
        show(config);
        refreshStatus();
        SetTimer(window, 1, 500, nullptr);
    }

    void changeLanguage() {
        if (!saveLanguage(ComboBox_GetCurSel(item(kLanguage)) == 1)) return warn(tr(L"The settings could not be saved.", L"No se pudo guardar la configuración."));
        const Config edited = collect();
        while (const HWND child = GetWindow(window, GW_CHILD)) DestroyWindow(child);
        build();
        show(edited);
        SetFocus(item(kLanguage));
        InvalidateRect(window, nullptr, TRUE);
    }

    void show(const Config& c) const {
        for (int i = 0; i < kDevices; ++i) {
            int selected = 0;
            for (size_t k = 0; k < drivers.size(); ++k)
                if (c.device[i].isSet() && IsEqualCLSID(drivers[k].clsid, c.device[i].clsid)) selected = static_cast<int>(k) + 1;
            ComboBox_SetCurSel(item(kDevice + i), selected);
            Button_SetCheck(item(kInputs + i), c.device[i].useInputs);
            Button_SetCheck(item(kOutputs + i), c.device[i].useOutputs);
        }
        ComboBox_SetCurSel(item(kClock), c.clockDevice + 1);
        ComboBox_SetCurSel(item(kMargin), static_cast<int>(c.margin));
        Button_SetCheck(item(kAlign), c.align);
    }

    Config collect() const {
        Config c;
        for (int i = 0; i < kDevices; ++i) {
            const int k = ComboBox_GetCurSel(item(kDevice + i)) - 1;
            if (k < 0) continue;
            c.device[i] = {drivers[k].name, drivers[k].clsid, Button_GetCheck(item(kInputs + i)) == BST_CHECKED, Button_GetCheck(item(kOutputs + i)) == BST_CHECKED};
        }
        c.clockDevice = ComboBox_GetCurSel(item(kClock)) - 1;
        c.margin = static_cast<Margin>(ComboBox_GetCurSel(item(kMargin)));
        c.align = Button_GetCheck(item(kAlign)) == BST_CHECKED;
        return c;
    }

    void warn(const wchar_t* text) const { MessageBoxW(window, text, kTitle, MB_OK | MB_ICONWARNING); }

    void save() {
        const Config c = collect();
        bool plays = false;
        for (int i = 0; i < kDevices; ++i) {
            plays |= c.device[i].isSet() && c.device[i].useOutputs;
            for (int k = 0; k < i; ++k)
                if (c.device[i].isSet() && c.device[k].isSet() && IsEqualCLSID(c.device[i].clsid, c.device[k].clsid)) return warn(tr(L"Choose different devices.", L"Elige equipos distintos."));
        }
        if (!plays)
            return warn(tr(L"Select the outputs of at least one device. DAWs may reject a device without outputs.", L"Marca las salidas de al menos un equipo. Algunos DAW no aceptan un dispositivo sin salidas."));
        if (!saveConfig(c)) return warn(tr(L"The settings could not be saved.", L"No se pudo guardar la configuración."));
        saved = true;
        close();
    }

    void openSettings(int i) const {
        const int k = ComboBox_GetCurSel(item(kDevice + i)) - 1;
        if (k < 0) return;
        if (driver && driver->openDevicePanel(drivers[k].clsid)) return;
        SubDevice device;
        std::string error;
        if (device.open(drivers[k].clsid, window, error)) device.asio()->controlPanel();
        else warn(tr(L"That device does not respond. Check that it is on and connected.", L"Ese equipo no responde. Comprueba que esté encendido y conectado."));
    }

    void refreshStatus() const {
        wchar_t text[768];
        wcscpy_s(text, tr(L"Open Trialito in your DAW to see latency and sync here.", L"Abre Trialito en tu DAW para ver aquí la latencia y la sincronización."));
        if (driver) {
            const DriverStatus s = driver->status();
            std::wstring missing;
            for (int i = 0; i < kDevices; ++i)
                if (config.device[i].isSet() && (config.device[i].useInputs || config.device[i].useOutputs) && !s.present[i]) missing += tr(L"Not connected: ", L"No conectado: ") + config.device[i].name + L". ";
            if (s.silent) {
                wcscpy_s(text, tr(L"No device is connected: your DAW runs in silence until one returns.", L"No hay ningún equipo conectado: tu DAW sigue en silencio hasta que vuelva uno."));
            } else if (s.master >= 0 && s.buffer[s.master] > 0) {
                wchar_t sync[160] = L"";
                if (s.hasBridge)
                    swprintf_s(sync, tr(L"\n%s. Dropouts: %d", L"\n%s. Cortes: %d"), s.locked ? tr(L"In sync", L"Sincronizado") : s.running ? tr(L"Synchronizing", L"Sincronizando") : tr(L"Stopped", L"Detenido"), s.glitches);
                swprintf_s(text, tr(L"Input latency %.1f ms, output latency %.1f ms\nClock: %s, %.0f Hz, %d samples%s", L"Latencia de entrada %.1f ms, de salida %.1f ms\nReloj: %s, %.0f Hz, %d muestras%s"), s.inputMs, s.outputMs,
                           config.device[s.master].name.c_str(), s.rate[s.master], s.buffer[s.master], sync);
                for (int i = 0; i < kDevices; ++i) {
                    if (i == s.master || s.buffer[i] == 0) continue;
                    wchar_t line[128];
                    swprintf_s(line, tr(L"\n%.40s: %.0f Hz, clock difference %.1f ppm", L"\n%.40s: %.0f Hz, diferencia de reloj %.1f ppm"), config.device[i].name.c_str(), s.rate[i], s.driftPpm[i]);
                    wcsncat_s(text, line, _TRUNCATE);
                }
            }
            if (!missing.empty()) wcsncat_s(text, (L"\n" + missing).c_str(), _TRUNCATE);
        }
        wchar_t old[768];
        GetWindowTextW(item(kStatus), old, 768);
        if (wcscmp(old, text) != 0) SetWindowTextW(item(kStatus), text);
    }

    void close() {
        if (disabledOwner) EnableWindow(owner, TRUE);  // before destroying, so focus returns to it
        DestroyWindow(window);
    }

    void command(int id) {
        if (id == IDOK) save();
        else if (id == IDCANCEL) close();
        else if (id >= kSettings && id < kSettings + kDevices) openSettings(id - kSettings);
    }

    static LRESULT CALLBACK proc(HWND h, UINT message, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<Panel*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Panel*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            self->window = h;
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self) switch (message) {
            case WM_COMMAND:
                if (LOWORD(w) == kLanguage && HIWORD(w) == CBN_SELCHANGE) PostMessageW(h, kChangeLanguage, 0, 0);  // the list must close first
                else if (HIWORD(w) == BN_CLICKED) self->command(LOWORD(w));
                return 0;
            case kChangeLanguage: self->changeLanguage(); return 0;
            case WM_TIMER: self->refreshStatus(); return 0;
            case WM_CLOSE: self->close(); return 0;
            case WM_CTLCOLORSTATIC: SetBkMode(reinterpret_cast<HDC>(w), TRANSPARENT); return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
            case WM_DESTROY: self->done = true; return 0;
        }
        return DefWindowProcW(h, message, w, l);
    }
};

}  // namespace

bool showPanel(HWND owner, DualDriver* driver) {
    static bool open = false;
    static HWND current = nullptr;
    if (open) {  // asked again, for example from the tray icon
        if (current) SetForegroundWindow(current);
        return false;
    }
    open = true;
    Panel p;
    p.driver = driver;
    p.drivers = listInstalledDrivers();
    loadConfig(p.config);
    loadLanguage();
    p.owner = owner && IsWindow(owner) ? GetAncestor(owner, GA_ROOT) : nullptr;
    // The DAW is showing a dialog of its own: go on top of that one instead.
    if (p.owner && !IsWindowEnabled(p.owner)) p.owner = GetLastActivePopup(p.owner);
    // Windows hides whatever a minimized or hidden window owns.
    const HWND parent = p.owner && IsWindowVisible(p.owner) && !IsIconic(p.owner) ? p.owner : nullptr;
    p.dpi = p.owner ? GetDpiForWindow(p.owner) : GetDpiForSystem();

    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, p.dpi);
    p.font = CreateFontIndirectW(&metrics.lfMessageFont);
    metrics.lfMessageFont.lfWeight = FW_SEMIBOLD;
    p.bold = CreateFontIndirectW(&metrics.lfMessageFont);

    const auto instance = reinterpret_cast<HINSTANCE>(&__ImageBase);
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = Panel::proc;
    cls.hInstance = instance;
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(kIconResource));
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    cls.lpszClassName = L"TrialitoPanel";
    RegisterClassExW(&cls);

    RECT r{0, 0, p.px(520), p.px(594)};
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;  // else the background can erase the controls
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, p.dpi);
    RECT at{};
    if (parent) GetWindowRect(parent, &at);
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &at, 0);
    const int w = r.right - r.left, h = r.bottom - r.top;
    // Without a parent it must stay above the DAW, which is disabled meanwhile.
    const HWND window = CreateWindowExW(p.owner && !parent ? WS_EX_TOPMOST : 0, cls.lpszClassName, kTitle, style, at.left + (at.right - at.left - w) / 2,
                                        at.top + (at.bottom - at.top - h) / 2, w, h, parent, nullptr, instance, &p);
    if (window) {
        current = window;
        p.build();
        if (p.owner && IsWindowEnabled(p.owner)) {
            EnableWindow(p.owner, FALSE);
            p.disabledOwner = true;
        }
        ShowWindow(window, SW_SHOW);
        SetForegroundWindow(window);
        MSG m;
        while (!p.done) {
            const BOOL got = GetMessageW(&m, nullptr, 0, 0);
            if (got <= 0) {
                if (got == 0) PostQuitMessage(static_cast<int>(m.wParam));
                break;
            }
            if (!IsDialogMessageW(window, &m)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
        if (!p.done) DestroyWindow(window);
    }
    DeleteObject(p.font);
    DeleteObject(p.bold);
    UnregisterClassW(cls.lpszClassName, instance);
    current = nullptr;
    open = false;
    return p.saved;
}

}  // namespace dad
