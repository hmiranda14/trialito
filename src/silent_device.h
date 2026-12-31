// Stands in for the real devices while none is connected: a silent ASIO device
// with a steady clock, so the DAW keeps the driver open instead of marking it as failed.
#pragma once
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include "subdevice.h"

namespace dad {

class SilentDevice final : public IASIO {
public:
    SilentDevice(int inputs, int outputs, double rate) : inputs_(inputs), outputs_(outputs), rate_(rate) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override;

    ASIOBool init(void*) override { return ASIOTrue; }
    void getDriverName(char* name) override { strcpy_s(name, 32, "Silence"); }
    ASIOInt32 getDriverVersion() override { return 1; }
    void getErrorMessage(char* text) override { text[0] = 0; }
    ASIOError start() override;
    ASIOError stop() override;
    ASIOError getChannels(ASIOInt32* in, ASIOInt32* out) override;
    ASIOError getLatencies(ASIOInt32* in, ASIOInt32* out) override;
    ASIOError getBufferSize(ASIOInt32* lo, ASIOInt32* hi, ASIOInt32* preferred, ASIOInt32* step) override;
    ASIOError canSampleRate(ASIOSampleRate rate) override;
    ASIOError getSampleRate(ASIOSampleRate* rate) override;
    ASIOError setSampleRate(ASIOSampleRate rate) override;
    ASIOError getClockSources(ASIOClockSource*, ASIOInt32*) override { return ASE_NotPresent; }
    ASIOError setClockSource(ASIOInt32) override { return ASE_NotPresent; }
    ASIOError getSamplePosition(ASIOSamples* position, ASIOTimeStamp* stamp) override;
    ASIOError getChannelInfo(ASIOChannelInfo* info) override;
    ASIOError createBuffers(ASIOBufferInfo* infos, ASIOInt32 count, ASIOInt32 frames, ASIOCallbacks* callbacks) override;
    ASIOError disposeBuffers() override;
    ASIOError controlPanel() override { return ASE_NotPresent; }
    ASIOError future(ASIOInt32, void*) override { return ASE_InvalidParameter; }
    ASIOError outputReady() override { return ASE_NotPresent; }

private:
    ~SilentDevice() { stop(); }
    void loop();

    std::atomic<ULONG> refs_{1};
    const int inputs_, outputs_;
    std::atomic<double> rate_;
    int frames_ = 0;
    ASIOCallbacks* callbacks_ = nullptr;
    std::vector<std::vector<int32_t>> memory_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::mutex positionLock_;
    long long samples_ = 0, nanoseconds_ = 0;
};

}  // namespace dad
