// User settings, stored in %APPDATA%\Trialito\config.ini.
#pragma once
#include <string>
#include <vector>

#include "subdevice.h"

namespace dad {

constexpr int kDevices = 3;

enum class Margin { Low = 0, Balanced = 1, Safe = 2 };

struct DeviceConfig {
    std::wstring name;   // name in the registry's ASIO list; empty = none
    CLSID clsid{};
    bool useInputs = false, useOutputs = false;
    bool isSet() const { return !name.empty(); }
};

struct Config {
    DeviceConfig device[kDevices];
    int clockDevice = -1;          // -1 = automatic, else a device number from 0
    Margin margin = Margin::Balanced;
    bool align = true;             // line up the devices when mixed in one direction
};

struct Layout {
    std::vector<ChannelDesc> inputs, outputs;
};

// Language of the window and messages: the saved choice, else the one Windows uses.
bool isSpanish();
void loadLanguage();  // reads the saved choice again; another process may have changed it
bool saveLanguage(bool spanish);
inline const wchar_t* tr(const wchar_t* en, const wchar_t* es) { return isSpanish() ? es : en; }
inline const char* tr(const char* en, const char* es) { return isSpanish() ? es : en; }

// Whether the icon next to the clock comes up when the user signs in.
bool startsWithWindows();
bool saveStartsWithWindows(bool on);

std::wstring configDirectory();
bool loadConfig(Config& cfg);      // false when nothing was saved yet
bool saveConfig(const Config& cfg);
// Last known channels of a device, so songs keep their routing while it is off.
Layout loadLayout(const CLSID& clsid);
void saveLayout(const CLSID& clsid, const Layout& layout);
// Callback timing measured in earlier sessions, seconds. Defaults to 1 ms.
struct Jitter {
    double early = 0.001, late = 0.001;
};
Jitter loadJitter(const CLSID& clsid, int frames);
void saveJitter(const CLSID& clsid, int frames, const Jitter& jitter);
// Whether a device was seen delivering its blocks in bursts.
bool loadUneven(const CLSID& clsid);
void saveUneven(const CLSID& clsid);
// Whether its timing was ever measured. Until then it gets large blocks and a wide margin.
bool isMeasured(const CLSID& clsid);
// Part of each block the DAW needed in earlier sessions (0..1.2).
double loadHostLoad(int frames);
void saveHostLoad(int frames, double load);
// Round trip delay that neither device tells its driver about, measured with a cable
// (tools/loopback_test), seconds. 0 when that pair was never measured.
double loadHiddenLatency(const CLSID& input, const CLSID& output, double rate, int frames);
void saveHiddenLatency(const CLSID& input, const CLSID& output, double rate, int frames, double seconds);
// Which configured device drives the clock, given which ones are available. -1 = none.
int chooseMaster(const Config& cfg, const bool available[kDevices]);
void logLine(const char* format, ...);

}  // namespace dad
