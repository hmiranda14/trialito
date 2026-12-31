// Wraps one real ASIO driver and routes its context-free callbacks to an object.
#pragma once
#include <windows.h>
#include <objbase.h>
#include <atomic>
#include <string>
#include <vector>

#include "iasiodrv.h"

namespace dad {

struct ChannelDesc {
    std::string name;
    ASIOSampleType type = ASIOSTInt32LSB;
};

struct InstalledDriver {
    std::wstring name;
    CLSID clsid{};
};

// Every 64-bit ASIO driver registered in Windows except this one and Dualito, which
// would open the same devices again.
std::vector<InstalledDriver> listInstalledDrivers();
double nowSeconds();

class DeviceListener {
public:
    virtual ~DeviceListener() = default;
    virtual void onBufferSwitch(int device, int index, ASIOTime* time, ASIOBool direct) = 0;
    virtual void onSampleRateChanged(int device, double rate) = 0;
    virtual ASIOInt32 onMessage(int device, ASIOInt32 selector, ASIOInt32 value, void* message, double* opt) = 0;
};

class SubDevice {
public:
    ~SubDevice() { close(); }
    bool open(const CLSID& clsid, HWND window, std::string& error);
    // Silence with the same channels, for when the hardware is not there.
    void openSilent(const std::vector<ChannelDesc>& in, const std::vector<ChannelDesc>& out, double rate);
    void close();
    bool isOpen() const { return asio_ != nullptr; }
    bool isSilent() const { return silent_; }
    bool isConnected() const { return isOpen() && !silent_; }
    IASIO* asio() const { return asio_; }

    // Creates the driver's buffers for the given channels. bufferPtr() is valid afterwards.
    bool createBuffers(DeviceListener* listener, int device, int frames,
                       const std::vector<int>& inputs, const std::vector<int>& outputs);
    void disposeBuffers();
    void* inputBuffer(int channel, int half) const { return find(true, channel, half); }
    void* outputBuffer(int channel, int half) const { return find(false, channel, half); }

    double sampleRate() const;
    // Uses `wanted` when the hardware can, otherwise the closest useful rate. 0 on failure.
    double selectRate(double wanted, bool exact);
    // Buffer size the driver accepts that is nearest to `wanted`.
    int fitBufferSize(int wanted) const;

    std::vector<ChannelDesc> inputs, outputs;
    std::string name;

private:
    template <int Slot> struct Thunk;
    static constexpr int kSlots = 8;
    struct Entry {
        std::atomic<SubDevice*> owner{nullptr};
        std::atomic<int> busy{0};
    };
    static Entry entries_[kSlots];
    static const ASIOCallbacks* callbacksFor(int slot);

    void* find(bool input, int channel, int half) const;

    IASIO* asio_ = nullptr;
    bool silent_ = false;
    std::vector<ASIOBufferInfo> infos_;
    ASIOCallbacks callbacks_{};
    DeviceListener* listener_ = nullptr;
    int device_ = 0, slot_ = -1;
};

}  // namespace dad
