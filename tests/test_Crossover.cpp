#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Crossover.h>
#include "AliasMetric.h"
#include <cmath>
#include <cstdint>
#include <vector>

using Catch::Matchers::WithinAbs;
using ideath::Crossover;

// Threshold derivations used throughout this file
// -----------------------------------------------
// Analytic digital response.  Each split is a Butterworth² (LR4) designed
// through the prewarped bilinear transform, so with Ω = tan(πf/sr) /
// tan(πfc/sr) the digital magnitudes are exactly
//   |LP| = 1 / (1 + Ω⁴),   |HP| = Ω⁴ / (1 + Ω⁴),   |AP| = 1,
// and low + high (2 bands) or low + mid + high (3 bands) is an allpass.
//
// Tolerance 0.01 dB (1.2e−3 relative) for every magnitude below.  The
// float filters are exact LTI systems whose coefficients a1…a3 are rounded
// by ε = 6e−8 relative; a pole at radius 1 − O(g) magnifies a coefficient
// error by ≈ 1/g, g = tan(πfc/sr) — 3.3e−3 at the lowest split tested
// (50 Hz) → 1.8e−5 per coefficient, × 21 coefficients in the 3-band chain
// = 3.8e−4 relative = 0.003 dB.  The sine measurement itself (float
// samples, 200-cycle single-bin DFT) adds ≈ 1e−6 relative.  State
// rounding: each update rounds values ≤ 1 (the input amplitude) by ≤ ε,
// a noise uncorrelated with the tone, injected inside a split and then
// filtered by the stages after it — which at the lowest levels measured
// (−80 to −90 dB: low at f₂, high at f₁, mid at 16 kHz) are the very
// stages that attenuate the tone, ≥ 19 dB at those frequencies.  Its
// single-bin DFT over n ≥ 600 samples is ≤ 2·σ/√n ≈ 2·(ε·0.11)/√600 =
// 5.4e−10, i.e. ≤ 1.6e−5 of a −89.5 dB band (0.0001 dB).  0.01 dB leaves
// ×3 over the sum — and is 10× under the ≈ 0.1 dB a listener can resolve.

namespace {

constexpr float kSr = 48000.0f;

double omega(double f, double fc)
{
    return std::tan(M_PI * f / kSr) / std::tan(M_PI * fc / kSr);
}
double lpDb(double f, double fc)
{
    const double w = omega(f, fc);
    return -20.0 * std::log10(1.0 + w * w * w * w);
}
double hpDb(double f, double fc)
{
    const double w = omega(f, fc);
    const double w4 = w * w * w * w;
    return 20.0 * std::log10(w4 / (1.0 + w4));
}

enum class Out { Low, Mid, High, Sum };

double measureDb(Crossover& xo, Out which, double hz)
{
    xo.reset();
    const double g = alias_metric::sineGain(
        [&](float x) {
            const auto b = xo.process(x);
            switch (which)
            {
                case Out::Low:  return b.low;
                case Out::Mid:  return b.mid;
                case Out::High: return b.high;
                case Out::Sum:  break;
            }
            return b.low + b.mid + b.high;
        },
        hz, kSr, 1.0);
    return 20.0 * std::log10(g);
}

Crossover make(int bands, float f1, float f2)
{
    Crossover xo;
    xo.prepare(kSr);
    xo.setBandCount(bands);
    xo.setFrequencies(f1, f2);
    return xo;
}

std::vector<double> logFrequencies()
{
    std::vector<double> f;
    for (int i = 0; i <= 30; ++i)
        f.push_back(20.0 * std::pow(1000.0, i / 30.0)); // 20 Hz … 20 kHz
    return f;
}

} // namespace

TEST_CASE("Crossover: defaults", "[crossover]")
{
    Crossover xo;
    REQUIRE(xo.getBandCount() == 3);
    REQUIRE(xo.getLowFrequency() == 200.0f);
    REQUIRE(xo.getHighFrequency() == 2000.0f);
    const auto b = xo.process(0.0f);
    // Silence in: only the 1e−25 denormal guard reaches the outputs.
    REQUIRE(std::fabs(b.low) < 1e-20f);
    REQUIRE(std::fabs(b.mid) < 1e-20f);
    REQUIRE(std::fabs(b.high) < 1e-20f);
}

TEST_CASE("Crossover: the bands sum to flat magnitude", "[crossover]")
{
    struct Case { int bands; float f1, f2; };
    for (const Case c : { Case{ 2, 50.0f, 0.0f }, Case{ 2, 1000.0f, 0.0f }, Case{ 2, 12000.0f, 0.0f },
                          Case{ 3, 200.0f, 2000.0f }, Case{ 3, 50.0f, 15000.0f },
                          Case{ 3, 800.0f, 1000.0f }, Case{ 3, 3000.0f, 3000.0f } })
    {
        auto xo = make(c.bands, c.f1, c.f2 > 0.0f ? c.f2 : c.f1);
        for (double hz : logFrequencies())
        {
            INFO("bands " << c.bands << " f1 " << c.f1 << " f2 " << c.f2 << " hz " << hz);
            REQUIRE_THAT(measureDb(xo, Out::Sum, hz), WithinAbs(0.0, 0.01));
        }
    }
}

TEST_CASE("Crossover: 2-band, each band −6.02 dB at the crossover", "[crossover]")
{
    // |LP(fc)| = |HP(fc)| = 1/2 → 20·log10(1/2) = −6.0206 dB.
    for (float fc : { 100.0f, 1000.0f, 8000.0f })
    {
        auto xo = make(2, fc, fc);
        REQUIRE_THAT(measureDb(xo, Out::Low, fc), WithinAbs(-6.0206, 0.01));
        REQUIRE_THAT(measureDb(xo, Out::High, fc), WithinAbs(-6.0206, 0.01));
        // The 2-band form has no mid.
        xo.reset();
        for (int i = 0; i < 256; ++i)
            REQUIRE(xo.process(std::sin(0.1f * i)).mid == 0.0f);
    }
}

TEST_CASE("Crossover: 3-band levels at both crossovers", "[crossover]")
{
    // low = LP₁·AP₂, mid = HP₁·LP₂, high = HP₁·HP₂ (analytic, header).  At
    // f₁ the low band is exactly −6.02 dB and the mid −6.02 dB plus LP₂(f₁);
    // at f₂ high is −6.02 dB plus HP₁(f₂).  With f₂ = 10·f₁ the neighbour
    // factors are ≤ 0.001 dB, so every band is −6.02 dB at its crossover.
    const double f1 = 200.0, f2 = 2000.0;
    auto xo = make(3, static_cast<float>(f1), static_cast<float>(f2));
    for (double f : { f1, f2 })
    {
        INFO("at " << f);
        REQUIRE_THAT(measureDb(xo, Out::Low, f), WithinAbs(lpDb(f, f1), 0.01));
        REQUIRE_THAT(measureDb(xo, Out::Mid, f), WithinAbs(hpDb(f, f1) + lpDb(f, f2), 0.01));
        REQUIRE_THAT(measureDb(xo, Out::High, f), WithinAbs(hpDb(f, f1) + hpDb(f, f2), 0.01));
    }
    REQUIRE_THAT(measureDb(xo, Out::Low, f1), WithinAbs(-6.0206, 0.01));
    REQUIRE_THAT(measureDb(xo, Out::Mid, f1), WithinAbs(-6.0206, 0.01));
    REQUIRE_THAT(measureDb(xo, Out::Mid, f2), WithinAbs(-6.0206, 0.01));
    REQUIRE_THAT(measureDb(xo, Out::High, f2), WithinAbs(-6.0206, 0.01));
}

TEST_CASE("Crossover: 24 dB/oct slopes", "[crossover]")
{
    // An octave two octaves past the split, where 1 + Ω⁴ ≈ Ω⁴: the analytic
    // slope is −80·log10(Ω(2f)/Ω(f)) − (the +1 terms), = −24.15 dB for the
    // LP (fc 200 Hz, 800 → 1600 Hz; the bilinear warp makes Ω step by
    // 2.005, not 2) and −24.06 dB for the HP (fc 2 kHz, 500 → 250 Hz).
    // Each slope must match its analytic value within 2 × 0.01 dB (two
    // measurements) and be 24 dB/oct within the warp's 0.2 dB.
    {
        auto xo = make(2, 200.0f, 200.0f);
        const double slope = measureDb(xo, Out::Low, 1600.0) - measureDb(xo, Out::Low, 800.0);
        const double expected = lpDb(1600.0, 200.0) - lpDb(800.0, 200.0);
        REQUIRE_THAT(slope, WithinAbs(expected, 0.02));
        REQUIRE_THAT(slope, WithinAbs(-24.0, 0.2));
    }
    {
        auto xo = make(2, 2000.0f, 2000.0f);
        const double slope = measureDb(xo, Out::High, 250.0) - measureDb(xo, Out::High, 500.0);
        const double expected = hpDb(250.0, 2000.0) - hpDb(500.0, 2000.0);
        REQUIRE_THAT(slope, WithinAbs(expected, 0.02));
        REQUIRE_THAT(slope, WithinAbs(-24.0, 0.2));
    }
    // 3-band mid band.  Upper side (8 → 16 kHz) only against the analytic
    // value: near Nyquist the bilinear warp steepens it to −38 dB/oct.
    // Lower side (50 → 25 Hz) far from the warp: 24 dB/oct within 0.2 dB.
    {
        auto xo = make(3, 200.0f, 2000.0f);
        const double up = measureDb(xo, Out::Mid, 16000.0) - measureDb(xo, Out::Mid, 8000.0);
        const double upExpected = hpDb(16000.0, 200.0) + lpDb(16000.0, 2000.0)
                                  - hpDb(8000.0, 200.0) - lpDb(8000.0, 2000.0);
        REQUIRE_THAT(up, WithinAbs(upExpected, 0.02));
        const double down = measureDb(xo, Out::Mid, 25.0) - measureDb(xo, Out::Mid, 50.0);
        const double downExpected = hpDb(25.0, 200.0) + lpDb(25.0, 2000.0)
                                    - hpDb(50.0, 200.0) - lpDb(50.0, 2000.0);
        REQUIRE_THAT(down, WithinAbs(downExpected, 0.02));
        REQUIRE_THAT(down, WithinAbs(-24.0, 0.2));
    }
}

TEST_CASE("Crossover: frequencies moved every block stay stable", "[crossover]")
{
    // 10 s of white noise with both splits jumping to random frequencies
    // (20 Hz … 20 kHz, log-uniform) every 64 samples.  Stability means no
    // growth: under i.i.d. modulation the band statistics are stationary,
    // so the RMS of each band over the last second must stay within +6 dB
    // of the first second (750 independent blocks a second put the RMS
    // estimate within a few percent; growth from an unstable update would
    // be exponential), and every sample finite.
    for (int bands : { 2, 3 })
    {
        Crossover xo;
        xo.prepare(kSr);
        xo.setBandCount(bands);
        uint32_t s = 0x1234567u;
        auto rnd = [&s] { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s * (1.0f / 4294967296.0f); };
        double first[4] = {}, last[4] = {};
        bool finite = true;
        const int n = 10 * 48000;
        for (int i = 0; i < n; ++i)
        {
            if (i % 64 == 0)
                xo.setFrequencies(20.0f * std::pow(1000.0f, rnd()), 20.0f * std::pow(1000.0f, rnd()));
            const auto b = xo.process(2.0f * rnd() - 1.0f);
            const float v[4] = { b.low, b.mid, b.high, b.low + b.mid + b.high };
            for (int k = 0; k < 4; ++k)
            {
                finite = finite && std::isfinite(v[k]);
                if (i < 48000)
                    first[k] += v[k] * v[k];
                else if (i >= n - 48000)
                    last[k] += v[k] * v[k];
            }
        }
        REQUIRE(finite);
        for (int k = 0; k < 4; ++k)
        {
            if (bands == 2 && k == 1)
                continue;
            INFO("bands " << bands << " out " << k << " first " << first[k] << " last " << last[k]);
            REQUIRE(last[k] <= 4.0 * first[k]); // power ×4 = +6 dB
        }
    }
}

TEST_CASE("Crossover: parameter clamping", "[crossover]")
{
    Crossover xo;
    xo.prepare(kSr);
    xo.setLowFrequency(1.0f);
    REQUIRE(xo.getLowFrequency() == Crossover::kMinFrequency);
    xo.setLowFrequency(1e6f);
    REQUIRE(xo.getLowFrequency() == 0.45f * kSr);
    // Upper below lower → raised to the lower.
    xo.setFrequencies(3000.0f, 500.0f);
    REQUIRE(xo.getHighFrequency() == 3000.0f);
    xo.setBandCount(1);
    REQUIRE(xo.getBandCount() == 2);
    xo.setBandCount(9);
    REQUIRE(xo.getBandCount() == 3);
}

TEST_CASE("Crossover: reset returns to the initial state", "[crossover]")
{
    auto fresh = make(3, 300.0f, 3000.0f);
    auto used = make(3, 300.0f, 3000.0f);
    for (int i = 0; i < 5000; ++i)
        used.process(std::sin(0.03f * i));
    used.reset();
    for (int i = 0; i < 2000; ++i)
    {
        const float x = std::sin(0.07f * i) * 0.8f;
        const auto a = fresh.process(x);
        const auto b = used.process(x);
        REQUIRE(a.low == b.low);
        REQUIRE(a.mid == b.mid);
        REQUIRE(a.high == b.high);
    }
}

TEST_CASE("Crossover: silence decays to the denormal guard level", "[crossover]")
{
    // 10 s: a burst, then silence.  The slowest pole (20 Hz split) decays
    // with τ = 1/(ζ·2π·20 Hz) = 11 ms, so after 9 s only the 1e−25 DC
    // guard's steady state is left: a stage's s₂ settles at
    // 1e−25·(1 + g + k)/(2g) ≈ 9e−23 at g = 1.3e−3, and the three stages of
    // a chain add a few of those (2.4e−22 measured at this split); 1e−15
    // (−300 dB) bounds it with seven orders of room.
    auto xo = make(3, 20.0f, 20000.0f);
    float peak = 0.0f;
    for (int i = 0; i < 10 * 48000; ++i)
    {
        const auto b = xo.process(i < 4800 ? std::sin(0.05f * i) : 0.0f);
        if (i >= 48000)
            peak = std::max({ peak, std::fabs(b.low), std::fabs(b.mid), std::fabs(b.high) });
    }
    REQUIRE(peak < 1e-15f);
}

namespace {

// Reference 2nd-order allpass in double: the bilinear image of
// (s² − √2·s + 1) / (s² + √2·s + 1) prewarped to fc, written as a biquad —
// independent of the SVF form the library uses.
struct RefAllpass
{
    double b0, b1, b2, a1, a2;
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    RefAllpass(double fc, double sr)
    {
        const double K = std::tan(M_PI * fc / sr);
        const double r = std::sqrt(2.0) * K;
        const double a0 = 1.0 + r + K * K;
        b0 = (1.0 - r + K * K) / a0;
        b1 = (2.0 * K * K - 2.0) / a0;
        b2 = 1.0;
        a1 = b1;
        a2 = b0;
    }
    double tick(double x)
    {
        const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        return y;
    }
};

std::vector<float> noise(int n)
{
    std::vector<float> x(static_cast<size_t>(n));
    uint32_t s = 0x1234567u;
    for (auto& v : x)
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        v = static_cast<float>(s) / 4294967296.0f * 2.0f - 1.0f;
    }
    return x;
}

} // namespace

TEST_CASE("Crossover: the band sum is the allpass waveform, not just its magnitude", "[crossover]")
{
    // low + mid + high = AP₂·AP₁·x (2 bands: AP₁·x) sample by sample,
    // against a double biquad reference.  By Parseval the RMS of the
    // difference is ≤ max_f |ΔH(f)| · RMS(x); the float filters' transfer
    // error is ≤ 3.8e−4 relative at the lowest split (file header; less at
    // these splits, whose g is larger), + state rounding ≈ 1e−7.
    // Tolerance 1e−3 of RMS(x): ×2.6 over that.  A sign flip of every band
    // gives 2, a missing allpass on the low band ≈ 1.
    const auto x = noise(48000);
    struct Case { int bands; float f1, f2; };
    for (auto c : { Case{ 3, 200.0f, 2000.0f }, Case{ 3, 60.0f, 9000.0f }, Case{ 2, 1000.0f, 1000.0f } })
    {
        auto xo = make(c.bands, c.f1, c.f2);
        RefAllpass ap1(c.f1, kSr), ap2(c.f2, kSr);
        double err = 0.0, ref = 0.0;
        for (float v : x)
        {
            const auto b = xo.process(v);
            double r = ap1.tick(v);
            if (c.bands == 3)
                r = ap2.tick(r);
            const double d = static_cast<double>(b.low) + b.mid + b.high - r;
            err += d * d;
            ref += static_cast<double>(v) * v;
        }
        INFO("bands " << c.bands << " " << c.f1 << " / " << c.f2);
        REQUIRE(std::sqrt(err / ref) < 1e-3);
    }
}

TEST_CASE("Crossover: prepare at a new sample rate re-derives and re-clamps", "[crossover]")
{
    // 2 bands at 1 kHz, moved from 48 to 96 kHz: the low band is the
    // analytic −6.0206 dB at the split at the new rate (tolerance as the
    // file header).  Coefficients kept from 48 kHz would put the split at
    // 2 kHz: low(1 kHz) = −0.26 dB.
    Crossover xo;
    xo.prepare(48000.0f);
    xo.setBandCount(2);
    xo.setFrequencies(1000.0f, 1000.0f);
    xo.prepare(96000.0f);
    const double g = alias_metric::sineGain([&](float x) { return xo.process(x).low; }, 1000.0, 96000.0, 1.0);
    REQUIRE_THAT(20.0 * std::log10(g), WithinAbs(-6.0206, 0.01));

    // Set at 96 kHz above 48 kHz's ceiling, then prepared at 48 kHz: held
    // at 0.45·48000 = 21600 Hz; prepared at 96 kHz again, the requested
    // 30 kHz is back.
    xo.setFrequencies(200.0f, 30000.0f);
    REQUIRE(xo.getHighFrequency() == 30000.0f);
    xo.prepare(48000.0f);
    REQUIRE(xo.getHighFrequency() == 0.45f * 48000.0f);
    xo.prepare(96000.0f);
    REQUIRE(xo.getHighFrequency() == 30000.0f);
}

TEST_CASE("Crossover: a default-constructed instance runs at 44.1 kHz", "[crossover]")
{
    // No prepare(): defaults 3 bands, 200 Hz / 2 kHz at 44.1 kHz.  The low
    // band at 200 Hz is |LP₁(f₁)|·|AP₂| = −6.0206 dB (tolerance as the file
    // header), the high band at 2 kHz likewise.
    for (Out which : { Out::Low, Out::High })
    {
        Crossover xo;
        const double hz = which == Out::Low ? 200.0 : 2000.0;
        const double g = alias_metric::sineGain(
            [&](float x) {
                const auto b = xo.process(x);
                return which == Out::Low ? b.low : b.high;
            },
            hz, 44100.0, 1.0);
        REQUIRE_THAT(20.0 * std::log10(g), WithinAbs(-6.0206, 0.01));
    }
}

TEST_CASE("Crossover: the upper split is stored apart from its effective value", "[crossover]")
{
    // An upper split set below the lower one acts as the lower one, but is
    // kept: lowering the lower split brings it back.
    auto xo = make(3, 3000.0f, 500.0f);
    REQUIRE(xo.getHighFrequency() == 3000.0f);
    xo.setLowFrequency(100.0f);
    REQUIRE(xo.getHighFrequency() == 500.0f);
}

TEST_CASE("Crossover: switching the band count starts from clean state", "[crossover]")
{
    // A band-count change resets every stage, so from the switch on the
    // output equals a fresh instance with that count — bit for bit.
    const auto x = noise(6000);
    auto sw = make(3, 300.0f, 3000.0f);
    auto fresh2 = make(2, 300.0f, 3000.0f);
    auto fresh3 = make(3, 300.0f, 3000.0f);
    for (size_t i = 0; i < x.size(); ++i)
    {
        if (i == 2000)
            sw.setBandCount(2);
        if (i == 4000)
            sw.setBandCount(3);
        const auto b = sw.process(x[i]);
        if (i >= 2000 && i < 4000)
        {
            const auto r = fresh2.process(x[i]);
            REQUIRE((b.low == r.low && b.mid == r.mid && b.high == r.high));
        }
        else if (i >= 4000)
        {
            const auto r = fresh3.process(x[i]);
            REQUIRE((b.low == r.low && b.mid == r.mid && b.high == r.high));
        }
    }
}
