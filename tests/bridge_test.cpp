// Simulated time: hours of drift in seconds of CPU.
#include <algorithm>
#include <complex>
#include <random>
#include <vector>
#include "bridge.h"
#include "check.h"
#include "samples.h"
using namespace dad;

struct Case { double prodRate, consRate, ppm; int prodBlock, consBlock; double jitterMs, seconds, tone; };

static void run(const Case& k, double minSnr) {
    BridgeConfig cfg;
    cfg.channels = 2; cfg.producerRate = k.prodRate; cfg.consumerRate = k.consRate;
    cfg.producerBlock = k.prodBlock; cfg.consumerBlock = k.consBlock; cfg.marginSeconds = 0.0005;
    Bridge b; b.configure(cfg);
    DeviceClock pc, cc; pc.reset(k.prodRate); cc.reset(k.consRate);
    std::mt19937 rng(7); std::uniform_real_distribution<double> late(0, k.jitterMs / 1000);
    const double realProd = k.prodRate * (1 + k.ppm * 1e-6);
    long long pn = 0, cn = 0; double pj = late(rng), cj = late(rng);
    std::vector<float> in[2], out[2]; for (auto& v : in) v.resize(k.prodBlock); for (auto& v : out) v.resize(k.consBlock);
    std::vector<double> tail, tailTime;
    double worstDelay = 0;
    const double tailLength = 1.0;
    for (;;) {
        const double pt = (pn + 1) * k.prodBlock / realProd + pj, ct = (cn + 1) * k.consBlock / k.consRate + 0.0003 + cj;
        if (std::min(pt, ct) > k.seconds) break;
        if (pt <= ct) {
            pc.tick(pt, k.prodBlock);
            for (int i = 0; i < k.prodBlock; ++i) {
                const double t = (static_cast<double>(pn) * k.prodBlock + i) / realProd;
                in[0][i] = static_cast<float>(0.5 * std::sin(2 * kPi * k.tone * t)); in[1][i] = -in[0][i];
            }
            const float* src[2] = {in[0].data(), in[1].data()};
            b.write(src, k.prodBlock); pc.advance(k.prodBlock); ++pn; pj = late(rng);
        } else {
            const double t = cc.tick(ct, k.consBlock);
            float* dst[2] = {out[0].data(), out[1].data()};
            b.read(dst, k.consBlock, pc.read(), t, ct); cc.advance(k.consBlock);
            if (ct > k.seconds - tailLength) for (int i = 0; i < k.consBlock; ++i) { tail.push_back(out[0][i]); tailTime.push_back((static_cast<double>(cn) * k.consBlock + i) / k.consRate); }
            if (ct > 20) worstDelay = std::max(worstDelay, std::fabs(b.stats().delayFrames - b.stats().targetFrames));
            ++cn; cj = late(rng);
        }
    }
    // Sine fit over 50 ms windows: residual = distortion, noise and fast pitch modulation.
    // The phase of each window shows the slow wander of the delay.
    double noise = 0, power = 0, gain = 0, lo = 1e9, hi = -1e9;
    const size_t window = static_cast<size_t>(k.consRate / 20);
    int windows = 0;
    for (size_t w = 0; w + window <= tail.size(); w += window, ++windows) {
        double ss = 0, sc = 0, cc2 = 0, xs = 0, xc = 0;
        for (size_t i = w; i < w + window; ++i) {
            const double a = 2 * kPi * k.tone * tailTime[i], s = std::sin(a), c = std::cos(a);
            ss += s * s; sc += s * c; cc2 += c * c; xs += tail[i] * s; xc += tail[i] * c;
        }
        const double det = ss * cc2 - sc * sc, A = (xs * cc2 - xc * sc) / det, B = (xc * ss - xs * sc) / det;
        for (size_t i = w; i < w + window; ++i) { const double a = 2 * kPi * k.tone * tailTime[i]; const double r = tail[i] - A * std::sin(a) - B * std::cos(a); noise += r * r; }
        power += (A * A + B * B) / 2 * window; gain = std::sqrt(A * A + B * B) / 0.5;
        const double phase = std::atan2(B, A); lo = std::min(lo, phase); hi = std::max(hi, phase);
    }
    const double snr = 10 * std::log10(power / noise);
    const double wander = (hi - lo) / (2 * kPi * k.tone) * 1e6;
    const auto st = b.stats();
    printf("%6.0f->%6.0f %+5.0f ppm blocks %4d/%4d jitter %.2f ms tone %5.0f: added %.2f ms\n", k.prodRate, k.consRate, k.ppm, k.prodBlock, k.consBlock, k.jitterMs, k.tone, b.addedSeconds() * 1000);
    CHECK(st.glitches == 0 && st.locked, "  no dropouts in %.0f s (glitches %d)", k.seconds, st.glitches);
    CHECK(std::fabs(st.driftPpm - k.ppm) < 5, "  measured drift %.2f ppm", st.driftPpm);
    CHECK(worstDelay < 4, "  delay stays within %.2f samples of its target", worstDelay);
    CHECK(snr > minSnr, "  tone purity %.1f dB (gain %.4f)", snr, gain);
    if (hi - lo < 3) CHECK(wander < 3, "  delay wander in the last second %.2f us", wander);
}

int main() {
    run({48000, 48000, 0, 128, 128, 0, 60, 997}, 95);
    run({48000, 48000, 80, 128, 128, 0, 60, 997}, 95);
    run({48000, 48000, -80, 64, 256, 0.3, 60, 997}, 80);
    run({48000, 48000, 40, 128, 128, 0.3, 60, 997}, 80);
    run({48000, 44100, 50, 128, 128, 0, 60, 10000}, 90);
    run({44100, 48000, -50, 512, 128, 0, 60, 10000}, 90);
    run({96000, 48000, 30, 64, 128, 0, 60, 10000}, 90);
    run({48000, 96000, 30, 128, 64, 0, 60, 10000}, 90);
    run({48000, 48000, 60, 32, 32, 0.1, 1800, 997}, 80);
    for (ASIOSampleType t : {ASIOSTInt16LSB, ASIOSTInt24LSB, ASIOSTInt32LSB, ASIOSTFloat32LSB, ASIOSTFloat64LSB, ASIOSTInt32LSB24}) {
        const float x[] = {0, 0.5f, -0.5f, 1.5f, -1.5f, -1.f, 0.25f}; unsigned char raw[64]; float y[7];
        fromFloat(x, raw, t, 7); toFloat(raw, t, y, 7);
        bool ok = true; const bool isFloat = t == ASIOSTFloat32LSB || t == ASIOSTFloat64LSB;
        for (int i = 0; i < 7; ++i) ok &= std::fabs(y[i] - (isFloat ? x[i] : std::clamp(x[i], -1.f, 1.f))) < 1e-4;
        CHECK(ok, "sample format %d round trip and clipping", t);
    }
    printf("\n%d failure(s)\n", g_failures);
    return g_failures != 0;
}
