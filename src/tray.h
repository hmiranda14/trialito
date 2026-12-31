// The driver's side of the icon next to the Windows clock.
//
// Windows lists an icon under the program that adds it, so the permanent one belongs
// to Trialito.exe (tools/configure.cpp). This one stands in for it inside the DAW when
// Trialito.exe is not running, and carries out what Trialito.exe asks for.
//
// Everything runs on the thread that opened the driver, the only one allowed to
// touch the devices' settings windows. The icon is added by a posted message, so
// it never appears in a program that would not answer to clicks.
#pragma once
#include <windows.h>
#include <shellapi.h>

#include <string>

namespace dad {

class DualDriver;

// Window classes and message that Trialito.exe and the driver use to find each other.
// Tests, which have settings of their own, get other names and never meet the real ones.
std::wstring driverWindowClass();
std::wstring appWindowClass();
constexpr UINT kOpenMessage = WM_APP + 3;               // wParam: one of the two below
constexpr UINT_PTR kSettingsItem = 1, kDeviceItem = 10;  // kDeviceItem + device number

HICON loadTrayIcon();
std::wstring menuText(const std::wstring& text);  // so that & is not taken as an underline

class TrayIcon {
public:
    TrayIcon() = default;
    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;
    ~TrayIcon() { hide(); }

    void show(DualDriver* driver);
    void hide();

private:
    static LRESULT CALLBACK proc(HWND h, UINT message, WPARAM w, LPARAM l);
    NOTIFYICONDATAW data(UINT flags) const;
    void add();
    void remove();
    void refresh();
    void open(UINT_PTR item);
    std::wstring tipText() const;
    void menu(int x, int y);

    DualDriver* driver_ = nullptr;
    HWND window_ = nullptr;
    HICON icon_ = nullptr;
    std::wstring tip_;
    bool added_ = false;
};

}  // namespace dad
