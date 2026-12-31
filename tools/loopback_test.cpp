// Measures the real round trip through a cable, with the settings Trialito has now.
// Usage: loopback_test <dll> <frames> <seconds> [level dBFS] [output, from 1] [csv file] [save]
// "save" stores the unreported part, so Trialito adds it to the latency it tells the DAW.
// Connect that output of the second device to analog input 1 or 2 of the first one.
#include <filesystem>
#include "config.h"
#include "driver.h"
#include "loopback.h"
using namespace dad;

static bool useCopyOfSettings() {
    wchar_t roaming[MAX_PATH], temp[MAX_PATH];
    if (!GetEnvironmentVariableW(L"APPDATA", roaming, MAX_PATH) || !GetTempPathW(MAX_PATH, temp)) return false;
    const std::filesystem::path from = std::filesystem::path(roaming) / L"Trialito" / L"config.ini", to = std::filesystem::path(temp) / L"dad_loopback";
    std::error_code e;
    std::filesystem::create_directories(to, e);
    std::filesystem::copy_file(from, to / L"config.ini", std::filesystem::copy_options::overwrite_existing, e);
    return !e && SetEnvironmentVariableW(L"TRIALITO_CONFIG_DIR", to.c_str());
}

// The error is what the figure in use still misses, so it is added to that figure.
static bool save(double rate, int frames, double error) {
    Config c;
    const auto pick = [&c](bool input) {
        int only = -1;
        for (int i = 0; i < kDevices; ++i)
            if (c.device[i].isSet() && (input ? c.device[i].useInputs : c.device[i].useOutputs)) only = only == -1 ? i : -2;
        return only;
    };
    if (!loadConfig(c) || pick(true) < 0 || pick(false) < 0 || pick(true) == pick(false)) {
        printf("not saved: it needs one device for recording and the other for playback\n");
        return false;
    }
    const CLSID in = c.device[pick(true)].clsid, out = c.device[pick(false)].clsid;
    SetEnvironmentVariableW(L"TRIALITO_CONFIG_DIR", nullptr);  // back to the real settings
    const double total = loadHiddenLatency(in, out, rate, frames) + error;
    saveHiddenLatency(in, out, rate, frames, total);
    const bool ok = std::fabs(loadHiddenLatency(in, out, rate, frames) - total) < 1e-6;
    printf(ok ? "saved: %.3f ms added to the reported latency\n" : "could not save %.3f ms\n", total * 1000);
    return ok;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) return 2;
    const int frames = _wtoi(argv[2]), seconds = std::clamp(_wtoi(argv[3]), 6, 3600), skip = seconds >= 90 ? 30 : 4;  // the clocks settle first
    const double level = std::min(0.0, argc > 4 ? _wtof(argv[4]) : -20.0);
    const int output = argc > 5 ? _wtoi(argv[5]) - 1 : 0;
    if (!useCopyOfSettings()) { printf("could not copy the settings\n"); return 1; }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Host h; std::string e;
    if (!h.open(argv[1], e)) { printf("open failed: %s\n", e.c_str()); return 1; }
    if (output < 0 || output >= h.out) { printf("no such output\n"); h.close(); return 2; }
    Host::async = true; Host::load = 0;
    Loopback loop; loop.prepare(h, output, seconds, level);
    if (!h.start(frames)) { printf("start failed\n"); h.close(); return 1; }
    ASIOInt32 li = 0, lo = 0; h.asio->getLatencies(&li, &lo);
    printf("%s -> cable -> input, block %d at %.0f Hz, level %.0f dBFS\n", h.channels[h.in + output].name, frames, h.rate, level);
    fflush(stdout);
    const auto* driver = static_cast<DualDriver*>(h.asio);
    DriverStatus s{};
    for (int t = 0; t <= seconds; ++t) { Sleep(1000); s = driver->status(); }
    h.stop();
    const auto r = loop.analyse(skip);
    const double ms = 1000 / h.rate, reported = li + lo;
    printf("glitches %d, resets %d, drift %+.2f / %+.2f / %+.2f ppm\n", s.glitches, Host::resets.load(), s.driftPpm[0], s.driftPpm[1], s.driftPpm[2]);
    printf("found %zu of %d sweeps on input %d\n", r.hits.size(), r.sent, r.input + 1);
    if (r.hits.empty()) { h.close(); return 1; }
    double low = 1e9, high = -1e9, sum = 0, peak = 0, match = 1;
    for (const auto& hit : r.hits) { low = std::min(low, hit.delay); high = std::max(high, hit.delay); sum += hit.delay; peak = std::max(peak, hit.peak); match = std::min(match, hit.match); }
    const double mean = sum / static_cast<double>(r.hits.size());
    printf("peak %.1f dBFS, worst match %.3f\n", 20 * std::log10(peak + 1e-9), match);
    printf("round trip measured %.2f samples = %.3f ms\n", mean, mean * ms);
    printf("round trip reported %.0f samples = %.3f ms (in %d, out %d)\n", reported, reported * ms, li, lo);
    printf("error left on a recording %+.2f samples = %+.3f ms\n", mean - reported, (mean - reported) * ms);
    printf("range %.3f samples = %.1f us, first %.2f, last %.2f\n", high - low, (high - low) * ms * 1000, r.hits.front().delay, r.hits.back().delay);
    if (argc > 6)
        if (FILE* f = nullptr; _wfopen_s(&f, argv[6], L"w") == 0) {
            fprintf(f, "second,delay_samples,match,peak\n");
            for (const auto& hit : r.hits) fprintf(f, "%.0f,%.3f,%.4f,%.5f\n", hit.second, hit.delay, hit.match, hit.peak);
            fclose(f);
        }
    h.close();
    if (argc > 7) return save(h.rate, frames, (mean - reported) / h.rate) ? 0 : 1;
    return 0;
}
