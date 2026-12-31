// Moves audio from one device's clock to the other's: lock-free ring buffer,
// windowed-sinc resampler and drift control for one direction.
#pragma once
#include <atomic>
#include <vector>

#include "clock.h"

namespace dad {

struct BridgeConfig {
    int channels = 0;
    double producerRate = 48000, consumerRate = 48000;
    int producerBlock = 0, consumerBlock = 0;
    double marginSeconds = 0;     // protection against scheduling jitter and CPU load
    double alignSeconds = 0;      // extra delay used to line up both devices
};

struct BridgeStats {
    double delayFrames = 0;       // current delay error included
    double targetFrames = 0;
    double driftPpm = 0;
    int glitches = 0;             // underruns/overruns after the first lock
    bool locked = false;
};

class Bridge {
public:
    void configure(const BridgeConfig& cfg);

    // Producer thread. `src[c]` points at `frames` float samples.
    void write(const float* const* src, int frames);
    // Consumer thread. `producer` is the other device's clock, `now` the
    // consumer's smoothed callback time, `rawNow` its unsmoothed time.
    void read(float* const* dst, int frames, const ClockSnapshot& producer, double now, double rawNow);

    // Time between a block reaching write() and the moment its first sample
    // is due in read(), minus the producer's own block. See latency notes in .cpp.
    double targetFrames() const { return target_; }
    // Latency this bridge adds on top of both devices' own latency, seconds.
    double addedSeconds() const { return (target_ - cfg_.producerBlock) / cfg_.producerRate; }
    BridgeStats stats() const;
    int channels() const { return cfg_.channels; }

private:
    static constexpr int kPhases = 512;
    static constexpr int kFadeFrames = 64;
    void buildFilter();
    void silence(float* const* dst, int frames) const;
    bool relock(const ClockSnapshot& p, double now);

    BridgeConfig cfg_;
    double nominalStep_ = 1, target_ = 0;
    int taps_ = 64;
    std::vector<float> table_;    // (kPhases + 1) * taps_
    std::vector<float> ring_;     // channels * stride_
    std::vector<float> coef_;
    int64_t capacity_ = 0, stride_ = 0;
    std::atomic<int64_t> written_{0};

    // Consumer state
    bool locked_ = false, everLocked_ = false;
    int64_t pos_ = 0;
    double frac_ = 0;
    int fade_ = 0;
    DriftLoop loop_;

    std::atomic<double> sDelay_{0}, sDrift_{0};
    std::atomic<int> sGlitches_{0};
    std::atomic<bool> sLocked_{false};
};

}  // namespace dad
