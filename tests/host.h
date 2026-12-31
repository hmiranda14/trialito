// Minimal DAW: loads the built DLL, routes input `from` to output `to`.
#pragma once
#include <atomic>
#include <functional>
#include <string>
#include <vector>
#include "guid.h"
#include "samples.h"
#include "subdevice.h"

struct Host {
    IASIO* asio = nullptr;
    int in = 0, out = 0, frames = 0;
    double rate = 0;
    std::vector<ASIOBufferInfo> infos;
    std::vector<ASIOChannelInfo> channels;
    static inline Host* self = nullptr;
    static inline std::atomic<int> resets{0}, callbacks{0};
    static inline std::atomic<bool> async{false};
    static inline int from = 0, to = 0;
    static inline double load = 0;             // fraction of the block spent "computing"
    static inline std::vector<float> scratch, peak;
    static inline std::function<void(int)> custom;  // replaces the from -> to routing
    ASIOCallbacks cb{};
    HANDLE work = nullptr; std::thread worker; std::atomic<bool> stopWorker{false}; std::atomic<int> index{0};

    bool open(const wchar_t* dll, std::string& error) {
        self = this;
        const HMODULE m = LoadLibraryW(dll);
        if (!m) { error = "dll not found"; return false; }
        const auto get = reinterpret_cast<HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**)>(GetProcAddress(m, "DllGetClassObject"));
        IClassFactory* f = nullptr;
        if (!get || FAILED(get(CLSID_Trialito, IID_IClassFactory, reinterpret_cast<void**>(&f)))) { error = "no factory"; return false; }
        f->CreateInstance(nullptr, CLSID_Trialito, reinterpret_cast<void**>(&asio));
        if (!asio->init(GetDesktopWindow())) { char t[128] = {}; asio->getErrorMessage(t); error = t; return false; }
        asio->getChannels(&in, &out);
        asio->getSampleRate(&rate);
        return true;
    }
    static void process(int half) {
        Host& h = *self;
        const double until = dad::nowSeconds() + load * h.frames / h.rate;
        const int src = from, dst = h.in + to;
        for (int i = 0; i < h.in; ++i) {
            dad::toFloat(h.infos[i].buffers[half], h.channels[i].type, scratch.data(), h.frames);
            for (int n = 0; n < h.frames; ++n) peak[i] = std::max(peak[i], std::fabs(scratch[n]));
        }
        for (int o = h.in; o < h.in + h.out; ++o) memset(h.infos[o].buffers[half], 0, static_cast<size_t>(h.frames) * dad::bytesPerSample(h.channels[o].type));
        if (custom) custom(half);
        else if (src >= 0 && src < h.in && to >= 0 && to < h.out) {
            dad::toFloat(h.infos[src].buffers[half], h.channels[src].type, scratch.data(), h.frames);
            dad::fromFloat(scratch.data(), h.infos[dst].buffers[half], h.channels[dst].type, h.frames);
        }
        while (dad::nowSeconds() < until) YieldProcessor();
        ++callbacks;
    }
    static void onSwitch(ASIOInt32 half, ASIOBool) {
        if (async) { self->index = half; SetEvent(self->work); } else process(half);
    }
    static ASIOTime* onSwitchTime(ASIOTime*, ASIOInt32 half, ASIOBool d) { onSwitch(half, d); return nullptr; }
    static ASIOInt32 message(ASIOInt32 s, ASIOInt32 v, void*, double*) {
        if (s == kAsioResetRequest) { ++resets; return 1; }
        if (s == kAsioSelectorSupported) return v == kAsioResetRequest || v == kAsioEngineVersion;
        return s == kAsioEngineVersion ? 2 : s == kAsioSupportsTimeInfo ? 1 : 0;
    }
    bool start(int blockFrames) {
        frames = blockFrames;
        infos.clear(); channels.clear();
        for (int i = 0; i < in + out; ++i) {
            infos.push_back({i < in ? ASIOTrue : ASIOFalse, i < in ? i : i - in, {nullptr, nullptr}});
            ASIOChannelInfo c{}; c.channel = infos[i].channelNum; c.isInput = infos[i].isInput; asio->getChannelInfo(&c); channels.push_back(c);
        }
        scratch.assign(frames, 0.f); peak.assign(in + 1, 0.f);
        cb = {onSwitch, [](ASIOSampleRate) {}, message, onSwitchTime};
        resets = 0; callbacks = 0;
        asio->getSampleRate(&rate);
        if (asio->createBuffers(infos.data(), static_cast<ASIOInt32>(infos.size()), frames, &cb) != ASE_OK) return false;
        if (async) {
            stopWorker = false; work = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            worker = std::thread([this] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); while (WaitForSingleObject(work, INFINITE) == WAIT_OBJECT_0 && !stopWorker) { process(index); asio->outputReady(); } });
        }
        return asio->start() == ASE_OK;
    }
    void stop() {
        asio->stop();
        if (worker.joinable()) { stopWorker = true; SetEvent(work); worker.join(); CloseHandle(work); }
        asio->disposeBuffers();
    }
    void close() { if (asio) asio->Release(); asio = nullptr; }
};
