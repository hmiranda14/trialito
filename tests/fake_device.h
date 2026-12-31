// A simulated ASIO device with its own crystal, registered inside the test process.
#pragma once
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include "subdevice.h"

struct FakeSettings {
    CLSID clsid;
    const char* name;
    double rate;          // rate the DAW sees
    double ppm;           // crystal error
    int inputs, outputs, inputLatency, outputLatency;
    std::vector<double> rates;
};

class FakeDevice final : public IASIO, public IClassFactory {
public:
    explicit FakeDevice(FakeSettings s) : cfg(std::move(s)) {
        CoRegisterClassObject(cfg.clsid, static_cast<IClassFactory*>(this), CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE, &cookie_);
    }
    ~FakeDevice() { CoRevokeClassObject(cookie_); }
    FakeSettings cfg;
    std::atomic<bool> connected{true}, frozen{false};
    std::function<double(double)> source = [](double) { return 0.0; };     // signal at the input jack at time t
    std::function<void(double, double)> sink = [](double, double) {};       // (time, value) at output jack 1
    double epoch = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** o) override {
        if (iid == cfg.clsid) *o = static_cast<IASIO*>(this);
        else if (iid == IID_IUnknown || iid == IID_IClassFactory) *o = static_cast<IClassFactory*>(this);
        else { *o = nullptr; return E_NOINTERFACE; }
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown*, REFIID iid, void** o) override { return QueryInterface(iid, o); }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }

    ASIOBool init(void*) override { return connected ? ASIOTrue : ASIOFalse; }
    void getDriverName(char* n) override { strcpy_s(n, 32, cfg.name); }
    ASIOInt32 getDriverVersion() override { return 1; }
    void getErrorMessage(char* n) override { strcpy_s(n, 124, "fake device is off"); }
    ASIOError getChannels(ASIOInt32* i, ASIOInt32* o) override { *i = cfg.inputs; *o = cfg.outputs; return ASE_OK; }
    ASIOError getLatencies(ASIOInt32* i, ASIOInt32* o) override { const int n = frames_ ? frames_ : 256; *i = cfg.inputLatency + n; *o = cfg.outputLatency + n; return ASE_OK; }
    ASIOError getBufferSize(ASIOInt32* a, ASIOInt32* b, ASIOInt32* c, ASIOInt32* d) override { *a = 16; *b = 2048; *c = 256; *d = -1; return ASE_OK; }
    ASIOError canSampleRate(ASIOSampleRate r) override { for (double x : cfg.rates) if (x == r) return ASE_OK; return ASE_NoClock; }
    ASIOError getSampleRate(ASIOSampleRate* r) override { *r = cfg.rate; return ASE_OK; }
    ASIOError setSampleRate(ASIOSampleRate r) override { if (canSampleRate(r) != ASE_OK) return ASE_NoClock; cfg.rate = r; return ASE_OK; }
    ASIOError getClockSources(ASIOClockSource*, ASIOInt32*) override { return ASE_NotPresent; }
    ASIOError setClockSource(ASIOInt32) override { return ASE_NotPresent; }
    ASIOError getSamplePosition(ASIOSamples*, ASIOTimeStamp*) override { return ASE_SPNotAdvancing; }
    ASIOError getChannelInfo(ASIOChannelInfo* i) override {
        i->type = ASIOSTInt32LSB; i->channelGroup = 0; i->isActive = ASIOFalse;
        sprintf_s(i->name, "%s %d", i->isInput ? "In" : "Out", i->channel + 1);
        return ASE_OK;
    }
    ASIOError createBuffers(ASIOBufferInfo* infos, ASIOInt32 n, ASIOInt32 frames, ASIOCallbacks* cb) override {
        frames_ = frames; cb_ = cb; memory_.assign(n * 2, std::vector<int32_t>(frames)); info_.assign(infos, infos + n);
        for (int i = 0; i < n; ++i) for (int h = 0; h < 2; ++h) infos[i].buffers[h] = memory_[i * 2 + h].data();
        return ASE_OK;
    }
    ASIOError disposeBuffers() override { stop(); frames_ = 0; return ASE_OK; }
    ASIOError controlPanel() override { return ASE_OK; }
    ASIOError future(ASIOInt32, void*) override { return ASE_InvalidParameter; }
    ASIOError outputReady() override { return ASE_NotPresent; }
    ASIOError start() override { run_ = true; thread_ = std::thread([this] { loop(); }); return ASE_OK; }
    ASIOError stop() override { run_ = false; if (thread_.joinable()) thread_.join(); return ASE_OK; }

private:
    void loop() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        const double real = cfg.rate * (1 + cfg.ppm * 1e-6), t0 = dad::nowSeconds() + 0.0007 * cfg.outputs;
        int half = 0;
        for (long long k = 1; run_; ++k, half ^= 1) {
            const double t = t0 + k * frames_ / real;
            const double wait = t - dad::nowSeconds();
            if (wait > 0) { LARGE_INTEGER due; due.QuadPart = -static_cast<LONGLONG>(wait * 1e7); SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE); WaitForSingleObject(timer, 100); }
            if (frozen) continue;
            for (size_t i = 0; i < info_.size(); ++i) if (info_[i].isInput)
                for (int n = 0; n < frames_; ++n) memory_[i * 2 + half][n] = static_cast<int32_t>(source(t + (n - cfg.inputLatency - frames_) / real - epoch) * 2147483000.0);
            cb_->bufferSwitch(half, ASIOTrue);
            for (size_t i = 0; i < info_.size(); ++i) if (!info_[i].isInput && info_[i].channelNum == 0)
                for (int n = 0; n < frames_; ++n) sink(t + (n + cfg.outputLatency + frames_) / real - epoch, memory_[i * 2 + half][n] / 2147483648.0);
        }
        CloseHandle(timer);
    }
    DWORD cookie_ = 0;
    int frames_ = 0;
    ASIOCallbacks* cb_ = nullptr;
    std::vector<ASIOBufferInfo> info_;
    std::vector<std::vector<int32_t>> memory_;
    std::atomic<bool> run_{false};
    std::thread thread_;
};
