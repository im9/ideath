#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Waveshaper.h>
#include "AliasMetric.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

using Catch::Matchers::WithinAbs;
using ideath::Antialiasing;
using ideath::Waveshaper;
using Mode = ideath::Waveshaper::Mode;

// Threshold derivations used throughout this file
// -----------------------------------------------
// ε = 2⁻²⁴ ≈ 6e−8 (float relative rounding).  A float value |y| ≤ 1 is
// rounded by at most 2⁻²⁵ ≈ 3e−8 when it is stored.
//
// Small-signal response.  At drive 1 and amplitude 1e−3 both curves are
// the identity up to a relative (u/a)²/3 ≤ 2.3e−6 (tanh's cubic term at the
// smallest ceiling the tests use, a = 2^−1.4), −2e−5 dB, so each mode
// reduces to its linear part: Off 1, Adaa the two-point mean
// |H| = cos(πf/sr), Adaa2x the same at 2·sr between the halfband filters
// (pass-band ripple 2 × 8.6e−5 = 0.0015 dB, see test_Wavefolder.cpp).  The
// DC blocker (5 Hz one-pole high-pass; Asymmetric, and HardClip once biased)
// adds
// 10·log10(1 + (5/f)²) ≤ 1.1e−4 dB at f ≥ 1 kHz.  Tolerance 0.01 dB covers
// these and the float FIR rounding.
//
// Alias reduction.  Requirement, as for Wavefolder: each level of
// protection must at least halve the alias amplitude again, counted from
// the plain curve — Adaa ≥ 6 dB below Off, Adaa2x ≥ 12 dB below Off.

namespace {

constexpr float kSr = 48000.0f;

std::vector<float> sine(double hz, double amp, int n)
{
    std::vector<float> x(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        x[static_cast<size_t>(i)] = static_cast<float>(amp * std::sin(2.0 * M_PI * hz * i / kSr));
    return x;
}

// A sine of exactly `period` samples whose second half is the bit-exact
// negation of its first: x[n + period/2] = −x[n].  An odd curve then gives
// an output with the same antisymmetry, i.e. no even harmonics at all.
std::vector<float> antisymmetricSine(int period, double amp, int n)
{
    std::vector<float> half(static_cast<size_t>(period / 2));
    for (int i = 0; i < period / 2; ++i)
        half[static_cast<size_t>(i)] = static_cast<float>(amp * std::sin(2.0 * M_PI * i / period));
    std::vector<float> x(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
    {
        const int k = i % period;
        x[static_cast<size_t>(i)] = k < period / 2 ? half[static_cast<size_t>(k)]
                                                   : -half[static_cast<size_t>(k - period / 2)];
    }
    return x;
}

std::vector<float> run(Waveshaper& ws, const std::vector<float>& x)
{
    std::vector<float> y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
        y[i] = ws.process(x[i]);
    return y;
}

// |DFT bin| at harmonic k of a tone with `period` samples, over the
// `cycles` periods starting at `start` (exact bin: integer cycle count).
double harmonicAmp(const std::vector<float>& y, int start, int period, int cycles, int k)
{
    const int n = period * cycles;
    std::complex<double> acc = 0.0;
    for (int i = 0; i < n; ++i)
        acc += static_cast<double>(y[static_cast<size_t>(start + i)])
               * std::polar(1.0, -2.0 * M_PI * k * i / period);
    return 2.0 * std::abs(acc) / n;
}

Waveshaper make(Mode mode, float drive, float bias, Antialiasing aa)
{
    Waveshaper ws;
    ws.prepare(kSr);
    ws.setMode(mode);
    ws.setDrive(drive);
    ws.setBias(bias);
    ws.setAntialiasing(aa);
    return ws;
}

} // namespace

TEST_CASE("Waveshaper: defaults", "[waveshaper]")
{
    Waveshaper ws;
    REQUIRE(ws.getMode() == Mode::HardClip);
    REQUIRE(ws.getAntialiasing() == Antialiasing::Off);
    REQUIRE(ws.latencySamples() == 0.0f);
    REQUIRE(ws.process(0.0f) == 0.0f);
}

TEST_CASE("Waveshaper: Off is bit-exact with the naive curve", "[waveshaper]")
{
    // HardClip: process() returns clamp(d·x, −1, 1) itself.  Asymmetric:
    // the curve followed by the documented DC blocker, rebuilt here from
    // the same detail::DcBlocker, so the comparison is bit-for-bit.
    const auto x = sine(997.0, 1.3, 4096);
    for (float drive : { 1.0f, 3.7f, 64.0f })
    {
        auto hc = make(Mode::HardClip, drive, 0.0f, Antialiasing::Off);
        for (float v : x)
            REQUIRE(hc.process(v) == std::clamp(v * drive, -1.0f, 1.0f));

        for (float bias : { -1.0f, -0.3f, 0.0f, 0.6f })
        {
            auto as = make(Mode::Asymmetric, drive, bias, Antialiasing::Off);
            ideath::detail::DcBlocker ref;
            ref.prepare(kSr, Waveshaper::kDcCornerHz);
            for (float v : x)
            {
                const float expected = ref.process(Waveshaper::curve(Mode::Asymmetric, v, drive, bias));
                REQUIRE(as.process(v) == expected);
            }
        }
    }
}

TEST_CASE("Waveshaper: Asymmetric curve shape", "[waveshaper]")
{
    // a·tanh(u/a): slope 1 at 0 on both sides; ceilings a₊ = 2^(−2·max(b,0)),
    // a₋ = 2^(−2·max(−b,0)).  tanh(64/0.25) = 1 to float precision, so at
    // drive 64 an input of ±1 reads the ceiling itself (relative error
    // 1 − tanh(256) < 1e−200, only float rounding of a remains: 1e−7).
    for (float bias : { -1.0f, -0.5f, 0.0f, 0.5f, 1.0f })
    {
        const float aPos = std::exp2(-2.0f * std::max(bias, 0.0f));
        const float aNeg = std::exp2(-2.0f * std::max(-bias, 0.0f));
        INFO("bias " << bias);
        REQUIRE_THAT(Waveshaper::curve(Mode::Asymmetric, 1.0f, 64.0f, bias), WithinAbs(aPos, 1e-7));
        REQUIRE_THAT(Waveshaper::curve(Mode::Asymmetric, -1.0f, 64.0f, bias), WithinAbs(-aNeg, 1e-7));
        // Slope at 0: (f(h) − f(−h)) / 2h = 1 − h²·(1/a₊² + 1/a₋²)/6 + …;
        // at h = 1e−3 and a ≥ 1/4 the correction is ≤ 1e−6·32/6 = 5.3e−6.
        const float h = 1e-3f;
        const float slope = (Waveshaper::curve(Mode::Asymmetric, h, 1.0f, bias)
                             - Waveshaper::curve(Mode::Asymmetric, -h, 1.0f, bias)) / (2.0f * h);
        // + float: each value ≈ 1e−3 rounds by 6e−11, /2e−3 → 6e−8.
        REQUIRE_THAT(slope, WithinAbs(1.0, 5.4e-6));
    }
    // bias 0: exactly odd (same formula on ±u).
    for (float v : { 0.1f, 0.37f, 0.9f, 3.0f })
        REQUIRE(Waveshaper::curve(Mode::Asymmetric, -v, 5.0f, 0.0f)
                == -Waveshaper::curve(Mode::Asymmetric, v, 5.0f, 0.0f));
}

TEST_CASE("Waveshaper: small-signal response per anti-aliasing mode", "[waveshaper]")
{
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
        for (Antialiasing aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
            for (double hz : { 1000.0, 5000.0, 10000.0, 15000.0 })
            {
                auto ws = make(mode, 1.0f, 0.7f, aa);
                const double gain = 20.0 * std::log10(alias_metric::sineGain(
                    [&](float x) { return ws.process(x); }, hz, kSr, 1e-3));
                double expected = 0.0;
                if (aa == Antialiasing::Adaa)
                    expected = 20.0 * std::log10(std::cos(M_PI * hz / kSr));
                else if (aa == Antialiasing::Adaa2x)
                    expected = 20.0 * std::log10(std::cos(M_PI * hz / (2.0 * kSr)));
                INFO("mode " << static_cast<int>(mode) << " aa " << static_cast<int>(aa) << " hz " << hz);
                REQUIRE_THAT(gain, WithinAbs(expected, 0.01));
            }
}

TEST_CASE("Waveshaper: latency matches the impulse-response centroid", "[waveshaper]")
{
    // In the linear region (drive 1, impulse 1e−4) each mode is a
    // linear-phase FIR whose centroid Σn·h / Σh equals its group delay.
    // 1e−3 sample: the centroid of a float FIR rounds at ≈ 1e−6 relative.
    for (auto aa : { Antialiasing::Adaa, Antialiasing::Adaa2x })
    {
        auto ws = make(Mode::HardClip, 1.0f, 0.0f, aa);
        double num = 0.0, den = 0.0;
        for (int n = 0; n < 128; ++n)
        {
            const double y = ws.process(n == 0 ? 1e-4f : 0.0f);
            num += n * y;
            den += y;
        }
        REQUIRE_THAT(num / den, WithinAbs(ws.latencySamples(), 1e-3));
    }
}

TEST_CASE("Waveshaper: anti-aliasing reduces the alias of a high sine at high drive",
          "[waveshaper]")
{
    // 4567 Hz: high in the band, and 48000/4567 = 10.51 keeps the strong
    // low-order folds off the harmonic bins (alias_metric counts a fold
    // that lands on a harmonic as harmonic — the same bias for each mode).
    const float f0 = 4567.0f;
    const auto x = sine(f0, 0.9, alias_metric::kFftSize + alias_metric::kSkip);
    struct Case { Mode mode; float drive; float bias; };
    for (const Case c : { Case{ Mode::HardClip, 16.0f, 0.0f }, Case{ Mode::HardClip, 32.0f, 0.0f },
                          Case{ Mode::HardClip, 64.0f, 0.0f }, Case{ Mode::Asymmetric, 16.0f, 0.5f },
                          Case{ Mode::Asymmetric, 32.0f, -1.0f } })
    {
        double db[3];
        int k = 0;
        for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
        {
            auto ws = make(c.mode, c.drive, c.bias, aa);
            db[k++] = alias_metric::aliasDb(run(ws, x), f0, kSr);
        }
        INFO("mode " << static_cast<int>(c.mode) << " drive " << c.drive << " bias " << c.bias
                     << ": off " << db[0] << " adaa " << db[1] << " adaa2x " << db[2]);
        REQUIRE(db[1] <= db[0] - 6.0);
        REQUIRE(db[2] <= db[0] - 12.0);
    }
}

TEST_CASE("Waveshaper: even harmonics with bias, none without", "[waveshaper]")
{
    // 1 kHz at 48 kHz = 48 samples a period.  Measured after 1 s (DC
    // blocker transient e^(−1 s / 31.8 ms) ≈ 2e−14) over 100 periods.
    constexpr int kPeriod = 48;
    constexpr int kSettle = 48000;
    constexpr int kCycles = 100;
    const auto x = antisymmetricSine(kPeriod, 0.5, kSettle + kPeriod * kCycles);

    SECTION("bias 0: H2 ≤ −120 dB re H1 in every mode")
    {
        // The input is exactly antisymmetric and every stage is exactly odd
        // (curves evaluated on ±u by the same formula, F even, the halfband
        // FIRs linear with the same summation order), so the even
        // harmonics are 0 in exact arithmetic.  What is left is the DC
        // blocker's double → float output rounding, ≤ 3e−8 a sample: even
        // if all of it were coherent at 2 kHz it would be 3e−8 / 0.5 →
        // −144 dB re a fundamental ≥ 0.5 (drive 4 lifts it above the
        // input's 0.5).  −120 dB leaves 24 dB of that.
        for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
            for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
            {
                auto ws = make(mode, 4.0f, 0.0f, aa);
                const auto y = run(ws, x);
                const double h1 = harmonicAmp(y, kSettle, kPeriod, kCycles, 1);
                for (int k : { 2, 4, 6 })
                {
                    const double hk = harmonicAmp(y, kSettle, kPeriod, kCycles, k);
                    INFO("mode " << static_cast<int>(mode) << " aa " << static_cast<int>(aa) << " k " << k);
                    REQUIRE(20.0 * std::log10(hk / h1 + 1e-300) <= -120.0);
                }
            }
    }

    SECTION("bias ≠ 0: H2 matches the curve's even part")
    {
        // Reference: the same 48 input samples through the curve in
        // double, single-bin DFT.  The implementation differs by float
        // rounding (≈ 1e−7 relative → 1e−6 dB) and the 5 Hz high-pass,
        // whose gain at 1 and 2 kHz is −1.1e−4 / −2.7e−5 dB.  0.01 dB.
        // And the even part is not small: H2 must be within 40 dB of H1
        // (it is ≈ −20 dB here), i.e. clearly present.
        for (float bias : { 0.3f, -0.7f, 1.0f })
        {
            auto ws = make(Mode::Asymmetric, 4.0f, bias, Antialiasing::Off);
            const auto y = run(ws, x);
            const double h1 = harmonicAmp(y, kSettle, kPeriod, kCycles, 1);
            const double h2 = harmonicAmp(y, kSettle, kPeriod, kCycles, 2);

            const double aPos = std::exp2(-2.0 * std::max(static_cast<double>(bias), 0.0));
            const double aNeg = std::exp2(-2.0 * std::max(-static_cast<double>(bias), 0.0));
            std::complex<double> r1 = 0.0, r2 = 0.0;
            for (int i = 0; i < kPeriod; ++i)
            {
                const double u = 4.0 * x[static_cast<size_t>(i)];
                const double a = u >= 0.0 ? aPos : aNeg;
                const double v = a * std::tanh(u / a);
                r1 += v * std::polar(1.0, -2.0 * M_PI * i / kPeriod);
                r2 += v * std::polar(1.0, -4.0 * M_PI * i / kPeriod);
            }
            const double refDb = 20.0 * std::log10(std::abs(r2) / std::abs(r1));
            const double gotDb = 20.0 * std::log10(h2 / h1);
            INFO("bias " << bias << " ref " << refDb << " got " << gotDb);
            REQUIRE_THAT(gotDb, WithinAbs(refDb, 0.01));
            REQUIRE(gotDb >= -40.0);
        }
    }
}

TEST_CASE("Waveshaper: Asymmetric DC settles to ~0", "[waveshaper]")
{
    // 100 Hz = 480 samples a period; full bias at drive 8 puts a large DC
    // in the curve itself (checked below).  After 1 s the blocker's
    // transient is ≤ 0.4·e^(−1/0.0318) ≈ 1e−14, its double state rounds at
    // 1e−16 × 1/(1 − p) ≈ 1500 → 2e−13, and the float output rounding is
    // ≤ 3e−8 a sample — 3e−8 even if all of it had one sign.  The mean
    // over whole periods must therefore be within 1e−6 (−120 dB), 30× that.
    constexpr int kPeriod = 480;
    const auto x = sine(100.0, 0.8, 48000 + 50 * kPeriod);
    for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
        for (float bias : { 1.0f, -0.6f })
        {
            auto ws = make(Mode::Asymmetric, 8.0f, bias, aa);
            const auto y = run(ws, x);
            double mean = 0.0, rawMean = 0.0;
            for (int i = 48000; i < 48000 + 50 * kPeriod; ++i)
            {
                mean += y[static_cast<size_t>(i)];
                rawMean += Waveshaper::curve(Mode::Asymmetric, x[static_cast<size_t>(i)], 8.0f, bias);
            }
            mean /= 50 * kPeriod;
            rawMean /= 50 * kPeriod;
            INFO("aa " << static_cast<int>(aa) << " bias " << bias << " raw " << rawMean);
            // The curve's own DC: the even part (a₊ − a₋)/2 on the
            // saturated stretches; at least a tenth of it must be there
            // for the test to mean anything (it is ≈ 0.3 / 0.17).
            REQUIRE(std::fabs(rawMean) >= 0.1 * std::fabs(std::exp2(-2.0 * std::max(bias, 0.0f))
                                                       - std::exp2(-2.0 * std::max(-bias, 0.0f))) / 2.0);
            REQUIRE(std::fabs(mean) <= 1e-6);
        }
}

TEST_CASE("Waveshaper: HardClip output is continuous across the knees", "[waveshaper]")
{
    // clamp(d·x) is d-Lipschitz, so is the mean of it over an interval
    // (ADAA): two means over adjacent intervals of lengths h₁, h₂ have
    // centres (h₁ + h₂)/2 apart, so |Δy| ≤ d·(h₁ + h₂)/2; Off gives
    // |Δy| ≤ d·h.  Steps are measured on the float inputs actually fed in.
    // Rounding on top: two stored values ≤ 1 (2·3e−8) plus the product /
    // F difference in double (< 1e−12) → + 1.2e−7.  A ramp from −2/d to
    // 2/d crosses both knees; the step 1e−8 (below the 1e−7 ADAA
    // threshold, so the midpoint branch) is tried at drive 64, where it is
    // ≥ 5 ulps of the knee value 1/64.
    struct Case { float drive; float step; };
    for (const Case c : { Case{ 1.0f, 1e-3f }, Case{ 8.0f, 1e-4f }, Case{ 64.0f, 1e-5f },
                          Case{ 64.0f, 1e-8f } })
        for (auto aa : { Antialiasing::Off, Antialiasing::Adaa })
        {
            auto ws = make(Mode::HardClip, c.drive, 0.0f, aa);
            const float lo = -2.0f / c.drive;
            // Crossing a knee with 1e−8 steps needs only a window around it.
            const int n = c.step < 1e-7f ? 2000 : static_cast<int>(4.0f / c.drive / c.step);
            const float centre = c.step < 1e-7f ? 1.0f / c.drive : 0.0f;
            const float start = c.step < 1e-7f ? centre - 1000.0f * c.step : lo;
            float xPrev = start, xPrev2 = start;
            ws.process(start);
            float yPrev = ws.process(start);
            for (int i = 1; i <= n; ++i)
            {
                const float x = start + static_cast<float>(i) * c.step;
                const float y = ws.process(x);
                const double h1 = std::fabs(static_cast<double>(xPrev) - xPrev2);
                const double h2 = std::fabs(static_cast<double>(x) - xPrev);
                const double bound = aa == Antialiasing::Off ? c.drive * h2 : c.drive * 0.5 * (h1 + h2);
                INFO("drive " << c.drive << " step " << c.step << " aa " << static_cast<int>(aa) << " x " << x);
                REQUIRE(std::fabs(static_cast<double>(y) - yPrev) <= bound + 1.2e-7);
                xPrev2 = xPrev;
                xPrev = x;
                yPrev = y;
            }
        }
}

TEST_CASE("Waveshaper: output bounds", "[waveshaper]")
{
    // Header bounds: unbiased HardClip ±1 (Off / Adaa: no DC blocker);
    // with the blocker a₊ + a₋ ≤ 2 (paper: high-pass of a signal in
    // [−a₋, a₊]); Adaa2x × Σ|h| = 1.59.
    // Hot input (±4 uniform noise) at full drive pushes both curves to the
    // ceilings with sign alternations near the filter edges.  + 1e−6 for
    // float rounding of the stored output (≤ 1.2e−7 at |y| ≤ 2); at 2× the
    // FIR's own rounding (47 terms × ε × 2 ≈ 5.6e−6) sits inside the room
    // between 1.59 and the exact Σ|h| = 1.5895 (≥ 4.5e−4 × the bound).
    uint32_t s = 12345u;
    auto rnd = [&s] { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s * (1.0f / 4294967296.0f); };
    std::vector<float> x(48000);
    for (auto& v : x)
        v = 8.0f * rnd() - 4.0f;
    for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
    {
        const float k = aa == Antialiasing::Adaa2x ? 1.59f : 1.0f;
        auto hc = make(Mode::HardClip, 64.0f, 0.0f, aa);
        for (float y : run(hc, x))
            REQUIRE(std::fabs(y) <= k * 1.0f + 1e-6f);
        for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
            for (float bias : { 0.0f, 1.0f, -0.5f })
            {
                if (mode == Mode::HardClip && bias == 0.0f)
                    continue; // covered above
                auto as = make(mode, 64.0f, bias, aa);
                const float aSum = std::exp2(-2.0f * std::max(bias, 0.0f)) + std::exp2(-2.0f * std::max(-bias, 0.0f));
                for (float y : run(as, x))
                {
                    REQUIRE(std::isfinite(y));
                    REQUIRE(std::fabs(y) <= k * aSum + 1e-6f);
                }
            }
    }
}

TEST_CASE("Waveshaper: parameter clamping", "[waveshaper]")
{
    // Drive to [1, 64], bias to [−1, 1]; read through the Off curve.
    Waveshaper ws;
    ws.prepare(kSr);
    ws.setDrive(0.0f);
    REQUIRE(ws.process(0.5f) == 0.5f);         // drive 1: clamp(0.5)
    ws.setDrive(-3.0f);
    REQUIRE(ws.process(0.25f) == 0.25f);
    ws.setDrive(1000.0f);
    REQUIRE(ws.process(0.01f) == std::clamp(0.01f * 64.0f, -1.0f, 1.0f));

    auto a = make(Mode::Asymmetric, 4.0f, 5.0f, Antialiasing::Off);
    auto b = make(Mode::Asymmetric, 4.0f, 1.0f, Antialiasing::Off);
    auto c = make(Mode::Asymmetric, 4.0f, -9.0f, Antialiasing::Off);
    auto d = make(Mode::Asymmetric, 4.0f, -1.0f, Antialiasing::Off);
    for (float v : sine(440.0, 0.8, 1000))
    {
        REQUIRE(a.process(v) == b.process(v));
        REQUIRE(c.process(v) == d.process(v));
    }
}

TEST_CASE("Waveshaper: reset returns to the initial state", "[waveshaper]")
{
    const auto x = sine(1234.0, 0.9, 2000);
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
    {
        auto fresh = make(mode, 12.0f, 0.4f, Antialiasing::Adaa2x);
        const auto ref = run(fresh, x);
        auto used = make(mode, 12.0f, 0.4f, Antialiasing::Adaa2x);
        run(used, sine(300.0, 1.0, 5000));
        used.reset();
        REQUIRE(run(used, x) == ref);
    }
}

TEST_CASE("Waveshaper: per-sample drive / bias modulation and long-run stability", "[waveshaper]")
{
    // 10 s with drive swept 1 → 64 → 1 and bias −1 → 1 → −1 every 0.5 s:
    // the cached F(x₁) is recomputed after each change, so the ADAA mean
    // stays a mean of curve values — bounded as in "output bounds" (same
    // + 1e−6 rounding margin) — and finite throughout.
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
        for (auto aa : { Antialiasing::Adaa, Antialiasing::Adaa2x })
        {
            auto ws = make(mode, 1.0f, 0.0f, aa);
            const float k = aa == Antialiasing::Adaa2x ? 1.59f : 1.0f;
            const float bound = 2.0f * k; // biased: DC blocker runs in both modes
            bool finite = true;
            float peak = 0.0f;
            for (int i = 0; i < 10 * 48000; ++i)
            {
                const float t = static_cast<float>(i % 24000) / 24000.0f; // 0..1 each 0.5 s
                const float tri = 1.0f - std::fabs(2.0f * t - 1.0f);
                ws.setDrive(1.0f + 63.0f * tri);
                ws.setBias(2.0f * tri - 1.0f);
                const float y = ws.process(0.9f * std::sin(2.0f * static_cast<float>(M_PI) * 220.0f * i / kSr));
                finite = finite && std::isfinite(y);
                peak = std::max(peak, std::fabs(y));
            }
            INFO("mode " << static_cast<int>(mode) << " aa " << static_cast<int>(aa) << " peak " << peak);
            REQUIRE(finite);
            REQUIRE(peak <= bound + 1e-6f);
        }
}

TEST_CASE("Waveshaper: default construction is prepared at 44.1 kHz", "[waveshaper]")
{
    // The constructor runs prepare(44100): an instance used without
    // prepare() must match one prepared at 44.1 kHz bit for bit — the DC
    // blocker included (its coefficient is only set by prepare()).
    Waveshaper fresh;
    Waveshaper prepared;
    prepared.prepare(44100.0f);
    for (auto* w : { &fresh, &prepared })
    {
        w->setMode(Mode::Asymmetric);
        w->setDrive(8.0f);
        w->setBias(1.0f);
    }
    for (int i = 0; i < 44100; ++i)
    {
        const float x = 0.8f * std::sin(2.0f * static_cast<float>(M_PI) * 100.0f * i / 44100.0f);
        REQUIRE(fresh.process(x) == prepared.process(x));
    }
}

TEST_CASE("Waveshaper: DC blocker is the 5 Hz one-pole high-pass", "[waveshaper]")
{
    // Small signal (amplitude 1e−3, drive 1, bias 0: tanh within 3e−7
    // relative of the identity, 3e−6 dB), Off: the response is the
    // blocker's alone, the bilinear one-pole high-pass
    //   |H| = Ω / √(1 + Ω²),  Ω = tan(πf/sr) / tan(π·5/sr)
    // (−3.01 dB at 5 Hz, −0.26 dB at 20 Hz).  Settled for 1 s (31 time
    // constants) before the 200-cycle DFT.  0.01 dB: the double state
    // leaves 2e−13, the float output rounding ≈ 1e−7 relative; a corner
    // off by 10 % would move the 5 Hz point by 0.4 dB.
    for (double hz : { 5.0, 20.0, 100.0 })
    {
        auto ws = make(Mode::Asymmetric, 1.0f, 0.0f, Antialiasing::Off);
        const double gain = 20.0 * std::log10(alias_metric::sineGain(
            [&](float x) { return ws.process(x); }, hz, kSr, 1e-3, 48000));
        const double w = std::tan(M_PI * hz / kSr) / std::tan(M_PI * Waveshaper::kDcCornerHz / kSr);
        INFO("hz " << hz);
        REQUIRE_THAT(gain, WithinAbs(20.0 * std::log10(w / std::sqrt(1.0 + w * w)), 0.01));
    }
}

TEST_CASE("Waveshaper: HardClip bias sets the ceilings", "[waveshaper]")
{
    // curve(): clamp(u, −a₋, a₊) with a₊ = 2^(−2·max(b, 0)), a₋ likewise
    // for −b (header) — exact: a power of two and a min.
    for (float bias : { 0.0f, 0.5f, 1.0f, -0.25f, -1.0f })
    {
        const float aPos = std::exp2(-2.0f * std::max(bias, 0.0f));
        const float aNeg = std::exp2(-2.0f * std::max(-bias, 0.0f));
        REQUIRE(Waveshaper::curve(Mode::HardClip, 1.0f, 64.0f, bias) == aPos);
        REQUIRE(Waveshaper::curve(Mode::HardClip, -1.0f, 64.0f, bias) == -aNeg);
        REQUIRE(Waveshaper::curve(Mode::HardClip, 0.1f, 1.0f, bias) == std::min(0.1f, aPos));
    }
    // An unbiased HardClip runs no DC blocker: Off is the bare clamp, also
    // after the bias was set and moved back — once reset() or setMode().
    const auto x = sine(3001.0, 1.2, 4000);
    auto ws = make(Mode::HardClip, 9.0f, 0.7f, Antialiasing::Off);
    run(ws, x);
    ws.setBias(0.0f);
    ws.reset();
    for (float v : x)
        REQUIRE(ws.process(v) == std::clamp(9.0f * v, -1.0f, 1.0f));
}

TEST_CASE("Waveshaper: continuity with bias and dead zone", "[waveshaper]")
{
    // Both curves are 1-Lipschitz in u for any ceilings and dead zone
    // (slopes 0, 1 and tanh' ≤ 1), so d-Lipschitz in x: the bound and
    // rounding of "HardClip output is continuous across the knees" hold
    // unchanged.  The DC blocker is off so the curve is compared alone.  A
    // ramp over u ∈ [−2, 2] crosses −(a₋ + w), −w, w and a₊ + w; the 1e−8
    // step (midpoint branch) is tried across the dead-zone edge u = w.
    const float d = 8.0f, w = 0.3f;
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
        for (auto aa : { Antialiasing::Off, Antialiasing::Adaa })
            for (float step : { 1e-4f, 1e-8f })
            {
                auto ws = make(mode, d, 0.6f, aa);
                ws.setDeadZone(w);
                ws.setDcBlocking(false);
                const bool fine = step < 1e-7f;
                const float start = fine ? w / d - 1000.0f * step : -2.0f / d;
                const int n = fine ? 2000 : static_cast<int>(4.0f / d / step);
                float xPrev = start, xPrev2 = start;
                ws.process(start);
                float yPrev = ws.process(start);
                for (int i = 1; i <= n; ++i)
                {
                    const float x = start + static_cast<float>(i) * step;
                    const float y = ws.process(x);
                    const double h1 = std::fabs(static_cast<double>(xPrev) - xPrev2);
                    const double h2 = std::fabs(static_cast<double>(x) - xPrev);
                    const double bound = aa == Antialiasing::Off ? d * h2 : d * 0.5 * (h1 + h2);
                    INFO("mode " << static_cast<int>(mode) << " aa " << static_cast<int>(aa) << " x " << x);
                    REQUIRE(std::fabs(static_cast<double>(y) - yPrev) <= bound + 1.2e-7);
                    xPrev2 = xPrev;
                    xPrev = x;
                    yPrev = y;
                }
            }
}

TEST_CASE("Waveshaper: signed zero", "[waveshaper]")
{
    // Off reproduces clamp / tanh at ±0 bit for bit, sign included, also
    // inside a dead zone (u·0 keeps u's sign).
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
        for (float w : { 0.0f, 0.4f })
        {
            REQUIRE(std::signbit(Waveshaper::curve(mode, -0.0f, 4.0f, 0.0f, w)));
            REQUIRE(!std::signbit(Waveshaper::curve(mode, 0.0f, 4.0f, 0.0f, w)));
        }
    REQUIRE(std::signbit(Waveshaper::curve(Mode::HardClip, -0.05f, 4.0f, 0.0f, 0.4f)));
}

TEST_CASE("Waveshaper: HardClip DC blocker rule", "[waveshaper]")
{
    using ideath::detail::DcBlocker;
    const auto x = sine(997.0, 0.9, 6000);
    // Biased HardClip, Off: curve() then the same DcBlocker, bit for bit.
    {
        auto ws = make(Mode::HardClip, 6.0f, 0.5f, Antialiasing::Off);
        DcBlocker ref;
        ref.prepare(kSr, Waveshaper::kDcCornerHz);
        for (float v : x)
            REQUIRE(ws.process(v) == ref.process(Waveshaper::curve(Mode::HardClip, v, 6.0f, 0.5f)));
    }
    // Bias back to 0 without reset: the blocker keeps running from its
    // state (no step) — the output stays curve() through the same blocker.
    {
        auto ws = make(Mode::HardClip, 6.0f, 0.5f, Antialiasing::Off);
        DcBlocker ref;
        ref.prepare(kSr, Waveshaper::kDcCornerHz);
        for (size_t i = 0; i < x.size(); ++i)
        {
            const float b = i < 3000 ? 0.5f : 0.0f;
            ws.setBias(b);
            REQUIRE(ws.process(x[i]) == ref.process(Waveshaper::curve(Mode::HardClip, x[i], 6.0f, b)));
        }
    }
    // A mode change (or reset) at bias 0 clears the rule: bare clamp again.
    {
        auto ws = make(Mode::Asymmetric, 6.0f, 0.5f, Antialiasing::Off);
        run(ws, x);
        ws.setBias(0.0f);
        ws.setMode(Mode::HardClip);
        for (float v : x)
            REQUIRE(ws.process(v) == std::clamp(6.0f * v, -1.0f, 1.0f));
    }
    // setDcBlocking(false) then true: the blocker restarts from a cleared
    // state, as a fresh biased instance's does.
    {
        auto ws = make(Mode::HardClip, 6.0f, 0.5f, Antialiasing::Off);
        run(ws, x);
        ws.setDcBlocking(false);
        ws.setDcBlocking(true);
        auto fresh = make(Mode::HardClip, 6.0f, 0.5f, Antialiasing::Off);
        for (float v : x)
            REQUIRE(ws.process(v) == fresh.process(v));
    }
}

TEST_CASE("Waveshaper: dead zone", "[waveshaper]")
{
    // curve(u) = 0 for |u| ≤ w, then the curve of |u| − w (header): exact
    // for HardClip (a subtraction and a min); odd at bias 0 (no DC).
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
    {
        REQUIRE(Waveshaper::curve(mode, 0.3f, 1.0f, 0.0f, 0.3f) == 0.0f);
        REQUIRE(Waveshaper::curve(mode, -0.29f, 1.0f, 0.0f, 0.3f) == 0.0f);
        const float shifted = 0.7f - 0.3f; // the float the curve computes
        REQUIRE(Waveshaper::curve(mode, 0.7f, 1.0f, 0.0f, 0.3f) == Waveshaper::curve(mode, shifted, 1.0f, 0.0f));
        REQUIRE(Waveshaper::curve(mode, -0.7f, 1.0f, 0.0f, 0.3f) == -Waveshaper::curve(mode, shifted, 1.0f, 0.0f));
    }
    // ADAA: the antiderivative stays continuous across the dead-zone edges,
    // so a slow ramp through them gives the mean of the curve over each
    // step.  For a linear ramp of step h the mean over a step lies between
    // the curve's values at its ends (the curve is monotonic), so the
    // output must too, up to the float rounding of the quotient: F is
    // ≤ |x| + 1 in double (ε 1.1e−16 → ≤ 2.2e−16 per F) over |Δx| = h:
    // 5e−16·2 / 1e−4 ≈ 1e−11, far below float spacing; allowance 1e−6.
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
    {
        Waveshaper ws;
        ws.prepare(kSr);
        ws.setMode(mode);
        ws.setDrive(4.0f);
        ws.setDeadZone(0.5f);
        ws.setDcBlocking(false);
        ws.setAntialiasing(Antialiasing::Adaa);
        const float h = 1e-4f;
        float xPrev = -0.5f;
        ws.process(xPrev);
        for (int i = 1; i <= 10000; ++i)
        {
            const float xv = -0.5f + h * static_cast<float>(i);
            const float y = ws.process(xv);
            const float c0 = Waveshaper::curve(mode, xPrev, 4.0f, 0.0f, 0.5f);
            const float c1 = Waveshaper::curve(mode, xv, 4.0f, 0.0f, 0.5f);
            REQUIRE(y >= std::min(c0, c1) - 1e-6f);
            REQUIRE(y <= std::max(c0, c1) + 1e-6f);
            xPrev = xv;
        }
    }
    // Clamped to [0, 1].
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
    {
        auto a = make(mode, 4.0f, 0.0f, Antialiasing::Off);
        auto b = make(mode, 4.0f, 0.0f, Antialiasing::Off);
        a.setDeadZone(3.0f);
        b.setDeadZone(1.0f);
        auto c = make(mode, 4.0f, 0.0f, Antialiasing::Off);
        c.setDeadZone(-1.0f);
        auto d = make(mode, 4.0f, 0.0f, Antialiasing::Off);
        for (float v : sine(440.0, 0.8, 1000))
        {
            REQUIRE(a.process(v) == b.process(v));
            REQUIRE(c.process(v) == d.process(v));
        }
    }
}

TEST_CASE("Waveshaper: setDcBlocking(false) outputs the curve", "[waveshaper]")
{
    // Off without the blocker is curve() itself, bit for bit, biased or not.
    const auto x = sine(997.0, 0.9, 4000);
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
    {
        auto ws = make(mode, 8.0f, 0.6f, Antialiasing::Off);
        ws.setDcBlocking(false);
        for (float v : x)
            REQUIRE(ws.process(v) == Waveshaper::curve(mode, v, 8.0f, 0.6f));
    }
}

TEST_CASE("Waveshaper: switching mode or anti-aliasing mid-stream", "[waveshaper]")
{
    const auto x = sine(1777.0, 0.9, 6000);
    const size_t at = 2500;
    // setMode keeps the ADAA memory and halfband histories and re-reads
    // F(x₁) on the new curve, so the output equals a HardClip instance that
    // saw the whole input (unbiased HardClip has no DC blocker to differ
    // by; the bias goes to 0 with the switch) — bit
    // for bit — once the old curve's values are out of the path: at once
    // for Adaa; for Adaa2x after the 47-tap downsampler has taken 47 new
    // 2× samples, i.e. 24 outputs (the upsampler holds input, which both
    // instances share).
    for (auto aa : { Antialiasing::Adaa, Antialiasing::Adaa2x })
    {
        const size_t from = at + (aa == Antialiasing::Adaa2x ? 24 : 0);
        auto sw = make(Mode::Asymmetric, 12.0f, 0.6f, aa);
        auto ref = make(Mode::HardClip, 12.0f, 0.0f, aa);
        for (size_t i = 0; i < x.size(); ++i)
        {
            if (i == at)
            {
                sw.setBias(0.0f);
                sw.setMode(Mode::HardClip);
            }
            const float y = sw.process(x[i]);
            const float r = ref.process(x[i]);
            if (i >= from)
                REQUIRE(y == r);
        }
    }
    // setAntialiasing clears the ADAA memory and the halfband histories:
    // from the switch on the output equals a fresh instance in the new
    // mode fed the input from the switch on (HardClip: no DC blocker).
    {
        auto sw = make(Mode::HardClip, 12.0f, 0.0f, Antialiasing::Off);
        auto ref = make(Mode::HardClip, 12.0f, 0.0f, Antialiasing::Adaa2x);
        for (size_t i = 0; i < x.size(); ++i)
        {
            if (i == at)
                sw.setAntialiasing(Antialiasing::Adaa2x);
            const float y = sw.process(x[i]);
            if (i >= at)
                REQUIRE(y == ref.process(x[i]));
        }
    }
}

TEST_CASE("Waveshaper: even harmonics with bias survive anti-aliasing", "[waveshaper]")
{
    // H2/H1 with Adaa / Adaa2x against Off (same input as the bias test
    // above, drive 4, 1 kHz).  The ADAA mean differs from the pointwise
    // curve by (a) the two-point roll-off, cos(πf/sr) at 2 kHz vs 1 kHz:
    // −0.075 + 0.019 = −0.06 dB (Adaa2x: a quarter of that), and (b) the
    // curvature term f''·Δu²/24 of a mean over a line: tanh'' ≤ 0.77·4/a,
    // Δu ≤ 4·2π·1000/48000·0.5 = 0.26 → ≤ 2.2e−3·(1/a) absolute against an
    // H2 ≥ 0.05 → ≤ 0.4 dB at the smallest ceiling here (a = 1/4 needs the
    // 1/a; the bound is loose — a quarter of it at 2×).  Tolerance 0.5 dB.
    constexpr int kPeriod = 48;
    constexpr int kSettle = 48000;
    constexpr int kCycles = 100;
    const auto x = antisymmetricSine(kPeriod, 0.5, kSettle + kPeriod * kCycles);
    for (float bias : { 0.3f, -0.7f, 1.0f })
    {
        double ratio[3];
        int k = 0;
        for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
        {
            auto ws = make(Mode::Asymmetric, 4.0f, bias, aa);
            const auto y = run(ws, x);
            ratio[k++] = 20.0 * std::log10(harmonicAmp(y, kSettle, kPeriod, kCycles, 2)
                                           / harmonicAmp(y, kSettle, kPeriod, kCycles, 1));
        }
        INFO("bias " << bias << " off " << ratio[0] << " adaa " << ratio[1] << " 2x " << ratio[2]);
        REQUIRE(ratio[1] >= -40.0);
        REQUIRE(ratio[2] >= -40.0);
        REQUIRE_THAT(ratio[1], WithinAbs(ratio[0], 0.5));
        REQUIRE_THAT(ratio[2], WithinAbs(ratio[0], 0.5));
    }
}

TEST_CASE("Waveshaper: Adaa2x is continuous across the HardClip knees", "[waveshaper]")
{
    // A slow ramp (step h) from −3/d to 3/d.  The halfband upsampler passes
    // a ramp exactly once its 24-tap window is full (a halfband with unity
    // DC has H(π) = 1 − H(0) = 0 and H'(π) = 0 by symmetry, so the
    // zero-stuffing image of a ramp is removed), giving a 2× ramp of step
    // h/2.  Two ADAA means two 2× samples apart then differ by ≤ d·h (their
    // intervals' centres are h apart, the curve d-Lipschitz), and the
    // downsampler's output difference is the FIR of those differences:
    // ≤ Σ|h| · d·h = 1.59·d·h.  + 1e−5 for float FIR rounding (≈ 50 terms
    // of values ≤ 1 at ε).  A wrong antiderivative constant would jump by
    // ≈ ΔF/(h/2) ≫ that.  The first 100 samples (filter fill) are skipped.
    for (float drive : { 2.0f, 8.0f, 64.0f })
    {
        auto ws = make(Mode::HardClip, drive, 0.0f, Antialiasing::Adaa2x);
        const float h = 2e-3f / drive;
        const int n = static_cast<int>(6.0f / drive / h);
        float yPrev = 0.0f;
        for (int i = 0; i <= n; ++i)
        {
            const float x = -3.0f / drive + static_cast<float>(i) * h;
            const float y = ws.process(x);
            if (i > 100)
            {
                INFO("drive " << drive << " x " << x);
                REQUIRE(std::fabs(y - yPrev) <= 1.59f * drive * h + 1e-5f);
            }
            yPrev = y;
        }
    }
}
