// Clock tracking between two audio devices that run on independent crystals.
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>

namespace dad {

constexpr double kPi = 3.14159265358979323846;

// Starts at `from`, holds, then falls exponentially to `to`: lock fast, then
// filter hard so callback jitter does not reach the audio.
inline double decay(double from, double to, double elapsed, double hold, double tau) {
    const double v = elapsed < hold ? from : from * std::exp(-(elapsed - hold) / tau);
    return v > to ? v : to;
}

// Finds the value that all but one in 5000 samples stay under.
class Histogram {
public:
    explicit Histogram(double binWidth) : width_(binWidth) {}
    void reset() {
        count_ = 0;
        for (auto& b : bins_) b = 0;
    }
    void add(double value) {
        const int bin = static_cast<int>(value / width_);
        ++bins_[bin < 0 ? 0 : bin >= kBins ? kBins - 1 : bin];
        ++count_;
    }
    bool limit(long long minimumCount, double& value) const {
        if (count_ < minimumCount) return false;
        long long allowed = count_ / 5000;
        int bin = kBins - 1;
        while (bin > 0 && (allowed -= bins_[bin]) >= 0) --bin;
        value = (bin + 1) * width_;
        return true;
    }

private:
    static constexpr int kBins = 100;
    double width_;
    long long count_ = 0, bins_[kBins] = {};
};

struct ClockSnapshot {
    double time = 0;      // smoothed time of the last callback, seconds
    double frames = 0;    // total frames transferred at `time`
    double rate = 0;      // nominal frames per second
    double lastSeen = 0;  // raw time of the last callback
    int callbacks = 0;    // callbacks since the last (re)start
};

// Delay-locked loop: turns jittery callback times into a smooth timeline.
// One writer (the device's audio thread), any number of readers (seqlock).
class DeviceClock {
public:
    void reset(double nominalRate) {
        rate_ = nominalRate;
        total_ = 0;
        count_ = 0;
        raw_ = 0;
        smooth_ = 0;
        next_ = 0;
        period_ = 0;
        early_.reset();
        late_.reset();
        publish();
    }

    // Returns the smoothed time of this callback.
    double tick(double now, int frames) {
        const double nominal = frames / rate_;
        raw_ = now;
        if (count_ == 0 || std::fabs(now - next_) > 4 * nominal + 0.010) {
            count_ = 1;
            smooth_ = now;
            period_ = nominal;
            next_ = now + nominal;
            return smooth_;
        }
        const double bandwidth = decay(3.0, 0.06, count_ * nominal, 1.0, 3.0);
        double w = 2 * kPi * bandwidth * nominal;
        if (w > 0.5) w = 0.5;
        const double e = now - next_;
        smooth_ = next_;
        next_ += std::sqrt(2.0) * w * e + period_;
        period_ += w * w * e;
        if (count_ < 1 << 30) ++count_;
        if (count_ * nominal > 3) {
            const double off = now - smooth_;
            early_.add(off < 0 ? -off : 0);
            late_.add(off > 0 ? off : 0);
        }
        return smooth_;
    }

    // How early or late callbacks come around the smooth timeline, ignoring one
    // in 5000. Only call while the device is stopped. False if too little data.
    bool jitter(double& early, double& late) const {
        if (count_ == 0) return false;
        const auto enough = static_cast<long long>(10 / period_);
        return early_.limit(enough, early) && late_.limit(enough, late);
    }

    // Publishes the frame total that corresponds to the last tick().
    void advance(int frames) {
        total_ += frames;
        publish();
    }

    ClockSnapshot read() const {
        ClockSnapshot s;
        for (;;) {
            const uint32_t a = seq_.load(std::memory_order_acquire);
            if (a & 1) continue;
            s.time = pTime_.load(std::memory_order_relaxed);
            s.frames = pFrames_.load(std::memory_order_relaxed);
            s.rate = pRate_.load(std::memory_order_relaxed);
            s.lastSeen = pRaw_.load(std::memory_order_relaxed);
            s.callbacks = pCount_.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (seq_.load(std::memory_order_relaxed) == a) return s;
        }
    }

private:
    void publish() {
        const uint32_t v = seq_.load(std::memory_order_relaxed);
        seq_.store(v + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        pTime_.store(smooth_, std::memory_order_relaxed);
        pFrames_.store(total_, std::memory_order_relaxed);
        pRate_.store(rate_, std::memory_order_relaxed);
        pRaw_.store(raw_, std::memory_order_relaxed);
        pCount_.store(count_, std::memory_order_relaxed);
        seq_.store(v + 2, std::memory_order_release);
    }

    double rate_ = 48000, total_ = 0, raw_ = 0, smooth_ = 0, next_ = 0, period_ = 0;
    int count_ = 0;
    Histogram early_{100e-6}, late_{100e-6};  // up to 10 ms
    std::atomic<uint32_t> seq_{0};
    std::atomic<double> pTime_{0}, pFrames_{0}, pRate_{0}, pRaw_{0};
    std::atomic<int> pCount_{0};
};

// PI controller that steers the resampling step so the bridge delay stays
// constant. It locks fast at start and then becomes very slow, so the
// correction is far below anything audible.
class DriftLoop {
public:
    // After a dropout: keeps the learned drift and does not chase it at full speed again.
    // With a device that delivers its blocks unevenly, that caused the next dropout.
    void restart() { elapsed_ = elapsed_ < 20 ? elapsed_ : 20; }
    void reset() { elapsed_ = 0; integral_ = 0; correction_ = 0; }

    double update(double errorSeconds, double dt) {
        elapsed_ += dt;
        // Averages over an ever longer window, like a least-squares fit. USB drivers
        // deliver blocks on a 1-2 ms grid, which beats against the audio clock over
        // 10-30 s; the final bandwidth is far below that beat.
        const double hz = elapsed_ < 1 ? 0.5 : (elapsed_ < 125 ? 0.5 / elapsed_ : 0.004);
        const double wn = 2 * kPi * hz;
        integral_ = clamp(integral_ + wn * wn * errorSeconds * dt);
        correction_ = clamp(1.4142 * wn * errorSeconds + integral_);
        return correction_;
    }
    double driftPpm() const { return integral_ * 1e6; }

private:
    static double clamp(double v) { return v > 1e-3 ? 1e-3 : (v < -1e-3 ? -1e-3 : v); }
    double elapsed_ = 0, integral_ = 0, correction_ = 0;
};

}  // namespace dad
