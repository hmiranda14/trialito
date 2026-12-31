// Prints what each installed ASIO driver reports. Never changes a setting.
#include <cstdio>
#include "subdevice.h"
#include "samples.h"
using namespace dad;
int main() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    for (const auto& d : listInstalledDrivers()) {
        SubDevice s;
        std::string error;
        if (!s.open(d.clsid, GetDesktopWindow(), error)) { printf("%ls: %s\n\n", d.name.c_str(), error.c_str()); continue; }
        ASIOInt32 lo, hi, pref, step, li = 0, lo2 = 0;
        s.asio()->getBufferSize(&lo, &hi, &pref, &step);
        s.asio()->getLatencies(&li, &lo2);
        printf("%ls: rate %.0f buffer min %d max %d pref %d step %d latency %d/%d outputReady %d\n rates:", d.name.c_str(), s.sampleRate(), lo, hi, pref, step, li, lo2, s.asio()->outputReady());
        for (double r : {44100., 48000., 88200., 96000., 176400., 192000.}) if (s.asio()->canSampleRate(r) == ASE_OK) printf(" %.0f", r);
        printf("\n in:"); for (auto& c : s.inputs) printf(" [%s t%d]", c.name.c_str(), c.type);
        printf("\n out:"); for (auto& c : s.outputs) printf(" [%s t%d]", c.name.c_str(), c.type);
        printf("\n\n"); fflush(stdout);
    }
}
