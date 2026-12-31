// Latency model (all in producer frames):
//   target = producerBlock + consumerBlock + filterHalf + margin + align
// The delay is measured against the *extrapolated* producer position, which
// runs up to one producer block ahead of the data that really arrived. Hence
// a sample leaves the bridge (target - producerBlock) after it entered.
#include "bridge.h"

#include <algorithm>
#include <cstring>
#include <emmintrin.h>

namespace dad {

static double besselI0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 40; ++k) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

void Bridge::configure(const BridgeConfig& cfg) {
    cfg_ = cfg;
    nominalStep_ = cfg.producerRate / cfg.consumerRate;
    taps_ = 64;
    if (nominalStep_ > 1.001) taps_ = (static_cast<int>(std::ceil(64 * nominalStep_)) + 3) & ~3;
    target_ = cfg.producerBlock + std::ceil(cfg.consumerBlock * nominalStep_) + taps_ / 2 + 1 +
              std::ceil((cfg.marginSeconds + cfg.alignSeconds) * cfg.producerRate);
    capacity_ = 4096;
    while (capacity_ < 4 * (target_ + cfg.producerBlock)) capacity_ *= 2;
    stride_ = capacity_ + taps_;
    ring_.assign(static_cast<size_t>(stride_ * std::max(1, cfg.channels)), 0.f);
    coef_.assign(taps_, 0.f);
    buildFilter();
    written_.store(0);
    locked_ = everLocked_ = false;
    pos_ = 0;
    frac_ = 0;
    fade_ = 0;
    loop_.reset();
    sDelay_ = 0;
    sDrift_ = 0;
    sGlitches_ = 0;
    sLocked_ = false;
}

void Bridge::buildFilter() {
    const double cutoff = nominalStep_ > 1.001 ? 1.0 / nominalStep_ : 1.0;  // relative to Nyquist
    const double beta = 9.0, half = taps_ / 2.0;
    table_.resize(static_cast<size_t>(kPhases + 1) * taps_);
    std::vector<double> row(taps_);
    for (int p = 0; p <= kPhases; ++p) {
        const double frac = static_cast<double>(p) / kPhases;
        double sum = 0;
        for (int k = 0; k < taps_; ++k) {
            const double x = k - (taps_ / 2 - 1) - frac;
            const double u = x / half;
            const double window = u * u >= 1 ? 0 : besselI0(beta * std::sqrt(1 - u * u)) / besselI0(beta);
            const double a = kPi * x * cutoff;
            row[k] = (std::fabs(a) < 1e-12 ? 1.0 : std::sin(a) / a) * window;
            sum += row[k];
        }
        for (int k = 0; k < taps_; ++k) table_[static_cast<size_t>(p) * taps_ + k] = static_cast<float>(row[k] / sum);
    }
}

void Bridge::write(const float* const* src, int frames) {
    const int64_t w = written_.load(std::memory_order_relaxed);
    const int64_t start = w & (capacity_ - 1);
    const int64_t first = std::min<int64_t>(frames, capacity_ - start);
    for (int c = 0; c < cfg_.channels; ++c) {
        float* base = ring_.data() + c * stride_;
        std::memcpy(base + start, src[c], first * sizeof(float));
        std::memcpy(base, src[c] + first, (frames - first) * sizeof(float));
        // Mirror the head past the end so the filter always reads contiguously.
        if (start < taps_) std::memcpy(base + capacity_ + start, base + start, std::min<int64_t>(taps_ - start, first) * sizeof(float));
        if (first < frames) std::memcpy(base + capacity_, base, std::min<int64_t>(taps_, frames - first) * sizeof(float));
    }
    written_.store(w + frames, std::memory_order_release);
}

void Bridge::silence(float* const* dst, int frames) const {
    for (int c = 0; c < cfg_.channels; ++c) std::memset(dst[c], 0, frames * sizeof(float));
}

bool Bridge::relock(const ClockSnapshot& p, double now) {
    if (p.callbacks < 16) return false;
    const double start = p.frames + (now - p.time) * p.rate - target_;
    if (start < taps_) return false;
    pos_ = static_cast<int64_t>(start);
    frac_ = start - static_cast<double>(pos_);
    fade_ = kFadeFrames;
    loop_.restart();
    locked_ = everLocked_ = true;
    return true;
}

void Bridge::read(float* const* dst, int frames, const ClockSnapshot& p, double now, double rawNow) {
    const double stale = std::max(0.050, 8.0 * cfg_.producerBlock / cfg_.producerRate);
    if (p.callbacks == 0 || rawNow - p.lastSeen > stale) {
        locked_ = false;
        sLocked_.store(false, std::memory_order_relaxed);
        silence(dst, frames);
        return;
    }
    if (!locked_ && !relock(p, now)) {
        silence(dst, frames);
        return;
    }

    double delay = p.frames + (now - p.time) * p.rate - (static_cast<double>(pos_) + frac_);
    double error = delay - target_;
    double step = nominalStep_ * (1 + loop_.update(error / p.rate, frames / cfg_.consumerRate));

    const int64_t available = written_.load(std::memory_order_acquire);
    const int64_t lastNeeded = pos_ + static_cast<int64_t>(frac_ + step * frames) + taps_ / 2;
    const bool underrun = lastNeeded >= available;
    const bool overrun = available - (pos_ - taps_ / 2) > capacity_ - 2 * cfg_.producerBlock ||
                         std::fabs(error) > 2.0 * cfg_.producerBlock + target_;
    if (underrun || overrun) {
        sGlitches_.fetch_add(1, std::memory_order_relaxed);
        locked_ = false;
        sLocked_.store(false, std::memory_order_relaxed);
        silence(dst, frames);
        return;
    }

    const int64_t mask = capacity_ - 1;
    const int offset = taps_ / 2 - 1;
    for (int n = 0; n < frames; ++n) {
        const double phase = frac_ * kPhases;
        const int index = static_cast<int>(phase);
        const __m128 mix = _mm_set1_ps(static_cast<float>(phase - index));
        const float* a = table_.data() + static_cast<size_t>(index) * taps_;
        const float* b = a + taps_;
        for (int k = 0; k < taps_; k += 4) {
            const __m128 va = _mm_loadu_ps(a + k);
            _mm_storeu_ps(&coef_[k], _mm_add_ps(va, _mm_mul_ps(mix, _mm_sub_ps(_mm_loadu_ps(b + k), va))));
        }
        const int64_t s = (pos_ - offset) & mask;
        for (int c = 0; c < cfg_.channels; ++c) {
            const float* x = ring_.data() + c * stride_ + s;
            __m128 acc = _mm_setzero_ps();
            for (int k = 0; k < taps_; k += 4) acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(x + k), _mm_loadu_ps(&coef_[k])));
            acc = _mm_add_ps(acc, _mm_movehl_ps(acc, acc));
            acc = _mm_add_ss(acc, _mm_shuffle_ps(acc, acc, 1));
            dst[c][n] = _mm_cvtss_f32(acc);
        }
        frac_ += step;
        const int whole = static_cast<int>(frac_);
        pos_ += whole;
        frac_ -= whole;
    }
    for (int n = 0; fade_ > 0 && n < frames; ++n, --fade_) {
        const float g = 1.f - static_cast<float>(fade_) / kFadeFrames;
        for (int c = 0; c < cfg_.channels; ++c) dst[c][n] *= g;
    }
    sDelay_.store(delay, std::memory_order_relaxed);
    sDrift_.store(loop_.driftPpm(), std::memory_order_relaxed);
    sLocked_.store(true, std::memory_order_relaxed);
}

BridgeStats Bridge::stats() const {
    BridgeStats s;
    s.delayFrames = sDelay_.load(std::memory_order_relaxed);
    s.targetFrames = target_;
    s.driftPpm = sDrift_.load(std::memory_order_relaxed);
    s.glitches = sGlitches_.load(std::memory_order_relaxed);
    s.locked = sLocked_.load(std::memory_order_relaxed);
    return s;
}

}  // namespace dad
