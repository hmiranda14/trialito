#include "silent_device.h"

namespace dad {

static constexpr int kMinFrames = 32, kMaxFrames = 2048, kPreferredFrames = 512;
static constexpr double kLongestLag = 0.5;  // seconds; after sleep or a stall, start counting again

HRESULT SilentDevice::QueryInterface(REFIID iid, void** object) {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(iid, IID_IUnknown)) return E_NOINTERFACE;
    *object = static_cast<IUnknown*>(this);
    AddRef();
    return S_OK;
}

ULONG SilentDevice::Release() {
    const ULONG n = --refs_;
    if (n == 0) delete this;
    return n;
}

// ---------------------------------------------------------------- format

ASIOError SilentDevice::getChannels(ASIOInt32* in, ASIOInt32* out) {
    *in = inputs_;
    *out = outputs_;
    return ASE_OK;
}

ASIOError SilentDevice::getLatencies(ASIOInt32* in, ASIOInt32* out) {
    *in = *out = frames_ > 0 ? frames_ : kPreferredFrames;
    return ASE_OK;
}

ASIOError SilentDevice::getBufferSize(ASIOInt32* lo, ASIOInt32* hi, ASIOInt32* preferred, ASIOInt32* step) {
    *lo = kMinFrames;
    *hi = kMaxFrames;
    *preferred = kPreferredFrames;
    *step = -1;  // powers of two
    return ASE_OK;
}

ASIOError SilentDevice::canSampleRate(ASIOSampleRate rate) {
    for (const double r : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0})
        if (rate == r) return ASE_OK;
    return ASE_NoClock;
}

ASIOError SilentDevice::getSampleRate(ASIOSampleRate* rate) {
    *rate = rate_;
    return ASE_OK;
}

ASIOError SilentDevice::setSampleRate(ASIOSampleRate rate) {
    if (canSampleRate(rate) != ASE_OK) return ASE_NoClock;
    rate_ = rate;
    return ASE_OK;
}

ASIOError SilentDevice::getChannelInfo(ASIOChannelInfo* info) {
    if (info->channel < 0 || info->channel >= (info->isInput ? inputs_ : outputs_)) return ASE_InvalidParameter;
    info->isActive = ASIOFalse;
    info->channelGroup = 0;
    info->type = ASIOSTInt32LSB;
    strcpy_s(info->name, "Silence");
    return ASE_OK;
}

ASIOError SilentDevice::getSamplePosition(ASIOSamples* position, ASIOTimeStamp* stamp) {
    const std::lock_guard lock(positionLock_);
    if (samples_ == 0) return ASE_SPNotAdvancing;
    position->hi = static_cast<ASIOUInt32>(samples_ >> 32);
    position->lo = static_cast<ASIOUInt32>(samples_);
    stamp->hi = static_cast<ASIOUInt32>(nanoseconds_ >> 32);
    stamp->lo = static_cast<ASIOUInt32>(nanoseconds_);
    return ASE_OK;
}

// ---------------------------------------------------------------- running

ASIOError SilentDevice::createBuffers(ASIOBufferInfo* infos, ASIOInt32 count, ASIOInt32 frames, ASIOCallbacks* callbacks) {
    if (frames < kMinFrames || frames > kMaxFrames) return ASE_InvalidMode;
    disposeBuffers();
    frames_ = frames;
    callbacks_ = callbacks;
    memory_.assign(static_cast<size_t>(count) * 2, std::vector<int32_t>(frames));
    for (int i = 0; i < count; ++i)
        for (int half = 0; half < 2; ++half) infos[i].buffers[half] = memory_[static_cast<size_t>(i) * 2 + half].data();
    return ASE_OK;
}

ASIOError SilentDevice::disposeBuffers() {
    stop();
    memory_.clear();
    callbacks_ = nullptr;
    frames_ = 0;
    return ASE_OK;
}

ASIOError SilentDevice::start() {
    if (!callbacks_) return ASE_InvalidMode;
    if (running_) return ASE_OK;
    samples_ = nanoseconds_ = 0;
    running_ = true;
    thread_ = std::thread([this] { loop(); });
    return ASE_OK;
}

ASIOError SilentDevice::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    return ASE_OK;
}

void SilentDevice::loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    double next = nowSeconds();
    for (int half = 0; running_; half ^= 1) {
        next += frames_ / rate_;
        const double wait = next - nowSeconds();
        if (wait > 0) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(wait * 1e7);
            if (!timer || !SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) || WaitForSingleObject(timer, INFINITE) != WAIT_OBJECT_0)
                Sleep(static_cast<DWORD>(wait * 1000) + 1);
        } else if (wait < -kLongestLag) {
            next = nowSeconds();
        }
        {
            const std::lock_guard lock(positionLock_);
            samples_ += frames_;
            nanoseconds_ = static_cast<long long>(nowSeconds() * 1e9);
        }
        if (running_) callbacks_->bufferSwitch(half, ASIOTrue);
    }
    if (timer) CloseHandle(timer);
}

}  // namespace dad
