#include "config.h"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <shlobj.h>

namespace dad {

std::wstring configDirectory() {
    wchar_t overridePath[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"TRIALITO_CONFIG_DIR", overridePath, MAX_PATH);
    std::wstring dir;
    if (n > 0 && n < MAX_PATH) {
        dir = overridePath;
    } else {
        PWSTR roaming = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming))) dir = std::wstring(roaming) + L"\\Trialito";
        CoTaskMemFree(roaming);
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

static std::wstring configFile() { return configDirectory() + L"\\config.ini"; }

static std::wstring readText(const std::wstring& section, const wchar_t* key) {
    std::vector<wchar_t> text(8192);
    GetPrivateProfileStringW(section.c_str(), key, L"", text.data(), static_cast<DWORD>(text.size()), configFile().c_str());
    return text.data();
}

static bool writeText(const std::wstring& section, const wchar_t* key, const std::wstring& value) {
    const std::wstring file = configFile();
    // A UTF-16 BOM makes the profile API keep non-ANSI names intact.
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        const wchar_t bom = 0xFEFF;
        DWORD done;
        WriteFile(h, &bom, sizeof(bom), &done, nullptr);
        CloseHandle(h);
    }
    return WritePrivateProfileStringW(section.c_str(), key, value.c_str(), file.c_str()) != 0;
}

static std::wstring guidText(const CLSID& id) {
    wchar_t text[64];
    StringFromGUID2(id, text, 64);
    return text;
}

static std::atomic<int> g_spanish{-1};  // -1 = not read yet; reading the file for every text is slow

void loadLanguage() {
    const std::wstring language = readText(L"App", L"Language");
    g_spanish = language.empty() ? PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_SPANISH : language == L"es";
}

bool isSpanish() {
    if (g_spanish < 0) loadLanguage();
    return g_spanish == 1;
}

bool saveLanguage(bool spanish) {
    if (!writeText(L"App", L"Language", spanish ? L"es" : L"en")) return false;
    g_spanish = spanish;
    return true;
}

bool loadConfig(Config& cfg) {
    cfg = Config{};
    bool any = false;
    for (int i = 0; i < kDevices; ++i) {
        const std::wstring section = L"Device" + std::to_wstring(i + 1);
        DeviceConfig& d = cfg.device[i];
        const std::wstring name = readText(section, L"Name");
        if (name.empty() || FAILED(CLSIDFromString(readText(section, L"CLSID").c_str(), &d.clsid))) continue;
        d.name = name;
        d.useInputs = readText(section, L"Inputs") == L"1";
        d.useOutputs = readText(section, L"Outputs") == L"1";
        any = true;
    }
    for (int i = 1; i < kDevices; ++i)
        for (int k = 0; k < i; ++k)
            if (cfg.device[i].isSet() && cfg.device[k].isSet() && IsEqualCLSID(cfg.device[i].clsid, cfg.device[k].clsid)) cfg.device[i] = {};
    const std::wstring clock = readText(L"Engine", L"Clock"), margin = readText(L"Engine", L"Margin");
    const int number = _wtoi(clock.c_str());  // "auto" gives 0
    cfg.clockDevice = number >= 1 && number <= kDevices ? number - 1 : -1;
    cfg.margin = margin == L"low" ? Margin::Low : margin == L"safe" ? Margin::Safe : Margin::Balanced;
    cfg.align = readText(L"Engine", L"Align") != L"0";
    return any;
}

bool saveConfig(const Config& cfg) {
    bool ok = true;
    for (int i = 0; i < kDevices; ++i) {
        const std::wstring section = L"Device" + std::to_wstring(i + 1);
        const DeviceConfig& d = cfg.device[i];
        ok &= writeText(section, L"Name", d.name);
        ok &= writeText(section, L"CLSID", d.isSet() ? guidText(d.clsid) : L"");
        ok &= writeText(section, L"Inputs", d.useInputs ? L"1" : L"0");
        ok &= writeText(section, L"Outputs", d.useOutputs ? L"1" : L"0");
    }
    ok &= writeText(L"Engine", L"Clock", cfg.clockDevice < 0 ? L"auto" : std::to_wstring(cfg.clockDevice + 1));
    ok &= writeText(L"Engine", L"Margin", cfg.margin == Margin::Low ? L"low" : cfg.margin == Margin::Safe ? L"safe" : L"balanced");
    ok &= writeText(L"Engine", L"Align", cfg.align ? L"1" : L"0");
    return ok;
}

bool startsWithWindows() { return readText(L"App", L"Startup") != L"0"; }
bool saveStartsWithWindows(bool on) { return writeText(L"App", L"Startup", on ? L"1" : L"0"); }

static std::vector<ChannelDesc> parseChannels(const std::wstring& text) {
    std::vector<ChannelDesc> list;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find(L'|', start);
        if (end == std::wstring::npos) end = text.size();
        ChannelDesc c;
        for (size_t i = start; i < end; ++i) c.name += static_cast<char>(text[i]);
        list.push_back(c);
        start = end + 1;
    }
    return list;
}

static std::wstring joinChannels(const std::vector<ChannelDesc>& list) {
    std::wstring text;
    for (const auto& c : list) {
        for (const char ch : c.name.empty() ? std::string("?") : c.name) text += ch == '|' ? L'/' : static_cast<wchar_t>(static_cast<unsigned char>(ch));
        text += L'|';
    }
    return text;
}

Layout loadLayout(const CLSID& clsid) {
    const std::wstring section = L"Layout " + guidText(clsid);
    return {parseChannels(readText(section, L"Inputs")), parseChannels(readText(section, L"Outputs"))};
}

void saveLayout(const CLSID& clsid, const Layout& layout) {
    const std::wstring section = L"Layout " + guidText(clsid);
    const std::wstring in = joinChannels(layout.inputs), out = joinChannels(layout.outputs);
    if (readText(section, L"Inputs") != in) writeText(section, L"Inputs", in);
    if (readText(section, L"Outputs") != out) writeText(section, L"Outputs", out);
}

static std::wstring jitterKey(int frames) { return L"Block" + std::to_wstring(frames); }

Jitter loadJitter(const CLSID& clsid, int frames) {
    Jitter j;
    if (loadUneven(clsid) || !isMeasured(clsid)) j.early = j.late = 0.004;  // not measured yet at this block size
    int early = 0, late = 0;
    if (swscanf_s(readText(L"Timing " + guidText(clsid), jitterKey(frames).c_str()).c_str(), L"%d,%d", &early, &late) == 2 &&
        early > 0 && late > 0 && early <= 10000 && late <= 10000) {
        j.early = early * 1e-6;
        j.late = late * 1e-6;
    }
    return j;
}

void saveJitter(const CLSID& clsid, int frames, const Jitter& j) {
    const std::wstring text = std::to_wstring(std::lround(j.early * 1e6)) + L"," + std::to_wstring(std::lround(j.late * 1e6));
    writeText(L"Timing " + guidText(clsid), jitterKey(frames).c_str(), text);
    if (!isMeasured(clsid)) writeText(L"Timing " + guidText(clsid), L"Seen", L"1");
}

bool isMeasured(const CLSID& clsid) { return readText(L"Timing " + guidText(clsid), L"Seen") == L"1"; }
bool loadUneven(const CLSID& clsid) { return readText(L"Timing " + guidText(clsid), L"Uneven") == L"1"; }

void saveUneven(const CLSID& clsid) {
    if (!loadUneven(clsid)) writeText(L"Timing " + guidText(clsid), L"Uneven", L"1");
}

double loadHostLoad(int frames) {
    const int percent = _wtoi(readText(L"Load", jitterKey(frames).c_str()).c_str());
    return percent < 0 ? 0 : percent > 120 ? 1.2 : percent / 100.0;
}

void saveHostLoad(int frames, double load) {
    writeText(L"Load", jitterKey(frames).c_str(), std::to_wstring(std::lround(load * 100)));
}

static std::wstring measuredSection(const CLSID& input, const CLSID& output, double rate) {
    return L"Measured " + guidText(input) + L" " + guidText(output) + L" " + std::to_wstring(std::lround(rate));
}

double loadHiddenLatency(const CLSID& input, const CLSID& output, double rate, int frames) {
    const int us = _wtoi(readText(measuredSection(input, output, rate), jitterKey(frames).c_str()).c_str());
    return us > -20000 && us < 20000 ? us * 1e-6 : 0;
}

void saveHiddenLatency(const CLSID& input, const CLSID& output, double rate, int frames, double seconds) {
    writeText(measuredSection(input, output, rate), jitterKey(frames).c_str(), std::to_wstring(std::lround(seconds * 1e6)));
}

int chooseMaster(const Config& cfg, const bool available[kDevices]) {
    if (cfg.clockDevice >= 0 && available[cfg.clockDevice]) return cfg.clockDevice;
    // The recording device leads by default: its audio then reaches the song bit for bit.
    if (cfg.clockDevice < 0)
        for (int i = 0; i < kDevices; ++i)
            if (available[i] && cfg.device[i].useInputs) return i;
    for (int i = 0; i < kDevices; ++i)
        if (available[i]) return i;
    return -1;
}

void logLine(const char* format, ...) {
    char text[1024];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d:%02d [%lu] ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, GetCurrentProcessId());
    va_list args;
    va_start(args, format);
    vsnprintf(text + n, sizeof(text) - n - 2, format, args);
    va_end(args);
    strcat_s(text, "\r\n");
    const std::wstring path = configDirectory() + L"\\driver.log";
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) && info.nFileSizeLow > 512 * 1024) DeleteFileW(path.c_str());
    const HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD done;
    WriteFile(h, text, static_cast<DWORD>(strlen(text)), &done, nullptr);
    CloseHandle(h);
}

}  // namespace dad
