#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Distortion.h>
#include "AliasMetric.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;
using ideath::Antialiasing;
using ideath::Distortion;
using Mode = ideath::Distortion::Mode;

// Threshold derivations used throughout this file
// -----------------------------------------------
// ε = 2⁻²⁴ ≈ 6e−8 (float relative rounding).
//
// Linear operation.  Fuzz at drive 0 dB is clamp(x, ±1) — the identity for
// |x| ≤ 1 — and the tight pair is the identity while the curve is, so at
// small amplitude the whole path is linear: 5 Hz DC blocker × tone low-pass
// (× the ADAA / halfband pass-band where on).  Both are first-order TPT
// one-poles, i.e. the bilinear transform of the analog prototype with the
// corner prewarped: with t = tan(πf/sr), gₓ = tan(π·fₓ/sr),
//   |LP|² = g²/(g² + t²),  |HP|² = t²/(g² + t²),
//   arg LP = −atan(t/g),   arg HP = atan(g/t).
// Single-bin DFTs over whole periods measure them to float rounding
// (≈ 1e−6 dB / 1e−5°), so 0.001 dB / 0.01° leave a wide margin.
//
// Envelope times.  A one-pole with coefficient a = 1 − e^(−1/(τ·sr))
// decays by (1 − a)^N; after N = τ·sr samples that is e^(−1).  a is
// rounded once in float (≤ 6e−8 absolute in 1 − a, i.e. ≤ 3e−4 relative to
// ln(1 − a) at τ·sr = 4800) and each step rounds the product (≤ 6e−8
// relative, 4800 steps → 3e−4): ≤ 6e−4 relative in all; tolerance 1e−3.

namespace {

constexpr float kSr = 48000.0f;

std::vector<float> sine(double hz, double amp, int n, double sr = kSr)
{
    std::vector<float> x(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        x[static_cast<size_t>(i)] = static_cast<float>(amp * std::sin(2.0 * M_PI * hz * i / sr));
    return x;
}

// A sine of exactly `period` samples whose second half is the bit-exact
// negation of its first, so an odd curve gives no even harmonics at all.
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

std::vector<float> run(Distortion& d, const std::vector<float>& x)
{
    std::vector<float> y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
        y[i] = d.process(x[i]);
    return y;
}

// Complex amplitude of harmonic h of a tone with `period` samples, over
// `cycles` periods from `start`.
std::complex<double> harmonic(const std::vector<float>& y, int start, int period, int cycles, int h)
{
    const int n = period * cycles;
    std::complex<double> acc = 0.0;
    for (int i = 0; i < n; ++i)
        acc += static_cast<double>(y[static_cast<size_t>(start + i)]) * std::polar(1.0, -2.0 * M_PI * h * i / period);
    return 2.0 * acc / static_cast<double>(n);
}

double toDb(double v) { return 20.0 * std::log10(v); }

double lpMag(double f, double fc, double sr)
{
    const double t = std::tan(M_PI * f / sr), g = std::tan(M_PI * fc / sr);
    return g / std::sqrt(g * g + t * t);
}

double hpMag(double f, double fc, double sr)
{
    const double t = std::tan(M_PI * f / sr), g = std::tan(M_PI * fc / sr);
    return t / std::sqrt(g * g + t * t);
}

double lpArg(double f, double fc, double sr) { return -std::atan(std::tan(M_PI * f / sr) / std::tan(M_PI * fc / sr)); }
double hpArg(double f, double fc, double sr) { return std::atan(std::tan(M_PI * fc / sr) / std::tan(M_PI * f / sr)); }

Distortion make(Mode mode, float driveDb, Antialiasing aa = Antialiasing::Off)
{
    Distortion d;
    d.prepare(kSr);
    d.setMode(mode);
    d.setDrive(driveDb);
    d.setAntialiasing(aa);
    return d;
}

} // namespace

TEST_CASE("Distortion: defaults", "[distortion]")
{
    Distortion d;
    REQUIRE(d.getMode() == Mode::Overdrive);
    REQUIRE(d.getAntialiasing() == Antialiasing::Off);
    REQUIRE(d.latencySamples() == 0.0f);
    REQUIRE(d.getBloomShift() == 0.0f);
    REQUIRE(d.getSagDb() == 0.0f);
    // comp(12 dB) = r / tanh(d·r) in double; the float path rounds pow,
    // tanh and the quotient (≤ 4 ε ≈ 2.4e−7 relative) — tolerance 1e−6.
    const double drive = std::pow(10.0, 12.0 / 20.0);
    const double r = std::pow(10.0, -18.0 / 20.0);
    REQUIRE_THAT(d.getCompensation(), WithinRel(r / std::tanh(drive * r), 1e-6));

    // A default instance equals one prepared at 44.1 kHz, bit for bit.
    Distortion p;
    p.prepare(44100.0f);
    const auto x = sine(441.0, 0.8, 4000, 44100.0);
    REQUIRE(run(d, x) == run(p, x));
}

TEST_CASE("Distortion: defaults are the Waveshaper with tone and compensation", "[distortion]")
{
    // At defaults (tight 0 dB, bloom 0, sag 0, starve 0, mix 1, level 0 dB)
    // the path is Waveshaper(Asymmetric, drive 12 dB, DC blocker on) → the
    // one-pole tone low-pass at 0.45·sr → × comp.  The reference runs the
    // same operations; the tight pair at 0 dB is an exact identity
    // (x − 0·lp, (y + 0)·1).  Float rounding of the ≤ 3 stored values at
    // |y| ≤ 1: ≤ 2e−7 — tolerance 1e−6.
    Distortion d;
    d.prepare(kSr);
    ideath::Waveshaper ws;
    ws.prepare(kSr);
    ws.setMode(ideath::Waveshaper::Mode::Asymmetric);
    ws.setDrive(std::pow(10.0f, 12.0f / 20.0f));
    const double G = [] { const double g = std::tan(M_PI * 0.45); return g / (1.0 + g); }();
    double s = 0.0;
    const float comp = d.getCompensation();
    for (float v : sine(1234.0, 0.9, 20000))
    {
        const double w = static_cast<double>(ws.process(v));
        const double vv = (w - s) * G;
        const double lp = vv + s;
        s = lp + vv;
        REQUIRE_THAT(d.process(v), WithinAbs(static_cast<float>(lp) * comp, 1e-6));
    }
}

TEST_CASE("Distortion: level compensation holds −18 dBFS across the drive range", "[distortion]")
{
    // comp·curve(d·r) = r.  For a sine of peak r the fundamental b₁ of a
    // curve that is concave on [0, d·r] with c(0) = 0 (tanh, clamp at bias
    // 0) obeys c(d·r) ≤ b₁ ≤ (4/π)·c(d·r): c(d·r·sinθ) ≥ sinθ·c(d·r) gives
    // the lower bound, |c| ≤ c(d·r) the upper (a square).  So b₁/r ∈ [0,
    // 2.10] dB.  Tolerance 0.06 dB: the DC blocker costs 0.011 dB at
    // 100 Hz (tone < 0.001 dB), and harmonics 479 / 481 fold onto the
    // fundamental at 48 kHz (Off), each at most 1/n of it (a square's
    // 1/n): 2/480 → 0.036 dB.
    const double r = std::pow(10.0, -18.0 / 20.0);
    const int period = 480; // 100 Hz
    for (Mode mode : { Mode::Overdrive, Mode::Fuzz })
        for (float db : { 0.0f, 6.0f, 12.0f, 24.0f, 36.0f })
        {
            auto d = make(mode, db);
            const auto y = run(d, sine(100.0, r, 48000 + period * 100));
            const double rel = toDb(std::abs(harmonic(y, 48000, period, 100, 1)) / r);
            INFO("mode " << static_cast<int>(mode) << " drive " << db << " dB: " << rel);
            REQUIRE(rel >= -0.06);
            REQUIRE(rel <= toDb(4.0 / M_PI) + 0.06);
        }
}

TEST_CASE("Distortion: tight is flat below clipping", "[distortion]")
{
    // Fuzz at drive 0 dB, |x| ≤ 0.03: the curve is the identity and the
    // pair is pre·post = 1.  The pre stage rounds its float output once
    // (|p| ≤ 0.03·(1 + k) < 0.06: ≤ 3e−8·0.06 = 1.8e−9); that error passes
    // the post-shelf (L1 ≤ 1/g = 15.85), the DC blocker (≤ 2) and the tone
    // low-pass (≤ 1.727, header): ≤ 1.0e−7, plus the output's own rounding
    // (≤ 3.6e−9).  Tolerance 2e−7.
    std::vector<float> x(48000);
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double t = static_cast<double>(i) / kSr;
        x[i] = static_cast<float>(0.01 * (std::sin(2 * M_PI * 50 * t) + std::sin(2 * M_PI * 200 * t)
                                          + std::sin(2 * M_PI * 1000 * t)));
    }
    auto flat = make(Mode::Fuzz, 0.0f);
    for (float hz : { 20.0f, 200.0f, 1000.0f })
    {
        auto tight = make(Mode::Fuzz, 0.0f);
        tight.setTight(hz, 24.0f);
        flat.reset();
        for (float v : x)
            REQUIRE_THAT(tight.process(v), WithinAbs(flat.process(v), 2e-7));
    }
}

TEST_CASE("Distortion: tight lets the lows reach the knee later", "[distortion]")
{
    // 50 Hz at amplitude 0.02, Fuzz at 36 dB: u peaks at 1.262, so the
    // flat path clips; its 3rd harmonic is that of clamp(1.262·sinθ),
    // computed below, within 0.1 dB (the DC blocker tilts H3/H1 by
    // +0.038 dB between 50 and 150 Hz; folded harmonics near 960 are
    // ≈ 1e−6 of the fundamental).  With tight 24 dB at 200 Hz the pre-shelf
    // passes 50 Hz at 0.250 (bilinear shelf), u peaks at 0.316, nothing
    // clips and the path is linear: H3 is float rounding (≈ −140 dB);
    // limit −100 dB.  Measured after 1 s (the onset transient may clip;
    // its error decays with the post-shelf pole, τ = 12.6 ms).
    const int period = 960;
    const double amp = 0.02;
    const double u = amp * std::pow(10.0, 36.0 / 20.0);
    double h1 = 0.0, h3 = 0.0;
    for (int i = 0; i < 8192; ++i)
    {
        const double th = 2.0 * M_PI * i / 8192;
        const double c = std::clamp(u * std::sin(th), -1.0, 1.0);
        h1 += c * std::sin(th);
        h3 += c * std::sin(3 * th);
    }
    const double expected = toDb(std::fabs(h3 / h1));

    const auto x = sine(50.0, amp, 48000 + period * 20);
    auto flat = make(Mode::Fuzz, 36.0f);
    const auto yf = run(flat, x);
    const double flatH3 = toDb(std::abs(harmonic(yf, 48000, period, 20, 3)) / std::abs(harmonic(yf, 48000, period, 20, 1)));
    REQUIRE_THAT(flatH3, WithinAbs(expected, 0.1));

    auto tight = make(Mode::Fuzz, 36.0f);
    tight.setTight(200.0f, 24.0f);
    const auto yt = run(tight, x);
    const double tightH3 = toDb(std::abs(harmonic(yt, 48000, period, 20, 3)) / std::abs(harmonic(yt, 48000, period, 20, 1)));
    REQUIRE(tightH3 <= -100.0);
}

TEST_CASE("Distortion: tone low-pass", "[distortion]")
{
    // Linear path (see header): gain = |HP₅|·|LP_tone|, phase likewise.
    for (float tone : { 1000.0f, 2000.0f, 8000.0f })
        for (int period : { 240, 24, 6 }) // 200 Hz, 2 kHz, 8 kHz
        {
            auto d = make(Mode::Fuzz, 0.0f);
            d.setTone(tone);
            const double f = kSr / period;
            const auto y = run(d, sine(f, 0.01, 48000 + period * 200));
            const auto h = harmonic(y, 48000, period, 200, 1);
            const double expected = toDb(hpMag(f, 5.0, kSr) * lpMag(f, tone, kSr));
            INFO("tone " << tone << " f " << f);
            REQUIRE_THAT(toDb(std::abs(h) / 0.01), WithinAbs(expected, 0.001));
        }
    // Default: the top corner, 0.45·sr — ≤ 0.09 dB below 10 kHz at 44.1 kHz.
    REQUIRE(toDb(lpMag(10000.0, 0.45 * 44100.0, 44100.0)) >= -0.09);
    {
        auto d = make(Mode::Fuzz, 0.0f);
        const int period = 6; // 8 kHz
        const auto y = run(d, sine(8000.0, 0.01, 48000 + period * 200));
        REQUIRE_THAT(toDb(std::abs(harmonic(y, 48000, period, 200, 1)) / 0.01),
                     WithinAbs(toDb(hpMag(8000.0, 5.0, kSr) * lpMag(8000.0, 0.45 * kSr, kSr)), 0.001));
    }
}

TEST_CASE("Distortion: bloom", "[distortion]")
{
    // Below the positive ceiling (u ≤ 0.9 < a₊ = 1) nothing charges: the
    // shift stays exactly 0.
    {
        auto d = make(Mode::Overdrive, 0.0f);
        d.setBloom(1.0f);
        for (float v : sine(200.0, 0.9, 48000))
        {
            d.process(v);
            REQUIRE(d.getBloomShift() == 0.0f);
        }
    }
    // Fuzz with starve: the positive side reaches a₊ only at u = a₊ + w,
    // so that is where charging starts — u ≤ 1.4 < 1.5 leaves the shift at
    // exactly 0, u up to 1.6 charges it.
    {
        auto d = make(Mode::Fuzz, 0.0f);
        d.setStarve(0.5f);
        d.setBloom(1.0f);
        for (float v : sine(200.0, 1.4, 4800))
        {
            d.process(v);
            REQUIRE(d.getBloomShift() == 0.0f);
        }
        float hi = 0.0f;
        for (float v : sine(200.0, 1.6, 4800))
        {
            d.process(v);
            hi = std::max(hi, d.getBloomShift());
        }
        REQUIRE(hi > 0.0f);
    }
    // Bias lowers the clip point with a₊: Overdrive at bias 1 has
    // a₊ = 2^−2 = 0.25 (exact), so u ≤ 0.2 leaves the shift at 0 and u up to
    // 0.3 charges it — also when the bias arrives mid-stream.
    {
        auto d = make(Mode::Overdrive, 0.0f);
        d.setBloom(1.0f);
        for (float v : sine(200.0, 0.5, 2400))
        {
            d.process(v);
            REQUIRE(d.getBloomShift() == 0.0f); // bias 0: a₊ = 1 > 0.5
        }
        d.setBias(1.0f);
        for (float v : sine(200.0, 0.2, 2400))
        {
            d.process(v);
            REQUIRE(d.getBloomShift() == 0.0f);
        }
        float hi = 0.0f;
        for (float v : sine(200.0, 0.3, 2400))
        {
            d.process(v);
            hi = std::max(hi, d.getBloomShift());
        }
        REQUIRE(hi > 0.0f);
    }
    // Hot: Fuzz at 36 dB, full-scale 200 Hz.  Each positive peak drives the
    // target far above the cap (excess ≈ 62), so o reaches 1 within the
    // peak; between peaks it releases for at most one period, 5 ms of the
    // 100 ms recovery: o ≥ e^(−0.05) = 0.951 after the first peak.  It
    // never exceeds the cap 1.
    {
        auto d = make(Mode::Fuzz, 36.0f);
        d.setBloom(1.0f);
        const auto x = sine(200.0, 1.0, 48000);
        float lo = 1.0f, hi = 0.0f;
        for (size_t i = 0; i < x.size(); ++i)
        {
            d.process(x[i]);
            hi = std::max(hi, d.getBloomShift());
            if (i >= 2400)
                lo = std::min(lo, d.getBloomShift());
        }
        REQUIRE(hi <= 1.0f);
        REQUIRE(lo >= 0.951f);

        // Recovery: silence → u = −o < a₊, target 0, release only: after
        // τ·sr samples the shift is e^(−1) of where it started (tolerance
        // from the file header).
        const float start = d.getBloomShift();
        for (int i = 0; i < 4800; ++i)
            d.process(0.0f);
        REQUIRE_THAT(d.getBloomShift() / start, WithinRel(std::exp(-1.0), 1e-3));
    }
    // Even harmonics.  At bloom 0 the curve is odd and the input
    // antisymmetric: H2 is float rounding (≈ −130 dB); limit −100 dB.  At
    // bloom 1 (o ≥ 0.951) the near-square clamp(63·sinθ − o) crosses zero
    // where sinθ₀ = o/63: its positive part spans π − 2θ₀, a duty
    // D = ½ − θ₀/π, and a ±1 square of duty D has
    // H2/H1 = |sin 2πD| / (2|sin πD|) = |cos πD| = sinθ₀ = o/63 ≥ 0.0151
    // (−36.4 dB).  Limit half of that, −42.4 dB: the clip edges are not
    // instantaneous (≤ 0.5 % of a period) and harmonics near 240 fold onto
    // H2 at 48 kHz, each ≤ 1/240 of H1.
    {
        const int period = 240;
        const auto x = antisymmetricSine(period, 1.0, 48000 + period * 50);
        auto off = make(Mode::Fuzz, 36.0f);
        const auto y0 = run(off, x);
        const double h2Off = toDb(std::abs(harmonic(y0, 48000, period, 50, 2)) / std::abs(harmonic(y0, 48000, period, 50, 1)));
        REQUIRE(h2Off <= -100.0);
        auto on = make(Mode::Fuzz, 36.0f);
        on.setBloom(1.0f);
        const auto y1 = run(on, x);
        const double h2On = toDb(std::abs(harmonic(y1, 48000, period, 50, 2)) / std::abs(harmonic(y1, 48000, period, 50, 1)));
        REQUIRE(h2On >= toDb(0.5 * 0.951 / std::pow(10.0, 36.0 / 20.0)));
    }
}

TEST_CASE("Distortion: sag", "[distortion]")
{
    // Fuzz at 36 dB, sag 12 dB, full-scale 200 Hz.  Even fully sagged the
    // drive is 36 − 12 = 24 dB (×15.85), so |c| = 1 except where
    // |sinθ| < 1/15.85 — 4 % of the time, in gaps of
    // 2·asin(1/15.85)/(2π) × 5 ms = 0.10 ms around each zero crossing,
    // during which the 100 ms release droops the envelope by ≤ 0.1 %.  So
    // the envelope sits in [0.99, 1] and the sag in [−12, −11.88] dB once
    // settled (the 10 ms attack: 1 s ≫ 10 ms).
    // Limit −11.8 dB.
    auto d = make(Mode::Fuzz, 36.0f);
    d.setSag(12.0f);
    for (float v : sine(200.0, 1.0, 48000))
        d.process(v);
    REQUIRE(d.getSagDb() >= -12.0f);
    REQUIRE(d.getSagDb() <= -11.8f);
    // Release: silence → |c| = 0, after τ·sr samples × e^(−1) (header).
    const float start = d.getSagDb();
    for (int i = 0; i < 4800; ++i)
        d.process(0.0f);
    REQUIRE_THAT(d.getSagDb() / start, WithinRel(std::exp(-1.0), 1e-3));

    // Sag set back to 0 mid-stream: the gain is exactly 1 from the next
    // sample on (exp2(−0·env) = 1), and getSagDb reads 0 at once.
    d.setSag(0.0f);
    d.process(0.5f);
    REQUIRE(d.getSagDb() == 0.0f);
}

TEST_CASE("Distortion: sag lowers the gain by the envelope", "[distortion]")
{
    // Fuzz at 0 dB, amplitude 0.5: the curve is the identity, so the wet
    // fundamental is 0.5 × mean sag gain × |HP₅|·|LP_tone| (file header).
    // The envelope (≈ the peak 0.5·gain, fixed point ≈ 0.42 → ≈ −5 dB)
    // ripples twice a cycle by ≤ 0.5 ms / 100 ms = 0.5 %, i.e. ±0.03 dB of
    // gain; the 2 kHz gain ripple folds a sideband of ≤ ½ of it (0.0017
    // relative) onto the fundamental bin: 0.015 dB.  Tolerance 0.03 dB.
    auto d = make(Mode::Fuzz, 0.0f);
    d.setSag(12.0f);
    const int period = 48;
    const auto x = sine(1000.0, 0.5, 48000 + period * 200);
    std::vector<float> y(x.size());
    double gainSum = 0.0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const float before = d.getSagDb(); // the gain this sample uses
        y[i] = d.process(x[i]);
        if (i >= 48000)
            gainSum += std::pow(10.0, before / 20.0);
    }
    const double meanGain = gainSum / (period * 200);
    REQUIRE(toDb(meanGain) <= -3.0); // the sag is doing something
    REQUIRE_THAT(toDb(std::abs(harmonic(y, 48000, period, 200, 1)) / 0.5),
                 WithinAbs(toDb(meanGain * hpMag(1000.0, 5.0, kSr) * lpMag(1000.0, 0.45 * kSr, kSr)), 0.03));

    // Adaa2x: the downsampler can overshoot the ceiling (|c| up to 1.59),
    // but the envelope follows min(|c|, 1), a convex step towards values
    // ≤ 1 that rounds to ≤ 1: the sag never exceeds its setting.
    auto h = make(Mode::Fuzz, 36.0f, Antialiasing::Adaa2x);
    h.setSag(12.0f);
    for (float v : sine(200.0, 1.0, 48000))
    {
        h.process(v);
        REQUIRE(h.getSagDb() >= -12.0f);
    }
}

TEST_CASE("Distortion: starve gates small signals in Fuzz only", "[distortion]")
{
    // Fuzz at 0 dB, starve 0.5: |u| = |x| ≤ 0.4 is inside the dead zone
    // and the curve is exactly 0.  What remains is the denormal guard: each
    // filter state gains 1e−25 a sample, held by at most its time constant
    // in samples (the 5 Hz blocker's 1528, the slowest) → ≤ 1e−21 through
    // the three stages.  Limit 1e−18 (−360 dBFS): silent.
    auto fuzz = make(Mode::Fuzz, 0.0f);
    fuzz.setStarve(0.5f);
    for (float y : run(fuzz, sine(200.0, 0.4, 4800)))
        REQUIRE(std::fabs(y) <= 1e-18f);
    bool sounds = false;
    for (float y : run(fuzz, sine(200.0, 0.8, 4800)))
        sounds = sounds || std::fabs(y) > 1e-3f; // 0.8 − 0.5 = 0.3 passes
    REQUIRE(sounds);

    // Overdrive ignores it.
    auto od = make(Mode::Overdrive, 12.0f);
    od.setStarve(0.5f);
    auto ref = make(Mode::Overdrive, 12.0f);
    const auto x = sine(200.0, 0.4, 4800);
    REQUIRE(run(od, x) == run(ref, x));

    // ... but keeps it: switched to Fuzz, it plays as a Fuzz set to 0.5.
    auto kept = make(Mode::Overdrive, 0.0f);
    kept.setStarve(0.5f);
    kept.setMode(Mode::Fuzz);
    auto direct = make(Mode::Fuzz, 0.0f);
    direct.setStarve(0.5f);
    const auto y = sine(200.0, 0.8, 4800);
    REQUIRE(run(kept, y) == run(direct, y));
}

TEST_CASE("Distortion: mix keeps dry and wet aligned", "[distortion]")
{
    // Mix 0 is the dry path alone: Off the input itself, Adaa the
    // two-point mean.
    {
        auto d = make(Mode::Overdrive, 24.0f);
        d.setMix(0.0f);
        for (float v : sine(300.0, 0.9, 2000))
            REQUIRE(d.process(v) == v);
        auto a = make(Mode::Overdrive, 24.0f, Antialiasing::Adaa);
        a.setMix(0.0f);
        float prev = 0.0f;
        for (float v : sine(300.0, 0.9, 2000))
        {
            REQUIRE(a.process(v) == 0.5f * (v + prev));
            prev = v;
        }
    }
    // Alignment: on the linear path (Fuzz at 0 dB, amplitude 0.01) the
    // wet-to-dry ratio at 1 kHz must be exactly the DC blocker and tone
    // response (file header) — any latency difference would add a phase
    // of 2π·f·Δ (0.5 sample: 3.75°).
    for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
    {
        const int period = 48;
        const auto x = sine(1000.0, 0.01, 48000 + period * 200);
        auto wet = make(Mode::Fuzz, 0.0f, aa);
        auto dry = make(Mode::Fuzz, 0.0f, aa);
        dry.setMix(0.0f);
        const auto ratio = harmonic(run(wet, x), 48000, period, 200, 1) / harmonic(run(dry, x), 48000, period, 200, 1);
        INFO("aa " << static_cast<int>(aa));
        REQUIRE_THAT(toDb(std::abs(ratio)), WithinAbs(toDb(hpMag(1000.0, 5.0, kSr) * lpMag(1000.0, 0.45 * kSr, kSr)), 0.001));
        const double phase = std::arg(ratio) * 180.0 / M_PI;
        const double expected = (hpArg(1000.0, 5.0, kSr) + lpArg(1000.0, 0.45 * kSr, kSr)) * 180.0 / M_PI;
        REQUIRE_THAT(phase, WithinAbs(expected, 0.01));
    }
}

TEST_CASE("Distortion: level and mix", "[distortion]")
{
    // Level: y = fl(level·w) with level = fl(10^(6/20)): within 2 roundings
    // (1.2e−7 relative) of 10^(6/20)·w.  Tolerance 2e−7 relative.
    const auto x = sine(440.0, 0.7, 4800);
    auto a = make(Mode::Overdrive, 12.0f);
    auto b = make(Mode::Overdrive, 12.0f);
    b.setLevel(6.0f);
    const double g = std::pow(10.0, 6.0 / 20.0);
    for (float v : x)
    {
        const double ref = g * a.process(v);
        REQUIRE(std::fabs(b.process(v) - ref) <= 2e-7 * std::fabs(ref) + 1e-30);
    }
    // Mix 0.5 is the weighted sum of the dry (mix 0) and wet (mix 1)
    // outputs: the same products and sum, up to a contraction of one of them
    // (≤ 2 roundings at |y| ≤ 1: 1.2e−7).  Tolerance 2.4e−7.
    for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
    {
        auto dry = make(Mode::Fuzz, 24.0f, aa);
        dry.setMix(0.0f);
        auto wet = make(Mode::Fuzz, 24.0f, aa);
        auto half = make(Mode::Fuzz, 24.0f, aa);
        half.setMix(0.5f);
        for (float v : x)
            REQUIRE_THAT(half.process(v), WithinAbs(0.5f * dry.process(v) + 0.5f * wet.process(v), 2.4e-7));
    }
}

TEST_CASE("Distortion: the tone low-pass can amplify a worst-case input", "[distortion]")
{
    // Above sr/4 the tone one-pole's pole p = 1 − 2G is negative: h[0] = G,
    // h[n] = G(1 + p)pⁿ⁻¹ alternate, L1 = 2G = 1.727 at the default top.
    // Fuzz at 0 dB (comp exactly 1), Off: hold −1 for 0.2 s so the DC
    // blocker's low-pass sits at ≈ −1 (1 − e^(−6.3) = 0.998), then end on
    // the 41 samples x[N − n] = +1 where h[n] > 0 (n = 0 and odd n), −1
    // elsewhere.  The blocker then outputs ≈ x + 1 ∈ {2, 0} and the tone
    // output is ≈ 2·Σ_{h>0} h = 2G + 1 = 2.73, less the blocker's drift over
    // the 41 samples (τ = 1528: ≤ 3 %) and its 0.2 % shortfall: > 2.5 —
    // above 2·comp/g = 2, the bound without the tone's L1, and within
    // 2·L = 3.45.
    auto d = make(Mode::Fuzz, 0.0f);
    std::vector<float> x(9600, -1.0f);
    for (int n = 40; n >= 0; --n)
        x.push_back((n == 0 || n % 2 == 1) ? 1.0f : -1.0f);
    float last = 0.0f;
    for (float v : x)
        last = d.process(v);
    const double G = [] { const double t = std::tan(M_PI * 0.45); return t / (1.0 + t); }();
    REQUIRE(last > 2.5f);
    REQUIRE(last <= 2.0 * 2.0 * G);
}

TEST_CASE("Distortion: output bounds", "[distortion]")
{
    // Header: |y| ≤ level·(mix·2·L·comp·k/g + (1 − mix)·k_dry·max|x|),
    // L = 2G = 1.727 (default tone, the 0.45·sr top).  Hot noise
    // (±4) with every option at its extreme; + 1e−5 relative for float
    // rounding of the ≤ 10 stored stages (10 ε ≈ 6e−7) inside the gap
    // between 1.59 and the exact Σ|h| = 1.5895.
    uint32_t s = 98765u;
    auto rnd = [&s] { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s * (1.0f / 4294967296.0f); };
    std::vector<float> x(48000);
    for (auto& v : x)
        v = 8.0f * rnd() - 4.0f;
    for (Mode mode : { Mode::Overdrive, Mode::Fuzz })
        for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
            for (float mix : { 1.0f, 0.5f })
                for (float driveDb : { 0.0f, 36.0f })
                {
                    auto d = make(mode, driveDb, aa);
                    d.setTight(1000.0f, 24.0f);
                    d.setLevel(24.0f);
                    d.setMix(mix);
                    d.setBias(1.0f);
                    d.setBloom(1.0f);
                    d.setSag(12.0f);
                    d.setStarve(0.5f);
                    const double k = aa == Antialiasing::Adaa2x ? 1.59 : 1.0;
                    const double kDry = aa == Antialiasing::Adaa2x ? 1.59 * 2.18 : 1.0;
                    const double g = std::pow(10.0, -24.0 / 20.0);
                    const double t = std::tan(M_PI * 0.45);
                    const double L = 2.0 * t / (1.0 + t);
                    const double bound = std::pow(10.0, 24.0 / 20.0)
                                         * (mix * 2.0 * L * d.getCompensation() * k / g + (1.0 - mix) * kDry * 4.0);
                    for (float y : run(d, x))
                    {
                        REQUIRE(std::isfinite(y));
                        REQUIRE(std::fabs(y) <= bound * (1.0 + 1e-5));
                    }
                }
}

TEST_CASE("Distortion: parameter clamping", "[distortion]")
{
    const auto x = sine(220.0, 0.8, 2000);
    auto same = [&x](auto setA, auto setB) {
        auto a = make(Mode::Overdrive, 12.0f);
        auto b = make(Mode::Overdrive, 12.0f);
        setA(a);
        setB(b);
        return run(a, x) == run(b, x);
    };
    REQUIRE(same([](Distortion& d) { d.setDrive(-5.0f); }, [](Distortion& d) { d.setDrive(0.0f); }));
    REQUIRE(same([](Distortion& d) { d.setDrive(99.0f); }, [](Distortion& d) { d.setDrive(36.0f); }));
    REQUIRE(same([](Distortion& d) { d.setTight(1.0f, 99.0f); }, [](Distortion& d) { d.setTight(20.0f, 24.0f); }));
    REQUIRE(same([](Distortion& d) { d.setTight(9000.0f, -3.0f); }, [](Distortion& d) { d.setTight(1000.0f, 0.0f); }));
    REQUIRE(same([](Distortion& d) { d.setTone(10.0f); }, [](Distortion& d) { d.setTone(1000.0f); }));
    REQUIRE(same([](Distortion& d) { d.setTone(1e6f); }, [](Distortion& d) { d.setTone(0.45f * kSr); }));
    REQUIRE(same([](Distortion& d) { d.setBloom(3.0f); }, [](Distortion& d) { d.setBloom(1.0f); }));
    REQUIRE(same([](Distortion& d) { d.setBloom(1.0f); d.setBloomRecovery(0.0f); },
                 [](Distortion& d) { d.setBloom(1.0f); d.setBloomRecovery(0.01f); }));
    REQUIRE(same([](Distortion& d) { d.setBloom(1.0f); d.setBloomRecovery(9.0f); },
                 [](Distortion& d) { d.setBloom(1.0f); d.setBloomRecovery(1.0f); }));
    REQUIRE(same([](Distortion& d) { d.setSag(40.0f); }, [](Distortion& d) { d.setSag(12.0f); }));
    REQUIRE(same([](Distortion& d) { d.setLevel(-90.0f); }, [](Distortion& d) { d.setLevel(-24.0f); }));
    REQUIRE(same([](Distortion& d) { d.setMix(-1.0f); }, [](Distortion& d) { d.setMix(0.0f); }));
    REQUIRE(same([](Distortion& d) { d.setBias(-7.0f); }, [](Distortion& d) { d.setBias(-1.0f); }));
    REQUIRE(same([](Distortion& d) { d.setMode(Mode::Fuzz); d.setStarve(2.0f); },
                 [](Distortion& d) { d.setMode(Mode::Fuzz); d.setStarve(1.0f); }));
}

TEST_CASE("Distortion: reset returns to the initial state", "[distortion]")
{
    const auto x = sine(1234.0, 0.9, 3000);
    for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
    {
        auto setUp = [aa] {
            auto d = make(Mode::Overdrive, 24.0f, aa);
            d.setTight(300.0f, 12.0f);
            d.setTone(4000.0f);
            d.setBloom(0.7f);
            d.setSag(6.0f);
            d.setMix(0.6f);
            return d;
        };
        auto fresh = setUp();
        const auto ref = run(fresh, x);
        auto used = setUp();
        run(used, sine(90.0, 1.0, 9000));
        used.reset();
        REQUIRE(used.getBloomShift() == 0.0f);
        REQUIRE(used.getSagDb() == 0.0f);
        REQUIRE(run(used, x) == ref);
    }
}

TEST_CASE("Distortion: per-sample modulation and long-run stability", "[distortion]")
{
    // 10 s with every continuous parameter swept each 0.5 s: finite and
    // within the paper bound of "output bounds" at the sweep's extremes
    // (drive 0 dB → comp ≤ 1.006, tight 24 dB, tone L1 ≤ 1.727 at the top
    // of its sweep, level 0 dB, mix 1, ×1.59).
    for (Mode mode : { Mode::Overdrive, Mode::Fuzz })
        for (auto aa : { Antialiasing::Off, Antialiasing::Adaa2x })
        {
            auto d = make(mode, 0.0f, aa);
            const double bound = 2.0 * 1.727 * 1.006 * 1.59 / std::pow(10.0, -24.0 / 20.0);
            bool finite = true;
            float peak = 0.0f;
            for (int i = 0; i < 10 * 48000; ++i)
            {
                const float t = static_cast<float>(i % 24000) / 24000.0f;
                const float tri = 1.0f - std::fabs(2.0f * t - 1.0f);
                d.setDrive(36.0f * tri);
                d.setTight(20.0f + 980.0f * tri, 24.0f * tri);
                d.setTone(1000.0f + 20000.0f * tri);
                d.setBias(2.0f * tri - 1.0f);
                d.setBloom(tri);
                d.setSag(12.0f * tri);
                d.setStarve(tri);
                const float y = d.process(0.9f * std::sin(2.0f * static_cast<float>(M_PI) * 110.0f * i / kSr));
                finite = finite && std::isfinite(y);
                peak = std::max(peak, std::fabs(y));
            }
            INFO("peak " << peak);
            REQUIRE(finite);
            REQUIRE(peak <= bound);
        }
}

TEST_CASE("Distortion: prepare at another rate", "[distortion]")
{
    // At 96 kHz the envelope coefficients follow the rate: the bloom
    // recovery still takes e^(−1) per τ (τ·sr = 9600 samples, rounding as in
    // the file header, at most twice the steps: tolerance 2e−3), and the
    // default tone corner moves to 0.45·96 kHz (8 kHz: |LP| per the header
    // formula, 0.001 dB).
    const float sr = 96000.0f;
    Distortion d;
    d.prepare(sr);
    d.setMode(Mode::Fuzz);
    d.setDrive(36.0f);
    d.setBloom(1.0f);
    for (float v : sine(200.0, 1.0, 96000, sr))
        d.process(v);
    const float start = d.getBloomShift();
    for (int i = 0; i < 9600; ++i)
        d.process(0.0f);
    REQUIRE_THAT(d.getBloomShift() / start, WithinRel(std::exp(-1.0), 2e-3));

    Distortion lin;
    lin.prepare(sr);
    lin.setMode(Mode::Fuzz);
    lin.setDrive(0.0f);
    const int period = 12; // 8 kHz
    const auto y = run(lin, sine(8000.0, 0.01, 96000 + period * 200, sr));
    REQUIRE_THAT(toDb(std::abs(harmonic(y, 96000, period, 200, 1)) / 0.01),
                 WithinAbs(toDb(hpMag(8000.0, 5.0, sr) * lpMag(8000.0, 0.45 * sr, sr)), 0.001));
}

TEST_CASE("Distortion: anti-aliasing reduces alias", "[distortion]")
{
    // Requirement as for Waveshaper: Adaa ≥ 6 dB, Adaa2x ≥ 12 dB below Off
    // (each level of protection at least halves the alias amplitude again).
    const float f0 = 1760.0f;
    const auto x = alias_metric::bandlimitedSaw(f0, kSr, alias_metric::kSkip + alias_metric::kFftSize);
    for (Mode mode : { Mode::Overdrive, Mode::Fuzz })
    {
        double db[3];
        int k = 0;
        for (auto aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
        {
            auto d = make(mode, 24.0f, aa);
            db[k++] = alias_metric::aliasDb(run(d, x), f0, kSr);
        }
        INFO("mode " << static_cast<int>(mode) << " off " << db[0] << " adaa " << db[1] << " 2x " << db[2]);
        REQUIRE(db[1] <= db[0] - 6.0);
        REQUIRE(db[2] <= db[0] - 12.0);
    }
}
