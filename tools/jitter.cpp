// Records callback times of two real devices, to study how regular they are.
// Usage: jitter <device A> <device B> <frames> <seconds> <csv>
#include <cstdio>
#include "subdevice.h"
using namespace dad;
struct Log final : DeviceListener {
    std::vector<double> t[2], pos[2], stamp[2];
    SubDevice dev[2];
    void onBufferSwitch(int d, int, ASIOTime*, ASIOBool) override {
        t[d].push_back(nowSeconds());
        ASIOSamples p{}; ASIOTimeStamp s{};
        dev[d].asio()->getSamplePosition(&p, &s);
        pos[d].push_back(p.hi * 4294967296.0 + p.lo); stamp[d].push_back((s.hi * 4294967296.0 + s.lo) * 1e-9);
    }
    void onSampleRateChanged(int, double) override {}
    ASIOInt32 onMessage(int, ASIOInt32 s, ASIOInt32, void*, double*) override { return s == kAsioEngineVersion ? 2 : 0; }
};
int wmain(int, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    static Log log; std::string e;
    for (const auto& d : listInstalledDrivers()) for (int i = 0; i < 2; ++i) if (d.name.find(argv[1 + i]) != std::wstring::npos) log.dev[i].open(d.clsid, GetDesktopWindow(), e);
    for (int i = 0; i < 2; ++i) {
        if (!log.dev[i].isOpen()) return 1;
        log.dev[i].selectRate(48000, true);
        for (auto* v : {&log.t[i], &log.pos[i], &log.stamp[i]}) v->reserve(1000000);
        if (!log.dev[i].createBuffers(&log, i, _wtoi(argv[3]), {0}, {0})) return 1;
    }
    for (auto& d : log.dev) d.asio()->start();
    Sleep(_wtoi(argv[4]) * 1000);
    for (auto& d : log.dev) d.asio()->stop();
    FILE* f; _wfopen_s(&f, argv[5], L"w");
    for (int i = 0; i < 2; ++i) for (size_t k = 0; k < log.t[i].size(); ++k) fprintf(f, "%d,%.7f,%.0f,%.7f\n", i, log.t[i][k], log.pos[i][k], log.stamp[i][k]);
    fclose(f);
    for (auto& d : log.dev) d.close();
}
