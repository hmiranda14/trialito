#include "subdevice.h"

#include "config.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "guid.h"
#include "samples.h"
#include "silent_device.h"

namespace dad {

double nowSeconds() {
    static const double scale = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1.0 / static_cast<double>(f.QuadPart);
    }();
    static const LONGLONG origin = [] {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return t.QuadPart;
    }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart - origin) * scale;
}

std::vector<InstalledDriver> listInstalledDrivers() {
    std::vector<InstalledDriver> result;
    HKEY root;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ, &root) != ERROR_SUCCESS) return result;
    wchar_t key[256];
    for (DWORD i = 0;; ++i) {
        DWORD length = 256;
        if (RegEnumKeyExW(root, i, key, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        wchar_t text[64] = {};
        DWORD bytes = sizeof(text) - sizeof(wchar_t);
        InstalledDriver d;
        if (RegGetValueW(root, key, L"CLSID", RRF_RT_REG_SZ, nullptr, text, &bytes) == ERROR_SUCCESS &&
            SUCCEEDED(CLSIDFromString(text, &d.clsid)) && !IsEqualCLSID(d.clsid, CLSID_Trialito) && !IsEqualCLSID(d.clsid, CLSID_Dualito)) {
            d.name = key;
            result.push_back(d);
        }
    }
    RegCloseKey(root);
    return result;
}

// ---------------------------------------------------------------- callbacks

SubDevice::Entry SubDevice::entries_[SubDevice::kSlots];

template <int Slot>
struct SubDevice::Thunk {
    struct Guard {
        SubDevice* owner;
        Guard() {
            entries_[Slot].busy.fetch_add(1);
            owner = entries_[Slot].owner.load();
        }
        ~Guard() { entries_[Slot].busy.fetch_sub(1); }
    };
    static void bufferSwitch(ASIOInt32 index, ASIOBool direct) {
        Guard g;
        if (g.owner) g.owner->listener_->onBufferSwitch(g.owner->device_, index, nullptr, direct);
    }
    static ASIOTime* bufferSwitchTimeInfo(ASIOTime* time, ASIOInt32 index, ASIOBool direct) {
        Guard g;
        if (g.owner) g.owner->listener_->onBufferSwitch(g.owner->device_, index, time, direct);
        return nullptr;
    }
    static void sampleRateDidChange(ASIOSampleRate rate) {
        Guard g;
        if (g.owner) g.owner->listener_->onSampleRateChanged(g.owner->device_, rate);
    }
    static ASIOInt32 asioMessage(ASIOInt32 selector, ASIOInt32 value, void* message, double* opt) {
        Guard g;
        return g.owner ? g.owner->listener_->onMessage(g.owner->device_, selector, value, message, opt) : 0;
    }
    static constexpr ASIOCallbacks table{bufferSwitch, sampleRateDidChange, asioMessage, bufferSwitchTimeInfo};
};

const ASIOCallbacks* SubDevice::callbacksFor(int slot) {
    static const ASIOCallbacks* const all[kSlots] = {&Thunk<0>::table, &Thunk<1>::table, &Thunk<2>::table, &Thunk<3>::table,
                                                     &Thunk<4>::table, &Thunk<5>::table, &Thunk<6>::table, &Thunk<7>::table};
    return all[slot];
}

// ---------------------------------------------------------------- lifetime

bool SubDevice::open(const CLSID& clsid, HWND window, std::string& error) {
    close();
    // ASIO convention: the class id doubles as the interface id.
    if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, reinterpret_cast<void**>(&asio_))) || !asio_) {
        asio_ = nullptr;
        error = tr("driver could not be loaded", "no se pudo cargar el driver");
        return false;
    }
    if (!asio_->init(window)) {
        char text[256] = {};
        asio_->getErrorMessage(text);
        error = text[0] ? text : tr("device not connected", "equipo no conectado");
        close();
        return false;
    }
    char text[256] = {};
    asio_->getDriverName(text);
    name = text;
    ASIOInt32 in = 0, out = 0;
    if (asio_->getChannels(&in, &out) != ASE_OK || in + out <= 0) {
        error = tr("device reports no channels", "el equipo no declara canales");
        close();
        return false;
    }
    const auto describe = [this](int count, bool input) {
        std::vector<ChannelDesc> list(std::max(0, count));
        for (int i = 0; i < count; ++i) {
            ASIOChannelInfo info{};
            info.channel = i;
            info.isInput = input ? ASIOTrue : ASIOFalse;
            if (asio_->getChannelInfo(&info) == ASE_OK) {
                info.name[sizeof(info.name) - 1] = 0;
                list[i] = {info.name, info.type};
            }
        }
        return list;
    };
    inputs = describe(in, true);
    outputs = describe(out, false);
    return true;
}

void SubDevice::openSilent(const std::vector<ChannelDesc>& in, const std::vector<ChannelDesc>& out, double rate) {
    close();
    asio_ = new SilentDevice(static_cast<int>(in.size()), static_cast<int>(out.size()), rate);
    silent_ = true;
    name = "silence";
    inputs = in;
    outputs = out;
    for (auto* list : {&inputs, &outputs})
        for (auto& c : *list) c.type = ASIOSTInt32LSB;
}

void SubDevice::close() {
    disposeBuffers();
    if (asio_) asio_->Release();
    asio_ = nullptr;
    silent_ = false;
    inputs.clear();
    outputs.clear();
}

bool SubDevice::createBuffers(DeviceListener* listener, int device, int frames,
                              const std::vector<int>& in, const std::vector<int>& out) {
    disposeBuffers();
    if (!asio_ || in.size() + out.size() == 0) return false;
    listener_ = listener;
    device_ = device;
    for (int i = 0; i < kSlots && slot_ < 0; ++i) {
        SubDevice* expected = nullptr;
        if (entries_[i].owner.compare_exchange_strong(expected, this)) slot_ = i;
    }
    if (slot_ < 0) return false;
    for (int c : in) infos_.push_back({ASIOTrue, c, {nullptr, nullptr}});
    for (int c : out) infos_.push_back({ASIOFalse, c, {nullptr, nullptr}});
    callbacks_ = *callbacksFor(slot_);
    if (asio_->createBuffers(infos_.data(), static_cast<ASIOInt32>(infos_.size()), frames, &callbacks_) != ASE_OK) {
        entries_[slot_].owner = nullptr;
        slot_ = -1;
        infos_.clear();
        return false;
    }
    return true;
}

void SubDevice::disposeBuffers() {
    if (slot_ < 0) return;
    asio_->disposeBuffers();
    entries_[slot_].owner = nullptr;
    for (int i = 0; i < 500 && entries_[slot_].busy.load() != 0; ++i) Sleep(1);
    slot_ = -1;
    infos_.clear();
}

void* SubDevice::find(bool input, int channel, int half) const {
    for (const auto& b : infos_)
        if ((b.isInput != ASIOFalse) == input && b.channelNum == channel) return b.buffers[half];
    return nullptr;
}

// ---------------------------------------------------------------- format

double SubDevice::sampleRate() const {
    ASIOSampleRate rate = 0;
    return asio_ && asio_->getSampleRate(&rate) == ASE_OK ? rate : 0;
}

double SubDevice::selectRate(double wanted, bool exact) {
    if (!asio_) return 0;
    const double current = sampleRate();
    if (std::fabs(current - wanted) < 0.5) return current;
    if (asio_->canSampleRate(wanted) == ASE_OK && asio_->setSampleRate(wanted) == ASE_OK) return wanted;
    if (exact) return 0;
    if (current > 0) return current;
    for (double rate : {48000.0, 96000.0, 44100.0, 88200.0, 192000.0})
        if (asio_->canSampleRate(rate) == ASE_OK && asio_->setSampleRate(rate) == ASE_OK) return rate;
    return 0;
}

int SubDevice::fitBufferSize(int wanted) const {
    ASIOInt32 lo = 0, hi = 0, preferred = 0, step = 0;
    if (!asio_ || asio_->getBufferSize(&lo, &hi, &preferred, &step) != ASE_OK) return 0;
    if (lo >= hi || step == 0) return preferred > 0 ? preferred : lo;
    if (step < 0) {  // powers of two
        int best = lo;
        for (int s = lo; s <= hi; s *= 2)
            if (std::abs(s - wanted) < std::abs(best - wanted)) best = s;
        return best;
    }
    const int size = std::clamp(wanted, static_cast<int>(lo), static_cast<int>(hi));
    return std::min(static_cast<int>(hi), static_cast<int>(lo) + (size - lo + step / 2) / step * step);
}

}  // namespace dad
