#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/MultibandDynamics.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

using Catch::Matchers::WithinAbs;
using ideath::Crossover;
using ideath::MultibandDynamics;

// Threshold derivations used throughout this file
// -----------------------------------------------
// Test tone: 1 kHz (48 samples a period at 48 kHz) with the splits at
// 100 Hz / 10 kHz, so the tone sits in the mid band:
//   mid(1 kHz) = HP(Ω = 10.0) · LP(Ω = 0.085) = −0.0004 − 0.0002 dB,
//   low(1 kHz) = LP(Ω = 10.0) = −80 dB, high(1 kHz) = HP(Ω = 0.085) = −85 dB
// (Ω as in test_Crossover.cpp).  The output is g_mid·(low + mid + high)
// + (g_low − g_mid)·low + (g_high − g_mid)·high, so the leak relative to
// the mid band is |g_low/g_mid − 1|·1e−4 + |g_high/g_mid − 1|·5.6e−5.  The
// gain spread in these tests is at most 14 dB (×5): a side band on the
// floor leg at a −86 dBFS leak gets ≤ +6 dB while the mid band is at
// ≥ −7.7 dB (ratio 20, amplitude 0.9), so each |ratio − 1| ≤ 4 →
// ≤ 4·1.56e−4 = 6.2e−4 relative → ≤ 0.005 dB.
//
// Detector ripple: the mean square of a 1 kHz sine through the 10 ms
// one-pole keeps a 2 kHz ripple of 1/(2π·2 kHz·10 ms) = 0.8 % of itself,
// ±0.035 dB in level.  Through the curve's slope (≤ 1) the target gain
// ripples by at most that much, and the asymmetric gain one-pole can bias
// the settled gain by at most that ripple amplitude.  The steady gain is
// therefore within 0.035 + 0.005 dB of the static curve at the band's true
// RMS level.  Tolerance 0.1 dB: ×2.5 over that, and well under the
// ≈ 0.5 dB a level difference needs to be heard.
//
// Settling: from silence the window's mean square is within e^(−10) of its
// final value after 0.1 s, and from then on the gain closes on a fixed
// target at least at the release rate (100 ms; the attack is faster): the
// largest gain any test settles to is the 21.43 dB cap, so after 1 s it is
// within 21.43 dB · e^(−0.9 s / 0.1 s) = 2.6e−3 dB.  Measurements start
// after 1 s.

namespace {

constexpr float kSr = 48000.0f;
constexpr int kPeriod = 48;           // 1 kHz
constexpr int kSettle = 48000;        // 1 s
constexpr int kCycles = 200;

// A sine of exactly `period` samples.
std::vector<float> tone(int period, double amp, int n)
{
    std::vector<float> x(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        x[static_cast<size_t>(i)] = static_cast<float>(amp * std::sin(2.0 * M_PI * i / period));
    return x;
}

// |DFT bin| at the tone's frequency over `cycles` periods from `start`.
double toneAmp(const std::vector<float>& y, int start, int period, int cycles)
{
    const int n = period * cycles;
    std::complex<double> acc = 0.0;
    for (int i = 0; i < n; ++i)
        acc += static_cast<double>(y[static_cast<size_t>(start + i)]) * std::polar(1.0, -2.0 * M_PI * i / period);
    return 2.0 * std::abs(acc) / n;
}

std::vector<float> sine1k(double amp, int n) { return tone(kPeriod, amp, n); }

double fundamentalAmp(const std::vector<float>& y, int start) { return toneAmp(y, start, kPeriod, kCycles); }

// Magnitude of the mid band at 1 kHz with splits 100 Hz / 10 kHz (dB).
double midDbAt1k()
{
    auto om = [](double f, double fc) { return std::tan(M_PI * f / kSr) / std::tan(M_PI * fc / kSr); };
    const double w1 = std::pow(om(1000.0, 100.0), 4.0);
    const double w2 = std::pow(om(1000.0, 10000.0), 4.0);
    return 20.0 * std::log10(w1 / (1.0 + w1) / (1.0 + w2));
}

MultibandDynamics makeMid()
{
    MultibandDynamics md;
    md.prepare(kSr);
    md.setCrossoverFrequencies(100.0f, 10000.0f);
    return md;
}

std::vector<float> run(MultibandDynamics& md, const std::vector<float>& x)
{
    std::vector<float> y(x.size());
    for (size_t i = 0; i < x.size(); ++i)
        y[i] = md.process(x[i]);
    return y;
}

double toDb(double a) { return 20.0 * std::log10(a); }

} // namespace

TEST_CASE("MultibandDynamics: default cap is the default curve's largest boost", "[mbdyn]")
{
    // (T_l − floor)·r / (1 + r), r = 1 − 1/4: (−40 + 90)·0.75 / 1.75.
    REQUIRE_THAT(MultibandDynamics::kDefaultCapDb, WithinAbs(50.0 * 0.75 / 1.75, 1e-5));
    // There the upward leg (T_l − L)·r and the floor leg L − floor meet.
    const double L = -90.0 + MultibandDynamics::kDefaultCapDb;
    REQUIRE_THAT((-40.0 - L) * 0.75, WithinAbs(MultibandDynamics::kDefaultCapDb, 1e-5));
}

TEST_CASE("MultibandDynamics: steady sine above the upper threshold is reduced per the ratio",
          "[mbdyn]")
{
    // Expected output level: L + gain, gain = −(L − T_u)·(1 − 1/R), L the
    // mid band's RMS level (sine amplitude A: 20·log10(A/√2) + mid(1 kHz)).
    for (float ratio : { 2.0f, 4.0f, 20.0f })
        for (double amp : { 0.9, 0.5 })
        {
            auto md = makeMid();
            md.setDownwardRatio(MultibandDynamics::Mid, ratio);
            const auto y = run(md, sine1k(amp, kSettle + kPeriod * kCycles));
            const double level = toDb(amp / std::sqrt(2.0)) + midDbAt1k();
            const double gain = -(level - MultibandDynamics::kDefaultUpperDb) * (1.0 - 1.0 / ratio);
            INFO("ratio " << ratio << " amp " << amp << " expected gain " << gain);
            REQUIRE(gain < -1.0); // the case is above threshold
            REQUIRE_THAT(toDb(fundamentalAmp(y, kSettle) / amp), WithinAbs(gain + midDbAt1k(), 0.1));
            REQUIRE_THAT(md.getGainDb(MultibandDynamics::Mid), WithinAbs(gain, 0.1));
        }
}

TEST_CASE("MultibandDynamics: quiet sine below the lower threshold is raised, never past the cap",
          "[mbdyn]")
{
    // T_l −40, 4:1 up (slope 0.75), floor −90, cap 12 dB:
    //   −50 dBFS → min(7.5, 12, 40) = 7.5 dB;
    //   −70 dBFS → min(22.5, 12, 20) = 12 dB (the cap);
    //   −84 dBFS → min(33, 12, 6) = 6 dB (the floor leg).
    struct Case { double levelDb; double boost; };
    for (const Case c : { Case{ -50.0, 7.5 }, Case{ -70.0, 12.0 }, Case{ -84.0, 6.0 } })
    {
        auto md = makeMid();
        md.setBoostCap(MultibandDynamics::Mid, 12.0f);
        // Amplitude for a mid-band RMS of levelDb.
        const double amp = std::sqrt(2.0) * std::pow(10.0, (c.levelDb - midDbAt1k()) / 20.0);
        const auto y = run(md, sine1k(amp, kSettle + kPeriod * kCycles));
        INFO("level " << c.levelDb);
        REQUIRE_THAT(toDb(fundamentalAmp(y, kSettle) / amp), WithinAbs(c.boost + midDbAt1k(), 0.1));
    }

    // Sweep −120 … 0 dBFS, every sample: the applied gain never exceeds the
    // cap (the curve takes min(…, cap); 1e−4 dB covers float rounding of
    // the dB arithmetic), and the steady boost never exceeds it either.
    for (float cap : { 6.0f, 12.0f, MultibandDynamics::kDefaultCapDb })
        for (int db = -120; db <= 0; db += 5)
        {
            auto md = makeMid();
            md.setBoostCap(MultibandDynamics::Mid, cap);
            md.setUpwardRatio(MultibandDynamics::Mid, 1000.0f); // push hard toward T_l
            const double amp = std::sqrt(2.0) * std::pow(10.0, db / 20.0);
            const auto x = sine1k(amp, kSettle + kPeriod * kCycles);
            float maxGain = -1e9f;
            std::vector<float> y(x.size());
            for (size_t i = 0; i < x.size(); ++i)
            {
                y[i] = md.process(x[i]);
                maxGain = std::max(maxGain, md.getGainDb(MultibandDynamics::Mid));
            }
            INFO("cap " << cap << " level " << db << " max gain " << maxGain);
            REQUIRE(maxGain <= cap + 1e-4f);
            REQUIRE(toDb(fundamentalAmp(y, kSettle) / amp) <= cap + midDbAt1k() + 0.1);
        }
}

TEST_CASE("MultibandDynamics: digital silence stays below −120 dBFS", "[mbdyn]")
{
    // Zero input leaves only the crossover's 1e−25 denormal guard in the
    // bands (≤ 1e−20, test_Crossover.cpp); the detector reads −150 dB, at or
    // below any floor, so no boost.  Even the largest possible gain (cap
    // 60 dB = ×1000) would give ≤ 1e−17.  Bound −120 dBFS = 1e−6.
    // Worst settings: floor at the detector floor, max cap, upward ratio
    // 1000 from a 0 dBFS lower threshold.  Also after a burst: the bands
    // decay with the slowest pole (100 Hz split: τ = 1/(0.707·2π·100) =
    // 2.3 ms) to the guard level within 0.1 s; the last second of 3 s of
    // silence is checked.
    for (bool burst : { false, true })
    {
        MultibandDynamics md;
        md.prepare(kSr);
        md.setCrossoverFrequencies(100.0f, 10000.0f);
        for (int b = 0; b < MultibandDynamics::kBands; ++b)
        {
            md.setFloor(b, MultibandDynamics::kLevelFloorDb);
            md.setBoostCap(b, MultibandDynamics::kMaxCapDb);
            md.setLowerThreshold(b, 0.0f);
            md.setUpperThreshold(b, 0.0f);
            md.setUpwardRatio(b, 1000.0f);
        }
        float peak = 0.0f;
        const int burstLen = burst ? 4800 : 0;
        for (int i = 0; i < burstLen + 3 * 48000; ++i)
        {
            const float x = i < burstLen ? 0.8f * std::sin(0.13f * i) : 0.0f;
            const float y = md.process(x);
            if (i >= burstLen + 2 * 48000)
                peak = std::max(peak, std::fabs(y));
        }
        INFO("burst " << burst << " peak " << peak);
        REQUIRE(peak < 1e-6f);
    }
}

TEST_CASE("MultibandDynamics: depth 0 returns the dry signal", "[mbdyn]")
{
    // Dry = the crossover's band sum (header).  Factor 1 + 0·(g·o − 1) = 1
    // exactly, so the output is (low + mid + high) of an identical
    // Crossover bit for bit, whatever the dynamics settings — and, being
    // that allpass sum, the input's magnitude (test_Crossover.cpp).
    MultibandDynamics md;
    md.prepare(kSr);
    md.setCrossoverFrequencies(250.0f, 4000.0f);
    for (int b = 0; b < MultibandDynamics::kBands; ++b)
    {
        md.setDownwardRatio(b, 20.0f);
        md.setUpperThreshold(b, -40.0f);
        md.setBoostCap(b, 30.0f);
        md.setOutputGain(b, 12.0f);
    }
    md.setDepth(0.0f);
    Crossover refL, refR;
    for (auto* r : { &refL, &refR })
    {
        r->prepare(kSr);
        r->setFrequencies(250.0f, 4000.0f);
    }
    MultibandDynamics st = md; // same settings, stereo
    uint32_t s = 99u;
    auto rnd = [&s] { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s * (1.0f / 4294967296.0f) * 2.0f - 1.0f; };
    for (int i = 0; i < 48000; ++i)
    {
        const float x = rnd() * (i < 24000 ? 1.0f : 1e-3f);
        const auto b = refL.process(x);
        REQUIRE(md.process(x) == b.low + b.mid + b.high);
        float l = x, r = -0.5f * x;
        const auto br = refR.process(r);
        st.process(l, r);
        REQUIRE(l == b.low + b.mid + b.high);
        REQUIRE(r == br.low + br.mid + br.high);
    }
}

TEST_CASE("MultibandDynamics: per-band output gain", "[mbdyn]")
{
    // Dynamics out of the way (upper threshold 0 dBFS above a −13 dBFS
    // tone, upward ratio 1): gains 0 dB, so +6 dB on the mid band lifts the
    // 1 kHz tone by 6 dB + mid(1 kHz).  The other bands stay at unity:
    // output = 2·mid + low + high = AP·x + mid·x, off from 2·mid·x by
    // (|low| + |high|)/2 = 8e−5 relative = 0.0007 dB.  Tolerance 0.01 dB
    // (the tone's own band magnitude is exact up to float rounding).
    auto md = makeMid();
    for (int b = 0; b < MultibandDynamics::kBands; ++b)
    {
        md.setUpperThreshold(b, 0.0f);
        md.setUpwardRatio(b, 1.0f);
    }
    md.setOutputGain(MultibandDynamics::Mid, 20.0f * std::log10(2.0f));
    const auto y = run(md, sine1k(0.3, kSettle + kPeriod * kCycles));
    REQUIRE_THAT(toDb(fundamentalAmp(y, kSettle) / 0.3), WithinAbs(toDb(2.0) + midDbAt1k(), 0.01));
}

TEST_CASE("MultibandDynamics: time scale stretches the response in time", "[mbdyn]")
{
    // RMS window, attack and release are all multiplied by the scale, so the
    // window, the curve and the gain one-pole satisfy g_s(t) = g_1(t / s)
    // but for what is not scaled:
    //  • the crossover's onset transient: the 100 Hz split's poles ring
    //    with τ = 2.3 ms at an amplitude ≈ f_c/f = 0.1 of the 1 kHz tone;
    //    in x² its cross term with the tone oscillates near 1 kHz and
    //    averages out in the window, its square (1 %) lasts ≈ 5 ms → a
    //    timing shift of ≈ 0.05 ms;
    //  • the 2 kHz ripple: ±0.026 dB of target (0.035 dB × slope 0.75),
    //    × 1/(2π·2 kHz·10 ms) = 0.008 through the attack pole → 2e−4 dB,
    //    over the gain's slope near 90 % (≥ 0.6 dB / 10 ms) → 3 µs;
    //  • one sample (21 µs) of quantisation per t90.
    // t90 at scale 1 is at least 25 ms: the target starts to move once the
    // level passes T_u (mean square 0.063 of the final 0.405: 1.7 ms in),
    // and the gain, a one-pole of a target no larger than the final one,
    // is under 90 % of it until τ·ln 10 = 23 ms after that.  The ≈ 0.1 ms
    // of unscaled shift is ≤ 0.4 % of 25 ms, ≤ 0.6 % of the ratio
    // (shift/a + shift/3a); 5 % leaves ×8.
    auto t90 = [](float scale) {
        auto md = makeMid();
        md.setTimeScale(scale);
        const auto x = sine1k(0.9, 2 * 48000);
        std::vector<float> g(x.size());
        for (size_t i = 0; i < x.size(); ++i)
        {
            md.process(x[i]);
            g[i] = md.getGainDb(MultibandDynamics::Mid);
        }
        const float final = g.back();
        for (size_t i = 0; i < g.size(); ++i)
            if (g[i] <= 0.9f * final)
                return static_cast<double>(i);
        return -1.0;
    };
    const double a = t90(1.0f), b = t90(3.0f);
    INFO("t90 scale 1: " << a << " scale 3: " << b);
    REQUIRE(a > 0.0);
    REQUIRE_THAT(b / a, WithinAbs(3.0, 0.15));
}

TEST_CASE("MultibandDynamics: stereo link", "[mbdyn]")
{
    // Mono process(x) equals the left output of process(x, x) bit for bit
    // (max of two equal mean squares).  With R = 0.1·L the right channel
    // gets the left channel's gains, so right = 0.1·left up to rounding:
    // three products and two sums of values ≤ 2·(a few dB of gain), each
    // rounded by ≤ 2⁻²⁴ relative, plus the 1e−25 guard → ≤ 1e−6 absolute.
    auto mono = makeMid();
    auto st = makeMid();
    auto lnk = makeMid();
    const auto x = sine1k(0.9, 48000);
    for (size_t i = 0; i < x.size(); ++i)
    {
        const float v = x[i] * (i % 9000 < 4500 ? 1.0f : 0.01f);
        const float m = mono.process(v);
        float l = v, r = v;
        st.process(l, r);
        REQUIRE(m == l);
        REQUIRE(r == l);
        float l2 = v, r2 = 0.1f * v;
        lnk.process(l2, r2);
        REQUIRE_THAT(r2, WithinAbs(0.1f * l2, 1e-6));
    }
}

TEST_CASE("MultibandDynamics: parameter clamping", "[mbdyn]")
{
    // Ratio below 1 → 1 (no downward compression): a −4 dBFS tone with
    // T_u = −60 dBFS keeps 0 dB gain.
    auto md = makeMid();
    md.setUpperThreshold(MultibandDynamics::Mid, -60.0f);
    md.setDownwardRatio(MultibandDynamics::Mid, 0.25f);
    run(md, sine1k(0.9, kSettle));
    REQUIRE(md.getGainDb(MultibandDynamics::Mid) == 0.0f);

    // Lower threshold above the upper → used as the upper: a tone between
    // them (−30 dBFS, T_u −40, T_l −20) is compressed downward, not boosted.
    auto md2 = makeMid();
    md2.setUpperThreshold(MultibandDynamics::Mid, -40.0f);
    md2.setLowerThreshold(MultibandDynamics::Mid, -20.0f);
    run(md2, sine1k(std::sqrt(2.0) * std::pow(10.0, -30.0 / 20.0), kSettle));
    REQUIRE(md2.getGainDb(MultibandDynamics::Mid) < 0.0f);

    // A negative cap is 0: no boost at all, even far below T_l.
    auto md3 = makeMid();
    md3.setBoostCap(MultibandDynamics::Mid, -5.0f);
    run(md3, sine1k(std::sqrt(2.0) * 1e-3, kSettle));
    REQUIRE(md3.getGainDb(MultibandDynamics::Mid) == 0.0f);

    // Band index clamps to 0…2 (no out-of-range write).
    md3.setOutputGain(-1, 3.0f);
    md3.setOutputGain(7, 3.0f);
    REQUIRE(std::isfinite(md3.getGainDb(99)));
}

TEST_CASE("MultibandDynamics: reset and long-run stability", "[mbdyn]")
{
    // 10 s of noise bursts (loud / quiet alternating every 0.25 s) with
    // aggressive settings stays finite and within the header's paper bound
    // for these settings at 48 kHz: Σ band L1 norms (≤ 6.55, Crossover.h) ×
    // 10^(30/20) = 207.
    MultibandDynamics md;
    md.prepare(kSr);
    for (int b = 0; b < MultibandDynamics::kBands; ++b)
    {
        md.setBoostCap(b, 30.0f);
        md.setUpwardRatio(b, 20.0f);
        md.setDownwardRatio(b, 20.0f);
    }
    md.setTimeScale(0.1f);
    uint32_t s = 7u;
    auto rnd = [&s] { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s * (1.0f / 4294967296.0f) * 2.0f - 1.0f; };
    float peak = 0.0f;
    bool finite = true;
    std::vector<float> first(2000);
    for (int i = 0; i < 10 * 48000; ++i)
    {
        const float x = rnd() * ((i / 12000) % 2 ? 1.0f : 1e-4f);
        const float y = md.process(x);
        if (i < 2000)
            first[static_cast<size_t>(i)] = y;
        finite = finite && std::isfinite(y);
        peak = std::max(peak, std::fabs(y));
    }
    REQUIRE(finite);
    REQUIRE(peak <= 207.0f);

    md.reset();
    s = 7u;
    for (int i = 0; i < 2000; ++i)
    {
        const float x = rnd() * ((i / 12000) % 2 ? 1.0f : 1e-4f);
        REQUIRE(md.process(x) == first[static_cast<size_t>(i)]);
    }
}

namespace {

// Band magnitude (dB) of an LR4 split, as in test_Crossover.cpp.
double lr4Db(double f, double fc, bool high)
{
    const double w = std::pow(std::tan(M_PI * f / kSr) / std::tan(M_PI * fc / kSr), 4.0);
    return 20.0 * std::log10((high ? w : 1.0) / (1.0 + w));
}

} // namespace

TEST_CASE("MultibandDynamics: stereo link follows the louder channel either side", "[mbdyn]")
{
    // L = 0.1·R: the right channel's mean square is the larger, so both get
    // its gains and left = 0.1·right (bound as in the stereo link test
    // above).  A link that read only the left channel would leave the right
    // one 20 dB under its gain: the loud right half would be ≈ 6 dB louder.
    auto md = makeMid();
    const auto x = sine1k(0.9, 48000);
    for (size_t i = 0; i < x.size(); ++i)
    {
        const float v = x[i] * (i % 9000 < 4500 ? 1.0f : 0.01f);
        float l = 0.1f * v, r = v;
        md.process(l, r);
        REQUIRE_THAT(l, WithinAbs(0.1f * r, 1e-6));
    }
    // The settled gain is the one the louder (right) channel's level asks
    // for: amplitude 0.9 → −6.05 dB at 4:1 (within the 0.1 dB of the file
    // header).
    auto md2 = makeMid();
    const auto y = sine1k(0.9, kSettle);
    for (float v : y)
    {
        float l = 0.1f * v, r = v;
        md2.process(l, r);
    }
    const double level = toDb(0.9 / std::sqrt(2.0)) + midDbAt1k();
    REQUIRE_THAT(md2.getGainDb(MultibandDynamics::Mid),
                 WithinAbs(-(level - MultibandDynamics::kDefaultUpperDb) * 0.75, 0.1));
}

TEST_CASE("MultibandDynamics: nothing at or under the floor is boosted", "[mbdyn]")
{
    // A −100 dBFS-peak sine (mid RMS −103 dB) with the default −90 dBFS
    // floor: the detector rises from −150 dB to −103 dB and never crosses
    // the floor, so every gain is exactly 0 dB and the output is the
    // crossover sum bit for bit (factor 1 + 1·(2⁰·1 − 1) = 1 exactly).
    const double amp = 1e-5;
    const auto x = sine1k(amp, kSettle + kPeriod * kCycles);
    auto md = makeMid();
    Crossover xo;
    xo.prepare(kSr);
    xo.setFrequencies(100.0f, 10000.0f);
    for (float v : x)
    {
        const float y = md.process(v);
        const auto b = xo.process(v);
        REQUIRE(y == b.low + b.mid + b.high);
    }
    for (int b = 0; b < MultibandDynamics::kBands; ++b)
        REQUIRE(md.getGainDb(b) == 0.0f);

    // Floor lowered to −120 dBFS: the boost is min(slope, cap, L − floor)
    // = min(47.3, 21.4, 17.0) = L + 120 dB, within the file header's 0.1 dB.
    auto lowered = makeMid();
    lowered.setFloor(MultibandDynamics::Mid, -120.0f);
    const auto y = run(lowered, x);
    const double level = toDb(amp / std::sqrt(2.0)) + midDbAt1k();
    REQUIRE_THAT(lowered.getGainDb(MultibandDynamics::Mid), WithinAbs(level + 120.0, 0.1));
    REQUIRE_THAT(toDb(fundamentalAmp(y, kSettle) / amp), WithinAbs(level + 120.0 + midDbAt1k(), 0.1));
}

TEST_CASE("MultibandDynamics: intermediate depth blends gain and output gain", "[mbdyn]")
{
    // Band factor F = 1 + d·(g·o − 1).  Its log-sensitivity to g is
    // d·g·o / F ≤ 1 (F ≥ d·g·o), so the curve's 0.1 dB tolerance (file
    // header) carries over to F.  Amplitude 0.9 at 4:1: g = −6.05 dB.
    const double amp = 0.9;
    const double level = toDb(amp / std::sqrt(2.0)) + midDbAt1k();
    const double gDb = -(level - MultibandDynamics::kDefaultUpperDb) * 0.75;
    for (float depth : { 0.25f, 0.5f, 0.75f })
        for (float outDb : { 0.0f, 6.0f, -6.0f })
        {
            auto md = makeMid();
            md.setDepth(depth);
            md.setOutputGain(MultibandDynamics::Mid, outDb);
            const auto y = run(md, sine1k(amp, kSettle + kPeriod * kCycles));
            const double f = 1.0 + depth * (std::pow(10.0, (gDb + outDb) / 20.0) - 1.0);
            INFO("depth " << depth << " out " << outDb);
            REQUIRE_THAT(toDb(fundamentalAmp(y, kSettle) / amp), WithinAbs(toDb(f) + midDbAt1k(), 0.1));
        }
}

TEST_CASE("MultibandDynamics: attack acts on rises, release on falls", "[mbdyn]")
{
    // Loud L₁ = −3.93 dB (amplitude 0.9, target −6.05 dB) and quiet
    // L₂ = −43.93 dB (amplitude 0.009, target +2.95 dB), 1 s each, then
    // 30 ms of the other.  Every target lies in [−6.08, +2.98] dB (the
    // ±0.026 dB ripple of the file header × slope 0.75), and the gain
    // starts within that ripple of its settled value.  Rising, the gain
    // moves only on the release pole, falling only on the attack pole, so
    // by time t it has risen at most (2.98 − g₀)·(1 − e^(−t/τ_r)) and
    // fallen at most (g₀ + 6.08)·(1 − e^(−t/τ_a)).
    //  • Fall, release 500 ms: g ≤ −6.02 + 9.0·(1 − e^(−0.06)) = −5.50 dB.
    //  • Rise, attack 500 ms: g ≥ 2.92 − 9.0·(1 − e^(−0.06)) = 2.39 dB.
    //  • Fall, release 1 ms: the window's mean square, ms₂ + (ms₁ − ms₂)·
    //    e^(−t/10 ms), passes T_u (0.063) at 18.6 ms; from then on the
    //    level sits between the thresholds and the target is exactly 0, so
    //    by 30 ms |g| ≤ 6.08·e^(−11.4 ms / 1 ms) = 7e−5 dB, from below.
    //  • Rise, attack 1 ms: at 30 ms the mean square is ms₁·(1 − 0.9999·
    //    e^(−3)) → L₁ − 0.22 dB, target −5.89 dB, falling 0.017 dB/ms; the
    //    pole lags 1 ms (0.017 dB) and the ripple adds 0.026 dB → g ≤ −5.8.
    const int t = static_cast<int>(0.030 * kSr);
    auto measure = [&](float attack, float release, bool fall) {
        auto md = makeMid();
        md.setAttack(MultibandDynamics::Mid, attack);
        md.setRelease(MultibandDynamics::Mid, release);
        const double a1 = fall ? 0.9 : 0.009;
        const double a2 = fall ? 0.009 : 0.9;
        for (int i = 0; i < kSettle + t; ++i)
            md.process(static_cast<float>((i < kSettle ? a1 : a2) * std::sin(2.0 * M_PI * i / kPeriod)));
        return md.getGainDb(MultibandDynamics::Mid);
    };
    REQUIRE(measure(0.001f, 0.5f, true) <= -5.50f); // slow release holds the cut
    const float fastRelease = measure(0.5f, 0.001f, true);
    REQUIRE(fastRelease >= -1e-4f);                  // fast release lets go
    REQUIRE(fastRelease <= 0.0f);
    REQUIRE(measure(0.5f, 0.001f, false) >= 2.39f); // slow attack keeps the boost
    REQUIRE(measure(0.001f, 0.5f, false) <= -5.8f); // fast attack cuts at once
}

TEST_CASE("MultibandDynamics: the low and high bands compress per the curve", "[mbdyn]")
{
    // Low band: 400 Hz (period 120) with splits 4 kHz / 16 kHz —
    // low(400 Hz) = −0.0008 dB, mid leak −81 dB.  High band: 12 kHz
    // (period 4) with splits 400 Hz / 1.2 kHz — high = −0.0003 dB, mid leak
    // −88 dB.  Time scale 3 (30 ms RMS window) keeps the 800 Hz detector
    // ripple at 1/(2π·800·0.03) = 0.66 % → ±0.029 dB.  3 s of settling: the
    // release is 300 ms here, so the +2.95 dB boost is within
    // 2.95·e^(−(3 − 0.3) s / 0.3 s) = 3.6e−4 dB (the 30 ms window is
    // settled by 0.3 s).  Same 0.1 dB tolerance.  Cases: amplitude 0.9 (down, −6.05 dB) and 0.009
    // (up, +2.95 dB).
    struct Case { MultibandDynamics::Band band; int period; float f1, f2; bool high; };
    for (auto c : { Case{ MultibandDynamics::Low, 120, 4000.0f, 16000.0f, false },
                    Case{ MultibandDynamics::High, 4, 400.0f, 1200.0f, true } })
        for (double amp : { 0.9, 0.009 })
        {
            MultibandDynamics md;
            md.prepare(kSr);
            md.setCrossoverFrequencies(c.f1, c.f2);
            md.setTimeScale(3.0f);
            const int cycles = 9600 / c.period;
            constexpr int kLongSettle = 3 * 48000;
            const auto y = [&] {
                auto x = tone(c.period, amp, kLongSettle + c.period * cycles);
                for (auto& v : x)
                    v = md.process(v);
                return x;
            }();
            const double f = kSr / c.period;
            const double bandDb = c.high ? lr4Db(f, c.f2, true) : lr4Db(f, c.f1, false);
            const double level = toDb(amp / std::sqrt(2.0)) + bandDb;
            const double gain = level > MultibandDynamics::kDefaultUpperDb
                                    ? -(level - MultibandDynamics::kDefaultUpperDb) * 0.75
                                    : (MultibandDynamics::kDefaultLowerDb - level) * 0.75;
            INFO("band " << c.band << " amp " << amp << " gain " << gain);
            REQUIRE_THAT(md.getGainDb(c.band), WithinAbs(gain, 0.1));
            REQUIRE_THAT(toDb(toneAmp(y, kLongSettle, c.period, cycles) / amp), WithinAbs(gain + bandDb, 0.1));
        }
}

TEST_CASE("MultibandDynamics: prepare at a new sample rate keeps the times in seconds", "[mbdyn]")
{
    // After a fall from amplitude 0.9 to 0.009 the gain releases from
    // −6.05 dB (default release 100 ms) and first reaches −3 dB at the same
    // time in seconds at 48 and 96 kHz.  Bracket: the target stays ≤ 0
    // until the window's mean square falls under −40 dB (88 ms), so the
    // gain is no higher than −6.02·e^(−t/0.1 s) (−6.02: settled gain +
    // ripple) — not at −3 dB before 69.7 ms; and the target is exactly 0
    // from 18.6 ms (the window passes T_u; see the attack / release test),
    // with the gain ≥ −6.08 dB then, so it is at −3 dB by 18.7 +
    // 100·ln(6.08/3) = 89.3 ms.  At the crossing the target is 0 and the
    // gain rises at 3 dB / 0.1 s = 30 dB/s.  The two rates differ by the
    // one-poles' sampling (≤ 1 sample, 21 µs) and the ripple's path
    // through the first 18.6 ms (≤ 0.026 dB × 0.008 through the gain pole =
    // 2e−4 dB → 7 µs).  Tolerance 0.2 ms: ×5 over that.  Times kept in
    // samples from 48 kHz would bring the 96 kHz crossing to about half.
    auto crossing = [](float sr) {
        MultibandDynamics md;
        md.prepare(48000.0f);
        md.prepare(sr);
        md.setCrossoverFrequencies(100.0f, 10000.0f);
        const int settle = static_cast<int>(sr);
        for (int i = 0;; ++i)
        {
            const double a = i < settle ? 0.9 : 0.009;
            md.process(static_cast<float>(a * std::sin(2.0 * M_PI * 1000.0 * i / sr)));
            if (i >= settle && md.getGainDb(MultibandDynamics::Mid) >= -3.0f)
                return (i - settle) / static_cast<double>(sr);
        }
    };
    const double t48 = crossing(48000.0f);
    const double t96 = crossing(96000.0f);
    INFO("48k " << t48 << " s, 96k " << t96 << " s");
    REQUIRE(t48 >= 0.0697);
    REQUIRE(t48 <= 0.0893);
    REQUIRE_THAT(t96, WithinAbs(t48, 0.0002));
}

TEST_CASE("MultibandDynamics: an onset after silence is not boosted", "[mbdyn]")
{
    // 0.5 s of silence, then a 1 kHz tone (amplitude 0.9 and 0.1), default
    // curve.  The mid band's window passes −40 dB within ≈ 10 samples of
    // the onset (0.9: two samples of the tone already put Σx² past
    // 1e−4 / (1 − e^(−1/480)) = 0.048; 0.1 takes ≈ 10; the 10 kHz LP adds
    // ≈ 2 samples of group delay), and while it is in the boost range the
    // gain rises only on the release pole, by ≤ cap·(1 − e^(−1/4800)) =
    // 4.5e−3 dB a sample: ≤ 12 samples → ≤ 0.054 dB; limit 0.1 dB (×1.8;
    // ballistics on the level instead would reach the 21.43 dB cap).  The output then follows
    // the crossover sum: |out| ≤ 10^(0.1/20)·(|ref| + |low| + |high|) +
    // 11.8·(|low| + |high|) (ref = depth-0 sum; the side bands may be
    // boosted up to the cap, 11.8×, as quiet bands are), computed sample
    // by sample from a reference crossover.  Smoothing the level instead
    // would lift these onsets ×10.
    for (double amp : { 0.9, 0.1 })
    {
        auto md = makeMid();
        Crossover xo;
        xo.prepare(kSr);
        xo.setFrequencies(100.0f, 10000.0f);
        const int silence = kSr / 2;
        float maxGain = -100.0f;
        double worst = 0.0;
        for (int i = 0; i < silence + 4800; ++i)
        {
            const float x = i < silence ? 0.0f
                                        : static_cast<float>(amp * std::sin(2.0 * M_PI * (i - silence) / kPeriod));
            const float y = md.process(x);
            const auto b = xo.process(x);
            const double side = std::fabs(b.low) + std::fabs(b.high);
            const double bound = std::pow(10.0, 0.1 / 20.0) * (std::fabs(b.low + b.mid + b.high) + side)
                                 + 11.8 * side;
            worst = std::max(worst, std::fabs(y) - bound);
            maxGain = std::max(maxGain, md.getGainDb(MultibandDynamics::Mid));
        }
        INFO("amp " << amp << " max mid gain " << maxGain);
        REQUIRE(maxGain <= 0.1f);
        REQUIRE(worst <= 1e-6); // float rounding of three products, values ≤ 2
    }
}
