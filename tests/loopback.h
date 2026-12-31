// Round trip meter: plays a short sweep every second on one output, finds it
// again on the inputs and compares the delay with the latency told to the DAW.
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>
#include "host.h"

struct Loopback {
    static constexpr int kSweep = 480, kWindow = 9600, kInputs = 2;
    static constexpr double kMinimumMatch = 0.7;  // 1 = the recorded shape is identical
    struct Hit { double second, delay, match, peak; };  // delay in samples
    struct Report { int sent = 0, input = -1; std::vector<Hit> hits; };

    std::vector<float> sweep = std::vector<float>(kSweep);
    std::vector<std::vector<float>> recorded;
    std::atomic<long long> position{0};
    int output = 0, pulses = 0, period = 0, inputs = 0;

    void prepare(Host& h, int out, int seconds, double levelDb) {
        output = out; pulses = seconds; period = static_cast<int>(std::lround(h.rate)); inputs = std::min(kInputs, h.in);
        const double gain = std::pow(10.0, levelDb / 20), pi = 3.14159265358979323846, low = 500, high = 8000;
        for (int n = 0; n < kSweep; ++n) {
            const double t = n / h.rate, length = kSweep / h.rate, x = std::sin(pi * (n + 0.5) / kSweep);
            sweep[n] = static_cast<float>(gain * x * x * std::sin(2 * pi * (low * t + (high - low) * t * t / (2 * length))));
        }
        recorded.assign(inputs, std::vector<float>(static_cast<size_t>(pulses) * kWindow));
        position = 0;
        Host::custom = [this](int half) { process(half); };
    }

    void process(int half) {
        Host& h = *Host::self;
        const long long start = position.load(std::memory_order_relaxed);
        for (int c = 0; c < inputs; ++c) {
            dad::toFloat(h.infos[c].buffers[half], h.channels[c].type, Host::scratch.data(), h.frames);
            for (int n = 0; n < h.frames; ++n) {
                const long long pulse = (start + n) / period, at = (start + n) % period;
                if (pulse < pulses && at < kWindow) recorded[c][static_cast<size_t>(pulse * kWindow + at)] = Host::scratch[n];
            }
        }
        for (int n = 0; n < h.frames; ++n) {
            const long long pulse = (start + n) / period, at = (start + n) % period;
            Host::scratch[n] = pulse < pulses && at < kSweep ? sweep[static_cast<size_t>(at)] : 0.f;
        }
        const int o = h.in + output;
        dad::fromFloat(Host::scratch.data(), h.infos[o].buffers[half], h.channels[o].type, h.frames);
        position.store(start + h.frames, std::memory_order_release);
    }

    // Normalised cross correlation; the sign is ignored because an input may invert.
    Hit locate(int input, int pulse) const {
        const float* x = recorded[input].data() + static_cast<size_t>(pulse) * kWindow;
        double energy = 0, own = 0;
        for (int k = 0; k < kSweep; ++k) { energy += static_cast<double>(x[k]) * x[k]; own += static_cast<double>(sweep[k]) * sweep[k]; }
        const int lags = kWindow - kSweep;
        std::vector<double> corr(lags);
        double best = 0; int at = 0;
        Hit hit{static_cast<double>(pulse), 0, 0, 0};
        for (int lag = 0; lag < lags; ++lag) {
            double sum = 0;
            for (int k = 0; k < kSweep; ++k) sum += static_cast<double>(x[lag + k]) * sweep[k];
            corr[lag] = std::fabs(sum);
            if (corr[lag] > best) { best = corr[lag]; at = lag; hit.match = corr[lag] / std::sqrt(std::max(energy, 1e-20) * own); }
            energy += static_cast<double>(x[lag + kSweep]) * x[lag + kSweep] - static_cast<double>(x[lag]) * x[lag];
        }
        hit.delay = at;
        if (at > 0 && at < lags - 1) {
            const double bend = corr[at - 1] - 2 * corr[at] + corr[at + 1];
            if (bend < 0) hit.delay += 0.5 * (corr[at - 1] - corr[at + 1]) / bend;
        }
        for (int k = 0; k < kSweep; ++k) hit.peak = std::max(hit.peak, static_cast<double>(std::fabs(x[at + k])));
        return hit;
    }

    // Call after the audio stopped. The first seconds are skipped: the clocks settle.
    Report analyse(int skip) const {
        Report best;
        const int complete = static_cast<int>(std::min<long long>(pulses, (position.load() - kWindow) / period + 1));
        for (int c = 0; c < inputs; ++c) {
            Report r; r.input = c; r.sent = std::max(0, complete - skip);
            for (int p = skip; p < complete; ++p) if (const Hit h = locate(c, p); h.match >= kMinimumMatch) r.hits.push_back(h);
            if (best.input < 0 || r.hits.size() > best.hits.size()) best = r;
        }
        return best;
    }
};
