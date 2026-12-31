// Runs the driver on real hardware with silent outputs and reports sync health.
// Usage: live_test <dll> <frames> <seconds> <main device> <second> [third] ("-" = none)
// Every device records and plays; the outputs stay silent.
#include "config.h"
#include "fake_device.h"
#include "host.h"
#include "driver.h"
using namespace dad;
int wmain(int argc, wchar_t** argv) {
    if (argc < 6) return 2;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    wchar_t temp[MAX_PATH]; GetTempPathW(MAX_PATH, temp);
    SetEnvironmentVariableW(L"TRIALITO_CONFIG_DIR", (std::wstring(temp) + L"trialito_live").c_str());
    Config c;
    for (int i = 0; i < kDevices && 4 + i < argc; ++i)
        for (const auto& d : listInstalledDrivers())
            if (d.name == argv[4 + i]) c.device[i] = {d.name, d.clsid, true, true};
    c.clockDevice = 0;
    saveConfig(c);
    Host h; std::string e;
    if (!h.open(argv[1], e)) { printf("open failed: %s\n", e.c_str()); return 1; }
    Host::from = -1; Host::load = GetEnvironmentVariableW(L"LOAD", nullptr, 0) ? 0.0 : 0.3;
    if (!h.start(_wtoi(argv[2]))) { char t[128] = {}; h.asio->getErrorMessage(t); printf("start failed: %s\n", t); h.close(); return 1; }
    auto* driver = static_cast<DualDriver*>(h.asio);
    ASIOInt32 li, lo; h.asio->getLatencies(&li, &lo);
    printf("%d in, %d out, %.0f Hz, block %d: latency in %.2f ms, out %.2f ms\n", h.in, h.out, h.rate, h.frames, li / h.rate * 1000, lo / h.rate * 1000);
    { const DriverStatus s = driver->status(); for (int i = 0; i < kDevices; ++i) printf("device %d %ls: present %d, %.0f Hz, block %d%s\n", i + 1, c.device[i].name.c_str(), s.present[i], s.rate[i], s.buffer[i], i == s.master ? " (main clock)" : ""); }
    const int seconds = _wtoi(argv[3]);
    for (int t = 0; t < seconds; ++t) {
        Sleep(1000);
        const DriverStatus s = driver->status();
        if (t % 10 == 9 || t == seconds - 1) printf("%4d s locked %d drift %+.2f %+.2f %+.2f ppm glitches %d (%d %d %d) callbacks %d resets %d\n", t + 1, s.locked, s.driftPpm[0], s.driftPpm[1], s.driftPpm[2], s.glitches, s.deviceGlitches[0], s.deviceGlitches[1], s.deviceGlitches[2], Host::callbacks.load(), Host::resets.load());
        if (t % 5 == 4) { printf("      "); for (int i = 0; i < kDevices; ++i) { double g, w; driver->takeWorst(i, g, w); printf(" dev%d gap %.2f work %.2f ms", i + 1, g * 1000, w * 1000); } printf(" glitches %d\n", s.glitches); }
        fflush(stdout);
    }
    for (int i = 0; i < h.in; ++i) printf("%s peak %.1f dBFS\n", h.channels[i].name, 20 * std::log10(Host::peak[i] + 1e-9f));
    h.stop(); h.close();
}
