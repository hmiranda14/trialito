// End to end: real DLL, simulated devices with different crystals, in real time.
// Checks that the latency told to the DAW equals the latency that really happens.
#include <algorithm>
#include <mutex>
#include "check.h"
#include "config.h"
#include "driver.h"
#include "fake_device.h"
#include "host.h"
#include "loopback.h"
#include "tray.h"
#include <shellapi.h>
using namespace dad;

static void pump(double seconds) {
    const double until = nowSeconds() + seconds;
    for (MSG m; nowSeconds() < until; Sleep(5)) while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
}
static HWND ownWindow(const wchar_t* cls) {
    for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, cls, nullptr)) != nullptr;) {
        DWORD process = 0; GetWindowThreadProcessId(h, &process);
        if (process == GetCurrentProcessId()) return h;
    }
    return nullptr;
}
static bool iconShown(HWND h) {
    NOTIFYICONIDENTIFIER id{}; id.cbSize = sizeof(id); id.hWnd = h; id.uID = 1;
    RECT r; return h && SUCCEEDED(Shell_NotifyIconGetRect(&id, &r));
}

static const CLSID kA{0xd0a10001, 0, 0, {1, 2, 3, 4, 5, 6, 7, 8}}, kB{0xd0a10002, 0, 0, {1, 2, 3, 4, 5, 6, 7, 8}}, kC{0xd0a10003, 0, 0, {1, 2, 3, 4, 5, 6, 7, 8}};
static std::wstring g_dll;

static double pulse(double t) {  // short bell every 0.25 s
    if (t < 0) return 0;
    const double x = (t - std::round(t / 0.25) * 0.25) / 0.0002;
    return 0.8 * std::exp(-x * x);
}
struct Capture {
    std::mutex m; std::vector<std::pair<double, double>> data;
    void add(double t, double v) { std::lock_guard l(m); data.push_back({t, v}); }
    // Mean pulse delay after `from` seconds, and its spread.
    bool measure(double from, double& delay, double& spread, int& pulses) {
        std::lock_guard l(m);
        double lo = 1e9, hi = -1e9, sum = 0; pulses = 0;
        for (double c = std::ceil(from / 0.25) * 0.25; !data.empty() && c + 0.2 < data.back().first; c += 0.25) {
            double w = 0, wt = 0;
            for (auto& [t, v] : data) if (t > c && t < c + 0.2 && v > 0.01) { w += v; wt += v * (t - c); }
            if (w < 1) return false;
            const double d = wt / w; sum += d; ++pulses; lo = std::min(lo, d); hi = std::max(hi, d);
        }
        if (!pulses) return false;
        delay = sum / pulses; spread = hi - lo; return true;
    }
};
static Config makeTriple(int clock, bool aIn, bool aOut, bool bIn, bool bOut, bool cIn, bool cOut, bool align = true) {
    Config c; c.device[0] = {L"Fake A", kA, aIn, aOut}; c.device[1] = {L"Fake B", kB, bIn, bOut}; c.device[2] = {L"Fake C", kC, cIn, cOut};
    c.clockDevice = clock; c.align = align; return c;
}
static Config makeConfig(bool aIn, bool aOut, bool bIn, bool bOut, Margin m = Margin::Balanced) {
    Config c; c.device[0] = {L"Fake A", kA, aIn, aOut}; c.device[1] = {L"Fake B", kB, bIn, bOut}; c.margin = m; return c;
}

struct Scenario { const char* name; Config cfg; int frames; double load; bool async; int from, to; double seconds; };

static FakeDevice* g_c = nullptr;  // the third device

static void scenario(FakeDevice& a, FakeDevice& b, const Scenario& s) {
    printf("\n%s (block %d, load %.0f%%%s)\n", s.name, s.frames, s.load * 100, s.async ? ", async host" : "");
    saveConfig(s.cfg);
    Host h; std::string error;
    if (!h.open(g_dll.c_str(), error)) { CHECK(false, "  open: %s", error.c_str()); h.close(); return; }
    Host::from = s.from; Host::to = s.to; Host::load = s.load; Host::async = s.async;
    Capture cap; cap.data.reserve(static_cast<size_t>(s.seconds * 48000 * 1.1));
    FakeDevice* const all[kDevices] = {&a, &b, g_c};
    // The device that owns the n-th channel the DAW sees.
    const auto owner = [&](int channel, bool input) {
        for (int d = 0; d < kDevices; ++d) {
            const int own = !(input ? s.cfg.device[d].useInputs : s.cfg.device[d].useOutputs) ? 0 : input ? all[d]->cfg.inputs : all[d]->cfg.outputs;
            if (channel < own) return all[d];
            channel -= own;
        }
        return all[0];
    };
    const double epoch = nowSeconds();
    for (auto* d : all) { d->epoch = epoch; d->source = [](double) { return 0.0; }; d->sink = [](double, double) {}; }
    owner(s.from, true)->source = pulse;
    owner(s.to, false)->sink = [&](double t, double v) { cap.add(t, v); };
    if (!h.start(s.frames)) { CHECK(false, "  start"); h.close(); return; }
    ASIOInt32 li = 0, lo = 0; h.asio->getLatencies(&li, &lo);
    { int seen = 0; const auto* drv = static_cast<DualDriver*>(h.asio); const double begin = nowSeconds();
      while (nowSeconds() - begin < s.seconds) { Sleep(20); const int g = drv->status().glitches; if (g != seen) { printf("      %.2f s: dropouts %d -> %d\n", nowSeconds() - begin, seen, g); seen = g; } } }
    const DriverStatus state = static_cast<DualDriver*>(h.asio)->status();
    h.stop();
    const double reported = (li + lo) / h.rate;
    double delay = 0, spread = 0; int pulses = 0;
    const bool ok = cap.measure(2, delay, spread, pulses);
    CHECK(ok, "  every pulse arrives (%d pulses)", pulses);
    CHECK(ok && std::fabs(delay - reported) < 0.0002, "  round trip measured %.3f ms, reported %.3f ms", delay * 1000, reported * 1000);
    CHECK(ok && spread < 0.0003, "  spread %.1f us", spread * 1e6);
    CHECK(state.locked && state.glitches == 0, "  in sync, %d dropouts", state.glitches);
    CHECK(Host::resets == 0, "  no reset requests");
    h.close();
    for (auto* d : all) { d->source = [](double) { return 0.0; }; d->sink = [](double, double) {}; }
}

// The meter for real cables must agree with the simulation, and must notice a delay nobody reported.
static void meter(FakeDevice& a, FakeDevice& b, double cable, double saved) {
    printf("\nRound trip meter, cable adds %.1f ms, %.1f ms already known\n", cable * 1000, saved * 1000);
    saveHiddenLatency(kA, kB, 48000, 128, saved);
    saveConfig(makeConfig(true, false, false, true));
    Host h; std::string error; Host::async = true; Host::load = 0.1;
    if (!h.open(g_dll.c_str(), error)) { CHECK(false, "  open: %s", error.c_str()); h.close(); return; }
    std::mutex m; std::vector<std::pair<double, double>> wire;
    a.epoch = b.epoch = nowSeconds();
    a.sink = [](double, double) {}; b.source = [](double) { return 0.0; };
    b.sink = [&](double t, double v) { std::lock_guard l(m); wire.push_back({t, v}); };
    a.source = [&](double t) {
        std::lock_guard l(m); t -= cable;
        const auto next = std::lower_bound(wire.begin(), wire.end(), std::pair{t, -2.0});
        if (next == wire.begin() || next == wire.end()) return 0.0;
        const auto& [t0, v0] = *(next - 1); const auto& [t1, v1] = *next;
        return v0 + (v1 - v0) * (t - t0) / (t1 - t0);
    };
    Loopback loop; loop.prepare(h, 0, 8, -20);
    const bool started = h.start(128);
    CHECK(started, "  start");
    ASIOInt32 li = 0, lo = 0; h.asio->getLatencies(&li, &lo);
    Sleep(8500); h.stop(); Host::custom = nullptr; Host::async = false;
    a.source = [](double) { return 0.0; }; b.sink = [](double, double) {};
    const auto r = loop.analyse(3);
    CHECK(r.sent == 5 && r.hits.size() == 5 && r.input == 0, "  finds every sweep (%zu of %d, input %d)", r.hits.size(), r.sent, r.input + 1);
    for (const auto& hit : r.hits) {
        const double extra = (hit.delay - li - lo) / h.rate;
        CHECK(std::fabs(extra - cable + saved) < 0.0002, "  extra delay %.3f ms, match %.2f", extra * 1000, hit.match);
    }
    h.close();
    saveHiddenLatency(kA, kB, 48000, 128, 0);
}

int wmain(int argc, wchar_t** argv) {
    g_dll = argc > 1 ? argv[1] : L"TrialitoDriver.dll";
    wchar_t temp[MAX_PATH]; GetTempPathW(MAX_PATH, temp);
    const std::wstring dir = std::wstring(temp) + L"dad_test_" + std::to_wstring(GetCurrentProcessId());
    SetEnvironmentVariableW(L"TRIALITO_CONFIG_DIR", dir.c_str());
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    FakeDevice a({kA, "Fake A", 48000, 35, 8, 8, 90, 200, {48000}}), b({kB, "Fake B", 44100, -40, 2, 4, 60, 70, {44100, 48000}});
    // Like a guitar processor: 8 in, 8 out, a third crystal.
    FakeDevice c({kC, "Fake C", 48000, 12, 8, 8, 140, 110, {48000}});
    g_c = &c;
    const int soak = argc > 3 ? _wtoi(argv[3]) : 60;  // seconds
    const int which = argc > 2 ? _wtoi(argv[2]) : 0;  // 0 = all
    const auto on = [&](int n) { return which == 0 || which == n; };
    if (on(1)) scenario(a, b, {"Record A, listen on B", makeConfig(true, false, false, true), 128, 0.3, false, 0, 0, 7});
    if (on(2)) scenario(a, b, {"Record B, listen on A", makeConfig(false, true, true, false), 128, 0.3, false, 0, 0, 7});
    if (on(3)) scenario(a, b, {"Low margin, small block", makeConfig(true, false, false, true, Margin::Low), 64, 0.1, false, 0, 0, 7});
    if (on(4)) scenario(a, b, {"Safe margin, heavy load", makeConfig(true, false, false, true, Margin::Safe), 256, 0.9, false, 0, 0, 7});
    if (on(5)) scenario(a, b, {"Everything on: A in -> A out, aligned", makeConfig(true, true, true, true), 128, 0.2, false, 0, 0, 7});
    if (on(6)) scenario(a, b, {"Everything on: B in -> B out, aligned", makeConfig(true, true, true, true), 128, 0.2, false, 8, 8, 7});
    if (on(7)) scenario(a, b, {"Everything on: A in -> B out", makeConfig(true, true, true, true), 128, 0.2, false, 0, 8, 7});
    if (on(8)) scenario(a, b, {"Host that finishes on another thread", makeConfig(true, false, false, true), 128, 0.3, true, 0, 0, 7});
    if (on(12)) { meter(a, b, 0, 0); meter(a, b, 0.001, 0); meter(a, b, 0.001, 0.001); }
    // Three devices. A leads, as an interface with the speakers would.
    const Config full = makeTriple(0, true, true, true, true, true, true);
    // DAW inputs: A 0-7, B 8-9, C 10-17. Outputs: A 0-7, B 8-11, C 12-19.
    if (on(20)) scenario(a, b, {"Three devices: A in -> A out", full, 128, 0.2, false, 0, 0, 7});
    if (on(21)) scenario(a, b, {"Three devices: B in -> A out", full, 128, 0.2, false, 8, 0, 7});
    if (on(22)) scenario(a, b, {"Three devices: C in -> A out", full, 128, 0.2, false, 10, 0, 7});
    if (on(23)) scenario(a, b, {"Three devices: A in -> C out (reamping)", full, 128, 0.2, false, 0, 12, 7});
    if (on(24)) scenario(a, b, {"Three devices: C in -> B out", full, 128, 0.2, false, 10, 8, 7});
    if (on(25)) scenario(a, b, {"Three devices: B leads the clock, C in -> A out", makeTriple(1, true, true, true, true, true, true), 128, 0.2, false, 10, 0, 7});
    if (on(26)) scenario(a, b, {"Three devices: only B and C record, A plays", makeTriple(0, false, true, true, false, true, false), 256, 0.5, false, 2, 0, 7});
    // The simulated main device takes its output as soon as the callback returns, so with such a host
    // only the joined devices can be measured.
    if (on(27)) scenario(a, b, {"Three devices, host that finishes on another thread", full, 256, 0.5, true, 10, 8, 7});
    if (on(28)) scenario(a, b, {"Three devices for a long time", full, 256, 0.4, true, 10, 12, static_cast<double>(soak)});
    if (on(29)) {
        printf("\nThree devices: every channel comes from its own device\n");
        saveConfig(full);
        Host h; std::string e; Host::async = false; Host::load = 0; Host::from = -1;
        CHECK(h.open(g_dll.c_str(), e) && h.in == 18 && h.out == 20, "  %d in, %d out", h.in, h.out);
        a.source = [](double) { return 0.2; }; b.source = [](double) { return 0.4; }; c.source = [](double) { return 0.6; };
        CHECK(h.start(128), "  start"); Sleep(1500);
        std::fill(h.peak.begin(), h.peak.end(), 0.f); Sleep(500);
        bool right = true, named = true;
        for (int i = 0; i < 18; ++i) {
            const int d = i < 8 ? 0 : i < 10 ? 1 : 2;
            right &= std::fabs(h.peak[i] - 0.2 * (d + 1)) < 0.01;
            named &= h.channels[i].name[0] == '1' + d;
        }
        CHECK(right, "  the levels match (%.2f %.2f %.2f)", h.peak[0], h.peak[8], h.peak[10]);
        CHECK(named, "  the names start with the device number (%s, %s)", h.channels[8].name, h.channels[10].name);
        // The third one is unplugged while recording with the other two.
        c.frozen = true; Sleep(1000); std::fill(h.peak.begin(), h.peak.end(), 0.f);
        const int before = Host::callbacks; Sleep(2500);
        CHECK(Host::callbacks - before > 800, "  the DAW keeps running when C dies (%d callbacks)", Host::callbacks - before);
        CHECK(std::fabs(h.peak[0] - 0.2) < 0.01 && std::fabs(h.peak[8] - 0.4) < 0.01 && h.peak[10] < 0.01, "  A and B are still heard, C is silent (%.2f %.2f %.2f)", h.peak[0], h.peak[8], h.peak[10]);
        CHECK(Host::resets == 1, "  asks the DAW to reload once (%d)", Host::resets.load());
        c.frozen = false; h.stop(); h.close();
        // Each one missing in turn: the channels must not move.
        for (FakeDevice* off : {&a, &b, &c}) {
            off->connected = false;
            Host g; const bool opened = g.open(g_dll.c_str(), e);
            CHECK(opened && g.in == 18 && g.out == 20 && g.start(128), "  same channels with %s off (%d in, %d out)", off->cfg.name, g.in, g.out);
            Sleep(1200);
            bool heard = true;
            for (const auto& [index, d] : {std::pair{0, &a}, std::pair{8, &b}, std::pair{10, &c}}) heard &= d == off ? g.peak[index] == 0 : g.peak[index] > 0.1;
            CHECK(heard, "  and the others are heard");
            g.stop(); g.close(); off->connected = true;
        }
        for (FakeDevice* d : {&a, &b, &c}) d->source = [](double) { return 0.0; };
        Config back; loadConfig(back);
        CHECK(back.device[2].name == L"Fake C" && back.device[2].useOutputs && back.clockDevice == 0, "  the third device survives saving and loading");
    }
    if (on(9)) {
        printf("\nDevice at a rate the other cannot do (44.1 kHz <-> 48 kHz)\n");
        b.cfg.rates = {44100}; b.cfg.rate = 44100;
        scenario(a, b, {"  converts between rates", makeConfig(true, false, false, true), 128, 0.2, false, 0, 0, 7});
        b.cfg.rates = {44100, 48000};
    }
    if (on(10)) {
        printf("\nSecond device missing or lost\n");
        saveConfig(makeConfig(true, false, false, true));
        { Host h; std::string e; h.open(g_dll.c_str(), e); h.close(); }  // learns the channel layout
        b.connected = false;
        Host h; std::string e; Host::async = false; Host::load = 0;
        CHECK(h.open(g_dll.c_str(), e) && h.in == 8 && h.out == 4, "  opens with the same channels while B is off (%d in, %d out)", h.in, h.out);
        CHECK(h.start(128), "  runs on the remaining device"); Sleep(500); CHECK(Host::callbacks > 100, "  audio callbacks flow (%d)", Host::callbacks.load()); h.stop(); h.close();
        b.connected = true;
        Host g; g.open(g_dll.c_str(), e); g.start(128); Sleep(1000); b.frozen = true;
        const int before = Host::callbacks; Sleep(3000);
        CHECK(Host::callbacks - before > 1000, "  DAW keeps running when B dies (%d callbacks)", Host::callbacks - before);
        CHECK(Host::resets == 1, "  asks the DAW to reload once (%d)", Host::resets.load()); b.frozen = false; g.stop(); g.close();
        // Opens but never delivers: must not make the DAW reload for ever.
        b.frozen = true;
        for (int i = 0; i < 2; ++i) { Host r; r.open(g_dll.c_str(), e); r.start(128); Sleep(2200); r.stop(); r.close(); }
        Host q; q.open(g_dll.c_str(), e); q.start(128); Sleep(2500);
        CHECK(Host::resets == 0 && Host::callbacks > 500 && q.out == 4, "  a dead device is set aside instead of reloading for ever (%d resets)", Host::resets.load());
        q.stop(); q.close(); b.frozen = false;
        // The device's own panel changes the rate behind our back.
        b.cfg.rates = {44100, 48000}; a.cfg.rates = {44100, 48000};
        saveConfig(makeConfig(true, true, false, false));
        Host w; w.open(g_dll.c_str(), e); a.cfg.rate = 44100;
        CHECK(w.asio->setSampleRate(48000) == ASE_OK && a.cfg.rate == 48000, "  restores a sample rate changed from outside (%.0f)", a.cfg.rate); w.close();
        // Both off: silence, so that the DAW does not mark the driver as failed.
        saveConfig(makeConfig(true, false, false, true));
        a.connected = b.connected = false;
        Host n; const bool silent = n.open(g_dll.c_str(), e);
        CHECK(silent && n.in == 8 && n.out == 4, "  opens with the same channels while both are off (%d in, %d out)", n.in, n.out);
        if (silent) {
            CHECK(n.asio->setSampleRate(44100) == ASE_OK && n.asio->setSampleRate(48000) == ASE_OK, "  accepts the sample rate of the song");
            CHECK(n.start(128), "  runs on silence"); Sleep(2000);
            const int blocks = Host::callbacks; const float loudest = *std::max_element(n.peak.begin(), n.peak.end());
            CHECK(blocks > 700 && blocks < 780, "  at the right speed (%d blocks of 750)", blocks);
            CHECK(loudest == 0.f && Host::resets == 0, "  with silent inputs and no reloads (%d)", Host::resets.load());
            n.stop();
        }
        a.connected = b.connected = true; a.source = [](double) { return 0.5; };
        CHECK(n.asio->init(GetDesktopWindow()) == ASIOTrue && n.start(128), "  the reload brings both back"); Sleep(500);
        CHECK(*std::max_element(n.peak.begin(), n.peak.end()) > 0.1f, "  and their audio"); a.source = [](double) { return 0.0; };
        n.stop(); n.close();
        a.connected = b.connected = false; DeleteFileW((dir + L"\\config.ini").c_str()); saveConfig(makeConfig(true, false, false, true));
        Host u; CHECK(!u.open(g_dll.c_str(), e) && !e.empty(), "  clear error when the devices were never seen: %s", e.c_str()); u.close(); a.connected = b.connected = true;
    }
    if (on(11)) {
        printf("\nTray icon\n");
        saveConfig(makeConfig(true, false, false, true));
        std::string e;
        Host h; Host::async = false; Host::load = 0;
        h.open(g_dll.c_str(), e);
        const HWND tray = ownWindow(driverWindowClass().c_str());
        CHECK(tray && !iconShown(tray), "  no icon until the program handles messages");
        pump(1);
        CHECK(iconShown(tray), "  icon appears with the driver open");
        PostMessageW(tray, RegisterWindowMessageW(L"TaskbarCreated"), 0, 0); pump(0.5);
        CHECK(iconShown(tray), "  icon survives a new taskbar");
        h.start(128);
        bool opened = false, one = true;
        std::thread user([&] {
            HWND panel = nullptr;
            for (int i = 0; i < 100 && !(panel = ownWindow(L"TrialitoPanel")); ++i) Sleep(20);
            opened = panel != nullptr;
            PostMessageW(tray, WM_APP + 2, 0, NIN_SELECT); Sleep(500);  // a second click
            for (HWND p = nullptr; (p = FindWindowExW(nullptr, p, L"TrialitoPanel", nullptr)) != nullptr;) one &= p == panel;
            if (panel) PostMessageW(panel, WM_CLOSE, 0, 0);
        });
        PostMessageW(tray, WM_APP + 2, 0, NIN_SELECT);
        const int before = Host::callbacks;
        pump(3); user.join();
        CHECK(opened && !ownWindow(L"TrialitoPanel"), "  a click opens the settings, and they close");
        CHECK(one, "  a second click does not open them twice");
        CHECK(Host::callbacks - before > 700, "  audio keeps running meanwhile (%d callbacks)", Host::callbacks - before);
        h.stop(); h.close();
        CHECK(!IsWindow(tray) && !iconShown(tray), "  icon goes away with the driver");
        Host g; g.open(g_dll.c_str(), e); pump(0.5);
        const HWND second = ownWindow(driverWindowClass().c_str());
        const bool shown = iconShown(second);
        std::thread([&] { g.close(); }).join(); pump(0.3);
        CHECK(shown && !IsWindow(second) && !iconShown(second), "  also when it is released from another thread");
    }
    if (on(13)) {
        printf("\nTrialito.exe, the permanent icon\n");
        saveConfig(makeConfig(true, false, false, true));
        const auto run = [](const wchar_t* arguments) {
            std::wstring line = L"Trialito.exe " + std::wstring(arguments);
            STARTUPINFOW s{sizeof(s)}; PROCESS_INFORMATION p{};
            if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &s, &p)) CloseHandle(p.hThread);
            return p.hProcess;
        };
        const auto app = [] { return FindWindowW(appWindowClass().c_str(), nullptr); };
        const auto panels = [] { int n = 0; for (HWND p = nullptr; (p = FindWindowExW(nullptr, p, L"TrialitoPanel", nullptr)) != nullptr;) ++n; return n; };
        const auto title = [](HWND w) { wchar_t t[128] = L""; GetWindowTextW(w, t, 128); return std::wstring(t); };
        saveStartsWithWindows(false);
        HANDLE process = run(L"/startup");
        CHECK(process && WaitForSingleObject(process, 5000) == WAIT_OBJECT_0 && !app(), "  stays away at sign-in when turned off");
        CloseHandle(process); saveStartsWithWindows(true);
        process = run(L"/startup"); pump(1.5);
        CHECK(iconShown(app()) && panels() == 0, "  its icon appears without a DAW, and no window");
        HANDLE again = run(L"");
        CHECK(WaitForSingleObject(again, 6000) == WAIT_OBJECT_0, "  a second one hands over and leaves"); CloseHandle(again); pump(1);
        DWORD owner = 0; HWND panel = FindWindowW(L"TrialitoPanel", nullptr); GetWindowThreadProcessId(panel, &owner);
        CHECK(panels() == 1 && owner == GetProcessId(process), "  and the settings open in the first");
        if (panel) PostMessageW(panel, WM_CLOSE, 0, 0); pump(0.5);
        std::string e; Host h; Host::async = false; Host::load = 0;
        h.open(g_dll.c_str(), e); h.start(128); pump(2.5);
        const HWND driver = ownWindow(driverWindowClass().c_str());
        CHECK(driver && !iconShown(driver) && iconShown(app()), "  one icon only while a DAW has the driver open");
        CHECK(title(driver).find(L" ms") != std::wstring::npos, "  the driver publishes its latency for it");
        bool inDaw = false;
        std::thread user([&] {
            HWND p = nullptr;
            for (int i = 0; i < 100 && !(p = ownWindow(L"TrialitoPanel")); ++i) Sleep(20);
            inDaw = p != nullptr;
            if (p) PostMessageW(p, WM_CLOSE, 0, 0);
        });
        PostMessageW(app(), WM_APP + 2, 0, NIN_SELECT); pump(3); user.join();
        CHECK(inDaw && panels() == 0, "  a click opens the settings of the running driver");
        const HWND window = app();
        PostMessageW(window, WM_CLOSE, 0, 0);
        CHECK(WaitForSingleObject(process, 5000) == WAIT_OBJECT_0 && !iconShown(window), "  closes when asked"); CloseHandle(process); pump(2.5);
        CHECK(iconShown(driver), "  the driver then shows its own icon");
        h.stop(); h.close();
    }
    DeleteFileW((dir + L"\\config.ini").c_str()); DeleteFileW((dir + L"\\driver.log").c_str()); RemoveDirectoryW(dir.c_str());
    printf("\n%d failure(s)\n", g_failures);
    return g_failures != 0;
}
