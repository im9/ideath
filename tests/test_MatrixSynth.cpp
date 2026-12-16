#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/MatrixFM.h>
#include <ideath/MatrixSynth.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <utility>
#include <vector>

using Catch::Matchers::WithinAbs;
using ideath::MatrixFM;
using ideath::MatrixFM6;
using ideath::MatrixSynth;
using ideath::MatrixSynth6;
using Kind = ideath::MatrixKind;
using Mode = ideath::MatrixFilterMode;

// 48 kHz throughout: 1 s windows put every integer-Hz component on an exact
// DFT bin.
static constexpr float kSR = 48000.0f;
static constexpr double kPi = 3.14159265358979323846;
static constexpr float kMaxIndex = MatrixSynth6::kMaxModIndex;
// 10 ms glide at 48 kHz (kSmoothingSeconds · sr).
static constexpr int kGlide = 480;
// 1 ms retrigger fade at 48 kHz (kChokeSeconds · sr).
static constexpr int kChoke = 48;

namespace {

/// Complex amplitude of `hz` in y[start, start + n): 2/n Σ y·e^(−jωi).
/// Exact for a component with a whole number of periods in the window.
std::complex<double> bin(const std::vector<float>& y, int start, int n, double hz)
{
    const double w = 2.0 * kPi * hz / kSR;
    double re = 0.0, im = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double v = y[static_cast<size_t>(start + i)];
        re += v * std::cos(w * i);
        im -= v * std::sin(w * i);
    }
    return { 2.0 * re / n, 2.0 * im / n };
}

double binAmp(const std::vector<float>& y, int start, int n, double hz)
{
    return std::abs(bin(y, start, n, hz));
}

/// Sine-phase coefficient b in y ≈ b·sin(ωi) (window from i = 0 at
/// `start`): −Im of the complex amplitude.
double sineCoef(const std::vector<float>& y, int start, int n, double hz)
{
    return -bin(y, start, n, hz).imag();
}

/// Bessel J_n(x), n ≥ 0, power series (as in test_MatrixFM.cpp: 80 terms
/// converge for x ≤ 15 to ≈ 1e-11).
double besselJ(int n, double x)
{
    double term = 1.0;
    for (int i = 1; i <= n; ++i) term *= (x / 2.0) / i;
    double sum = term;
    for (int k = 1; k < 80; ++k)
    {
        term *= -(x / 2.0) * (x / 2.0) / (k * static_cast<double>(k + n));
        sum += term;
    }
    return sum;
}

template <class V>
std::vector<float> render(V& v, int n)
{
    std::vector<float> y(static_cast<size_t>(n));
    for (auto& s : y) s = v.process();
    return y;
}

/// Neutral patch (called while idle, so values apply at once): every
/// operator a Tone at shape 0, ratio 1, level 1, instant attack, sustain 1,
/// velocity ignored, no loop / pitch envelope; operator 0 the only carrier;
/// no modulation.
template <class S>
void neutral(S& s, float freq)
{
    constexpr int ops = S::kNumOperators;
    s.prepare(kSR);
    s.setFrequency(freq);
    for (int op = 0; op < ops; ++op)
    {
        s.setKind(op, Kind::Tone);
        s.setShape(op, 0.0f);
        s.setRatio(op, 1.0f);
        s.setDetune(op, 0.0f);
        s.setLevel(op, 1.0f);
        s.setAttack(op, 0.0f);
        s.setDecay(op, 0.05f);
        s.setSustain(op, 1.0f);
        s.setRelease(op, 0.05f);
        s.setVelocitySensitivity(op, 0.0f);
        s.setLoop(op, false);
        s.setPitchStart(op, 1.0f);
        s.setOutput(op, op == 0 ? 1.0f : 0.0f);
        for (int dst = 0; dst < ops; ++dst) s.setModulation(op, dst, 0.0f);
    }
}

uint32_t gRng = 0x13579BDFu;
float urand()
{
    gRng ^= gRng << 13;
    gRng ^= gRng >> 17;
    gRng ^= gRng << 5;
    return static_cast<float>(gRng >> 8) * (1.0f / 16777216.0f);
}

} // namespace

// ---------------------------------------------------------------------------
// Tone at shape 0 is MatrixFM
// ---------------------------------------------------------------------------

namespace {

/// Same patch and event script on a MatrixFM-family voice (edges in
/// radians) and a MatrixSynth-family voice (amounts); the amount a maps to
/// radians as clamp(a, 0, 1) · kMaxModIndex, computed here exactly as the
/// voice computes it.
template <class FM, class Syn>
int identityMismatches(bool oversample, bool phaseReset, uint32_t seed)
{
    constexpr int ops = FM::kNumOperators;
    FM fm;
    Syn syn;
    gRng = seed;
    float amount[ops][ops];
    for (auto& row : amount)
        for (auto& a : row) a = urand() < 0.4f ? urand() * 0.5f : 0.0f;
    auto setup = [&](auto& v) {
        v.setOversampling(oversample);
        v.prepare(kSR);
        v.setPhaseReset(phaseReset);
    };
    setup(fm);
    setup(syn);
    for (int op = 0; op < ops; ++op)
    {
        const float r = 0.5f + urand() * 8.0f, c = urand() * 40.0f - 20.0f, l = 0.3f + 0.7f * urand();
        const float a = urand() * 0.01f, d = 0.02f + urand() * 0.3f, s = urand() < 0.3f ? 0.0f : urand();
        const float rel = 0.01f + urand() * 0.2f, vs = urand(), o = urand() < 0.4f ? urand() : 0.0f;
        auto apply = [&](auto& v) {
            v.setRatio(op, r);
            v.setDetune(op, c);
            v.setLevel(op, l);
            v.setAttack(op, a);
            v.setDecay(op, d);
            v.setSustain(op, s);
            v.setRelease(op, rel);
            v.setVelocitySensitivity(op, vs);
            v.setOutput(op, o);
        };
        apply(fm);
        apply(syn);
        for (int dst = 0; dst < ops; ++dst)
        {
            syn.setModulation(op, dst, amount[op][dst]);
            fm.setModulation(op, dst, std::clamp(amount[op][dst], 0.0f, 1.0f) * kMaxIndex);
        }
    }
    const float f0 = 110.0f + urand() * 400.0f;
    fm.setFrequency(f0);
    syn.setFrequency(f0);
    fm.noteOn(0.9f);
    syn.noteOn(0.9f);
    int mismatches = 0;
    for (int n = 0; n < 48000; ++n)
    {
        auto both = [&](auto&& f) { f(fm); f(syn); };
        if (n % 100 == 0) both([&](auto& v) { v.setFrequency(80.0f + 0.01f * n); });
        if (n == 3000)
        {
            fm.setModulation(1, 0, 0.7f * kMaxIndex);
            syn.setModulation(1, 0, 0.7f);
        }
        if (n == 3100) both([](auto& v) { v.setOutput(1, 0.7f); });
        if (n == 5000) both([](auto& v) { v.setLevel(2, 0.0f); });
        if (n == 9000) both([](auto& v) { v.noteOn(0.3f); });
        if (n == 9020) both([](auto& v) { v.noteOff(); });
        if (n == 20000) both([](auto& v) { v.noteOn(1.0f); });
        if (n == 30000) both([](auto& v) { v.noteOff(); });
        if (n == 40000)
            both([&](auto& v) {
                v.setOversampling(!oversample);
                v.noteOn(0.8f);
            });
        const float a = fm.process();
        const float b = syn.process();
        if (a != b || fm.isActive() != syn.isActive()) ++mismatches;
    }
    return mismatches;
}

} // namespace

TEST_CASE("MatrixSynth: Tone at shape 0 reproduces MatrixFM sample for sample", "[matrixsynth][identity]")
{
    // Header: a Tone at shape 0 computes MatrixFM's phase sum and
    // std::sin(2π·float(phase) + pm)·gain in the same order, the pitch
    // envelope multiplier 1 leaves the increment exact (x·1.0 = x), and the
    // edge glides run in radians from the same targets — so the samples are
    // bit-identical, isActive included, through feedback, live rewiring,
    // retrigger fades, releases and a 1×/2× switch.
    for (uint32_t seed = 1; seed <= 6; ++seed)
    {
        const bool os = (seed & 1) != 0;
        const bool reset = seed % 3 != 0;
        REQUIRE(identityMismatches<MatrixFM6, MatrixSynth6>(os, reset, seed * 7919u) == 0);
        REQUIRE(identityMismatches<MatrixFM, MatrixSynth>(os, reset, seed * 104729u) == 0);
    }
}

// ---------------------------------------------------------------------------
// Shapes
// ---------------------------------------------------------------------------

namespace {

std::vector<float> shapeNote(float shape, float freq, int n)
{
    MatrixSynth6 s;
    neutral(s, freq);
    s.setShape(0, shape);
    s.noteOn(1.0f);
    return render(s, n);
}

// Expected sine-phase harmonic coefficient relative to the fundamental.
double shapeHarmonic(int shapeIndex, int k)
{
    switch (shapeIndex)
    {
        case 0: return (k & 1) ? (((k - 1) / 2) % 2 == 0 ? 1.0 : -1.0) / (k * static_cast<double>(k)) : 0.0; // triangle
        case 1: return 1.0 / k;                                                                               // saw
        default: return (k & 1) ? 1.0 / k : 0.0;                                                             // square
    }
}

} // namespace

TEST_CASE("MatrixSynth: shape end points are triangle, saw and square in sine phase", "[matrixsynth][shape]")
{
    // 300 Hz at 48 kHz: h = 0.5 / (300/48000) = 80 harmonics fit below
    // Nyquist; roughLog2(80) = 6 + (80/64 − 1) = 6.25, so the 32- and
    // 64-harmonic tables are crossfaded with weight t = 0.25 on the richer:
    // harmonics 1–32 at full level, 33–64 at 0.25, none above 64.
    //
    // Tolerances: linear interpolation of a 4096-sample table scales
    // harmonic k by ≈ sinc²(k/4096) (≤ (π·64/4096)²/3 = 8e-4 below 1 at
    // k = 64) and its error is ≤ (πk/4096)²/2 of that harmonic's amplitude
    // per sample (second-derivative bound), ≤ 1.2e-3 at k = 64; float
    // phase (2^-25 cycle) adds ≤ 2π·64·3e-8 = 1.2e-5 relative.  So a ratio
    // to the fundamental holds to 2e-3 relative; absent harmonics carry
    // only the interpolation error: the DFT of an error bounded by E is
    // ≤ 2E, E ≤ Σ_k A_k (πk/4096)²/2 ≤ 2e-4 for the saw (the largest),
    // hence 4e-4.
    const float freq = 300.0f;
    const int n = 48000;
    const struct { float shape; int index; } cases[] = { { 1.0f / 3.0f, 0 }, { 2.0f / 3.0f, 1 }, { 1.0f, 2 } };
    for (const auto& c : cases)
    {
        const auto y = shapeNote(c.shape, freq, n);
        const double b1 = sineCoef(y, 0, n, freq);
        REQUIRE(b1 > 0.5); // in sine phase (fundamental is +sin)
        for (int k = 2; k <= 79; ++k)
        {
            const double expected = k <= 32 ? shapeHarmonic(c.index, k) : k <= 64 ? 0.25 * shapeHarmonic(c.index, k) : 0.0;
            const double got = sineCoef(y, 0, n, freq * k) / b1;
            REQUIRE_THAT(got, WithinAbs(expected, 2e-3 * std::abs(expected) + 4e-4 / b1));
            // No cosine component: every shape is odd about φ = 0.
            REQUIRE(std::abs(bin(y, 0, n, freq * k).real()) <= 4e-4);
        }
        float peak = 0.0f;
        for (float v : y) peak = std::max(peak, std::fabs(v));
        // Peak-normalised tables (each level ≤ 1), linear interpolation
        // cannot leave the table's range, and the level crossfade is convex.
        REQUIRE(peak <= 1.0f + 1e-6f);
    }
}

TEST_CASE("MatrixSynth: shape 0 is the sine and shape morphs crossfade neighbours", "[matrixsynth][shape]")
{
    // Shape 0 runs std::sin (identity test).  Shape ⅙ is the midpoint of
    // sine → triangle: fundamental = (1 + b_tri)/2 where b_tri is the
    // triangle's own fundamental; checked against the two end points
    // rendered separately (crossfade is linear in the sample values, and
    // the DFT is linear).  Tolerance: the three renders differ only by the
    // crossfade's float rounding (≤ 2 roundings of 2^-24), 1e-6.
    const float freq = 300.0f;
    const int n = 48000;
    const auto sine = shapeNote(0.0f, freq, n);
    const auto tri = shapeNote(1.0f / 3.0f, freq, n);
    const auto mid = shapeNote(1.0f / 6.0f, freq, n);
    for (int k : { 1, 3, 5 })
    {
        const double expected = 0.5 * (sineCoef(sine, 0, n, freq * k) + sineCoef(tri, 0, n, freq * k));
        REQUIRE_THAT(sineCoef(mid, 0, n, freq * k), WithinAbs(expected, 1e-6));
    }
    REQUIRE_THAT(binAmp(sine, 0, n, freq), WithinAbs(1.0, 1e-5));
}

TEST_CASE("MatrixSynth: shapes stay band-limited at high pitch", "[matrixsynth][shape][alias]")
{
    // 3700 Hz at 48 kHz: h = 6.49, roughLog2 = 2.62 → the 2- and
    // 4-harmonic tables, highest partial 4·3700 = 14.8 kHz < 24 kHz, so
    // nothing folds; a naive saw would put 3 harmonics above Nyquist (folded
    // to non-harmonic bins).  Residual after removing harmonics 1–6 (bins
    // exact in a 1 s window): only interpolation error, ≤ Σ_k A_k
    // (πk/4096)²/2 ≈ 1e-6 for k ≤ 4, plus float phase ≤ 2π·4·3e-8 = 8e-7 —
    // 1e-5 RMS bounds both with margin.
    const float freq = 3700.0f;
    const int n = 48000;
    for (float shape : { 1.0f / 3.0f, 2.0f / 3.0f, 1.0f })
    {
        const auto y = shapeNote(shape, freq, n);
        std::vector<std::complex<double>> h;
        for (int k = 1; k <= 6; ++k) h.push_back(bin(y, 0, n, freq * k));
        double res = 0.0;
        for (int i = 0; i < n; ++i)
        {
            double model = 0.0;
            for (int k = 1; k <= 6; ++k)
            {
                const double w = 2.0 * kPi * freq * k / kSR * i;
                model += h[static_cast<size_t>(k - 1)].real() * std::cos(w) - h[static_cast<size_t>(k - 1)].imag() * std::sin(w);
            }
            const double e = y[static_cast<size_t>(i)] - model;
            res += e * e;
        }
        REQUIRE(std::sqrt(res / n) <= 1e-5);
        REQUIRE(binAmp(y, 0, n, freq * 5) <= 1e-5); // 18.5 kHz: above the 4-harmonic table
    }
}

TEST_CASE("MatrixSynth: at 2x the shape tables keep harmonics up to 0.75·sr", "[matrixsynth][shape][alias][oversampling]")
{
    // Header (Aliasing): the limit is 0.375 cycles per 2× sample.  A saw at
    // 1500 Hz at 48 kHz: at 2× h = 0.375·96000/1500 = 24, roughLog2(24) =
    // 4.5 (exponent 4, mantissa 0.5) → the 16-harmonic table at weight 0.5
    // with the 8-harmonic one, so harmonics 9 and 10 (13.5, 15 kHz) come out
    // at 0.5/k of the fundamental; at 1× h = 0.5·48000/1500 = 16 → exactly
    // the 8-harmonic table: harmonic 9 absent.  Tolerance: the decimator's
    // pass-band ripple ≈ 1e-4 (Antialiasing.h) on each of the two bins
    // (2e-4 of the ratio) plus the 1e-5 table interpolation residual of the
    // test above.  Window from 0.1 s (past the onset and the 11-sample
    // latency), 1 s long: whole periods.
    const float freq = 1500.0f;
    const int n = 48000, start = 4800;
    for (bool os : { false, true })
    {
        MatrixSynth6 s;
        neutral(s, freq);
        s.setOversampling(os);
        s.setShape(0, 2.0f / 3.0f);
        s.noteOn(1.0f);
        const auto y = render(s, start + n);
        const double b1 = binAmp(y, start, n, freq);
        for (int k : { 9, 10 })
        {
            const double expected = os ? 0.5 / k : 0.0;
            REQUIRE_THAT(binAmp(y, start, n, freq * k) / b1, WithinAbs(expected, 2e-4 * expected + 1e-5));
        }
    }
}

// ---------------------------------------------------------------------------
// Edge amount 0 and continuity, every kind
// ---------------------------------------------------------------------------

namespace {

// op 0: modulator Tone sine at `modRatio`, output 0; op 1: kind under test,
// output 1.  Amount `a` on edge 0 → 1.
std::vector<float> edgeNote(Kind kind, float a, bool withEdge, float modRatio, int n)
{
    MatrixSynth6 s;
    neutral(s, 1000.0f);
    s.setOutput(0, 0.0f);
    s.setOutput(1, 1.0f);
    s.setRatio(0, modRatio);
    s.setKind(1, kind);
    s.setShape(1, kind == Kind::Tone ? 0.0f : 0.5f);
    s.setFoldGain(1, 2.0f);
    s.setFilterResonance(1, 0.5f);
    s.setNoiseWidth(1, 0.2f);
    if (withEdge) s.setModulation(0, 1, a);
    s.noteOn(1.0f);
    return render(s, n);
}

} // namespace

TEST_CASE("MatrixSynth: an edge at amount 0 is exactly no edge, for every kind", "[matrixsynth][edges]")
{
    // Header ("Edges"): every form reduces to the no-edge result at d = 0 —
    // a term 0·x = 0 or a factor 1 − 0 + 0·x = 1, exact in IEEE arithmetic
    // for finite x.
    for (Kind k : { Kind::Tone, Kind::Noise, Kind::Ring, Kind::Fold, Kind::Filter })
    {
        const auto with = edgeNote(k, 0.0f, true, 1.5f, 9600);
        const auto without = edgeNote(k, 0.0f, false, 1.5f, 9600);
        REQUIRE(with == without);
    }
}

TEST_CASE("MatrixSynth: raising an amount from 0 changes the output continuously", "[matrixsynth][edges]")
{
    // |y(ε) − y(0)| ≤ C·ε per kind (no jump at 0), ε = 1e-3, input x a
    // sine of amplitude 1 at fm = 1 kHz (modulator ratio 1), output 1:
    //   Tone:   phase deviation ε·4π·x → |Δy| ≤ 4π·ε.
    //   Ring:   Δfactor = ε·(x − 1), |x − 1| ≤ 2, |wave| ≤ 1 → ≤ 2ε.
    //   Fold:   Δu = ε·x ≤ ε; sin(π/2·G·u) is (π/2·G)-Lipschitz and the ADAA
    //           mean of a Lipschitz function moves by no more; the DC
    //           blocker's Σ|h| = 2 → ≤ π·G·ε (G = 2).
    //   Filter: input ε·x through the normalised filter, Σ|h| ≤ 2.5 → 2.5ε.
    //   Noise:  centre phase moves by Σ inc·ε·x cycles; a sine's running
    //           sum is ≤ 1/sin(π·fm/sr) → |Δy| ≤ 2π·inc·ε/sin(π·fm/sr)
    //           (|r| ≤ 1), inc = 1000/48000.
    // Plus float rounding of the two renders (≤ 1e-6 each).
    const float eps = 1e-3f;
    const double inc = 1000.0 / kSR;
    const struct { Kind kind; double bound; } cases[] = {
        { Kind::Tone, 4.0 * kPi * eps },
        { Kind::Ring, 2.0 * eps },
        { Kind::Fold, kPi * 2.0 * eps },
        { Kind::Filter, 2.5 * eps },
        { Kind::Noise, 2.0 * kPi * inc * eps / std::sin(kPi * 1000.0 / kSR) },
    };
    for (const auto& c : cases)
    {
        const auto a = edgeNote(c.kind, 0.0f, true, 1.0f, 24000);
        const auto b = edgeNote(c.kind, eps, true, 1.0f, 24000);
        double m = 0.0;
        for (size_t i = 0; i < a.size(); ++i) m = std::max(m, static_cast<double>(std::fabs(a[i] - b[i])));
        REQUIRE(m <= c.bound + 2e-6);
        REQUIRE(m > 0.0); // the edge does act
    }
}

// ---------------------------------------------------------------------------
// Ring
// ---------------------------------------------------------------------------

TEST_CASE("MatrixSynth: Ring with nothing routed is the Tone wave; amount sets the AM depth", "[matrixsynth][ring]")
{
    // No input: factor 1 exactly → wave·1·gain = wave·gain, bit-identical to
    // a Tone of the same shape with no inputs.
    {
        MatrixSynth6 a, b;
        neutral(a, 440.0f);
        neutral(b, 440.0f);
        a.setShape(0, 0.4f);
        b.setShape(0, 0.4f);
        b.setKind(0, Kind::Ring);
        a.noteOn(1.0f);
        b.noteOn(1.0f);
        REQUIRE(render(a, 9600) == render(b, 9600));
    }
    // Carrier 1 kHz sine (op 1, Ring), modulator 500 Hz sine (op 0, ratio
    // 0.5, a lower index → this sample).  out = sin c · (1 − d + d·sin m) =
    // (1 − d)·sin c + d/2·[cos(c − m) − cos(c + m)]: carrier 1 − d,
    // sidebands at 500 / 1500 Hz each d/2.  Exact DFT bins in 1 s; float
    // rounding ≤ 1e-6 per sample → 1e-5.
    for (float d : { 0.25f, 1.0f })
    {
        MatrixSynth6 s;
        neutral(s, 1000.0f);
        s.setOutput(0, 0.0f);
        s.setOutput(1, 1.0f);
        s.setRatio(0, 0.5f);
        s.setKind(1, Kind::Ring);
        s.setModulation(0, 1, d);
        s.noteOn(1.0f);
        const auto y = render(s, 48000);
        REQUIRE_THAT(binAmp(y, 0, 48000, 1000.0), WithinAbs(1.0 - d, 1e-5));
        REQUIRE_THAT(binAmp(y, 0, 48000, 500.0), WithinAbs(d / 2.0, 1e-5));
        REQUIRE_THAT(binAmp(y, 0, 48000, 1500.0), WithinAbs(d / 2.0, 1e-5));
    }
}

TEST_CASE("MatrixSynth: Ring with several inputs multiplies their factors", "[matrixsynth][ring]")
{
    // Header: out = wave · Π(1 − dᵢ + dᵢ·xᵢ).  Both amounts 1 with sines at
    // 500 Hz (op 0) and 2 kHz (op 2, a higher index → one sample late, a
    // phase shift only): sin c · sin m₁ · sin m₂ (c = 1 kHz) has four lines
    // of amplitude 1/4 at |c ± m₁ ± m₂|: 1000 − 500 + 2000 = 2500,
    // 1000 + 500 + 2000 = 3500, |1000 − 500 − 2000| = 1500 and
    // |1000 + 500 − 2000| = 500 Hz.
    MatrixSynth6 s;
    neutral(s, 1000.0f);
    s.setOutput(0, 0.0f);
    s.setOutput(1, 1.0f);
    s.setRatio(0, 0.5f);
    s.setRatio(2, 2.0f);
    s.setKind(1, Kind::Ring);
    s.setModulation(0, 1, 1.0f);
    s.setModulation(2, 1, 1.0f);
    s.noteOn(1.0f);
    const auto y = render(s, 48000);
    for (double hz : { 500.0, 1500.0, 2500.0, 3500.0 })
        REQUIRE_THAT(binAmp(y, 0, 48000, hz), WithinAbs(0.25, 1e-5));
    REQUIRE(binAmp(y, 0, 48000, 1000.0) <= 1e-5);
    float peak = 0.0f;
    for (float v : y) peak = std::max(peak, std::fabs(v));
    REQUIRE(peak <= 1.0f + 1e-6f); // each factor within ±1
}

TEST_CASE("MatrixSynth: Ring stays within ±1 whatever feeds it", "[matrixsynth][ring][range]")
{
    // Header: each Ring input is clamped to ±1, so every factor and the
    // operator stay within ±1.  Three Folds (square wave, gain 2, bias 1:
    // up to ±2 through the DC blocker) feed a chain of three Rings, each
    // also fed by the Rings before it; unclamped, factors up to 2 compound
    // along the chain (each Ring up to 2³ times the last).  Each Ring is
    // checked as the only output (the output is then its y).
    for (int heard = 3; heard < 6; ++heard)
    {
        MatrixSynth6 s;
        neutral(s, 110.0f);
        for (int op = 0; op < 6; ++op)
        {
            s.setKind(op, op < 3 ? Kind::Fold : Kind::Ring);
            s.setShape(op, 1.0f);
            s.setRatio(op, 1.0f + 0.5f * static_cast<float>(op));
            s.setOutput(op, op == heard ? 1.0f : 0.0f);
            if (op < 3)
            {
                s.setFoldGain(op, 2.0f);
                s.setFoldBias(op, 1.0f);
            }
            for (int src = 0; src < op && op >= 3; ++src) s.setModulation(src, op, 1.0f);
        }
        s.noteOn(1.0f);
        float peak = 0.0f;
        for (float v : render(s, 48000)) peak = std::max(peak, std::fabs(v));
        REQUIRE(peak <= 1.0f);
    }
}

// ---------------------------------------------------------------------------
// Fold
// ---------------------------------------------------------------------------

namespace {

// |H(e^jω)| of the DC blocker y = x − x₁ + R·y₁, R = exp(−2π·10/sr).
double dcGain(double hz)
{
    const double R = std::exp(-2.0 * kPi * 10.0 / kSR);
    const std::complex<double> z1 = std::polar(1.0, -2.0 * kPi * hz / kSR);
    return std::abs((1.0 - z1) / (1.0 - R * z1));
}

} // namespace

TEST_CASE("MatrixSynth: Fold of a sine follows Jacobi–Anger", "[matrixsynth][fold]")
{
    // sin(z·sin θ) = 2 Σ_{odd k} J_k(z) sin(kθ), z = π/2·G.  The ADAA mean
    // over one sample is a one-sample box on the folded signal (|H| =
    // sinc(πf/sr)) when the input moves linearly between samples; a 200 Hz
    // input deviates from linear by ≤ (2π·200/sr)²/8 = 8.6e-5, times the
    // fold's slope π/2·G ≤ π → ≤ 2.7e-4 per sample, ≤ 5.4e-4 in a DFT bin;
    // 1e-3 covers it.  The DC blocker's |H| is applied exactly.
    const float G = 2.0f;
    const double z = kPi / 2.0 * G;
    MatrixSynth6 s;
    neutral(s, 200.0f);
    s.setKind(0, Kind::Fold);
    s.setFoldGain(0, G);
    s.noteOn(1.0f);
    const auto y = render(s, 96000);
    for (int k = 1; k <= 7; ++k)
    {
        const double hz = 200.0 * k;
        const double box = std::sin(kPi * hz / kSR) / (kPi * hz / kSR);
        const double expected = (k & 1) ? 2.0 * std::abs(besselJ(k, z)) * box * dcGain(hz) : 0.0;
        REQUIRE_THAT(binAmp(y, 48000, 48000, hz), WithinAbs(expected, 1e-3));
    }
}

TEST_CASE("MatrixSynth: Fold bias adds even harmonics, not DC; input adds at unity gain", "[matrixsynth][fold]")
{
    {
        // Bias 0.5: sin(z sin θ + π/4) has even harmonics 2J_k(z)·sin(π/4)
        // (k even, from the cos(z sin θ) part); harmonic 2 at G = 2:
        // 2·|J_2(π)|·0.707 = 0.69, far above 0.  DC: the blocker leaves
        // R^n of it after n samples; after 1 s, R^48000 = e^(−2π·10) ≈ 0.
        MatrixSynth6 s;
        neutral(s, 200.0f);
        s.setKind(0, Kind::Fold);
        s.setFoldGain(0, 2.0f);
        s.setFoldBias(0, 0.5f);
        s.noteOn(1.0f);
        const auto y = render(s, 96000);
        const double box2 = std::sin(kPi * 400.0 / kSR) / (kPi * 400.0 / kSR);
        REQUIRE_THAT(binAmp(y, 48000, 48000, 400.0),
                     WithinAbs(2.0 * std::abs(besselJ(2, kPi)) * std::sin(kPi / 4.0) * box2 * dcGain(400.0), 1e-3));
        double mean = 0.0;
        for (int i = 48000; i < 96000; ++i) mean += y[static_cast<size_t>(i)];
        REQUIRE(std::abs(mean / 48000.0) <= 1e-4);
    }
    {
        // Input at amount d from an in-phase sine (op 0, same frequency,
        // lower index): u = (1 + d)·sin θ, so the fundamental is
        // 2J₁(π/2·G·(1 + d)) — amount 1 = unity input gain.  G = 1.
        for (float d : { 0.5f, 1.0f })
        {
            MatrixSynth6 s;
            neutral(s, 200.0f);
            s.setOutput(0, 0.0f);
            s.setOutput(1, 1.0f);
            s.setKind(1, Kind::Fold);
            s.setModulation(0, 1, d);
            s.noteOn(1.0f);
            const auto y = render(s, 96000);
            const double box = std::sin(kPi * 200.0 / kSR) / (kPi * 200.0 / kSR);
            REQUIRE_THAT(binAmp(y, 48000, 48000, 200.0),
                         WithinAbs(2.0 * std::abs(besselJ(1, kPi / 2.0 * (1.0 + d))) * box * dcGain(200.0), 1e-3));
        }
    }
}

TEST_CASE("MatrixSynth: Fold computes the antiderivative mean, sample by sample", "[matrixsynth][fold][alias]")
{
    // Header: v_n = (F(u_n) − F(u_{n−1})) / (u_n − u_{n−1}), F the
    // antiderivative of sin(dd·u + b), dd = π/2·G, b = π/2·bias — the mean of
    // the fold over the segment between samples, which is what suppresses
    // the folded harmonics — then the DC blocker.  Model in double from the
    // known input u_n = sin(2π·n·f/sr) (a Tone sine, phase reset).  3.1 kHz,
    // G = 4: the input moves up to 2.6 rad of fold phase per sample, so a
    // plain midpoint fold (no sin(w)/w) is off by up to 1 − sinc(1.3) =
    // 0.26 and is caught.  Tolerance: the voice's float argument rounding
    // (≤ 8·2^-24 relative on |dd·m + b| ≤ 8) and sinf ulps give ≤ 2e-6 per
    // sample; the blocker's recursion accumulates its own rounding up to
    // 2^-24·max|z| / (1 − R) = 6e-8·2 / 1.3e-3 = 9.2e-5 → 1e-4.
    const float G = 4.0f, bias = 0.3f, f = 3100.0f;
    MatrixSynth6 s;
    neutral(s, f);
    s.setKind(0, Kind::Fold);
    s.setFoldGain(0, G);
    s.setFoldBias(0, bias);
    s.noteOn(1.0f);
    const auto y = render(s, 9600);
    const double dd = kPi / 2.0 * G, b = kPi / 2.0 * bias, R = std::exp(-2.0 * kPi * 10.0 / kSR);
    double uPrev = 0.0, vPrev = 0.0, zPrev = 0.0, worst = 0.0;
    for (size_t n = 0; n < y.size(); ++n)
    {
        const double u = std::sin(2.0 * kPi * f * static_cast<double>(n) / kSR);
        const double du = u - uPrev;
        const double v = std::abs(du) < 1e-12 ? std::sin(dd * u + b)
                                               : (std::cos(dd * uPrev + b) - std::cos(dd * u + b)) / (dd * du);
        const double z = v - vPrev + R * zPrev;
        worst = std::max(worst, std::abs(y[n] - z));
        uPrev = u;
        vPrev = v;
        zPrev = z;
    }
    REQUIRE(worst <= 1e-4);
}

// ---------------------------------------------------------------------------
// Noise
// ---------------------------------------------------------------------------

namespace {

/// Spectrum of the Noise interpolation pulse (header: Noise): the share of
/// r's power within |f| < K·rate, ∫_{−K}^{K} |G|² / ∫ g², by Simpson's rule
/// on the closed-form pulse g(τ) = u(|τ|), u(t) = (1 − t)/√(2((1 − t)² + t²))
/// (G(f) = 2∫₀¹ u(t) cos 2πft dt, g even).  Computed from the documented
/// construction, independent of the voice's code.
double noisePulseShare(double K)
{
    const int m = 2000;
    auto u = [](double t) { return (1.0 - t) / std::sqrt(2.0 * ((1.0 - t) * (1.0 - t) + t * t)); };
    auto simpson = [](int n, auto&& f) {
        double sum = 0.0;
        for (int i = 0; i <= n; ++i)
            sum += (i == 0 || i == n ? 1.0 : (i % 2 ? 4.0 : 2.0)) * f(i);
        return sum / (3.0 * n);
    };
    const double energy = 2.0 * simpson(m, [&](int i) { const double v = u(double(i) / m); return v * v; });
    const int nf = static_cast<int>(K * 400.0);
    const double inBand = K * simpson(nf, [&](int j) {
        const double f = K * j / nf;
        const double g = 2.0 * simpson(m, [&](int i) { const double t = double(i) / m; return u(t) * std::cos(2.0 * kPi * f * t); });
        return g * g;
    });
    return 2.0 * inBand / energy;
}

} // namespace

TEST_CASE("MatrixSynth: Noise stays within ±1 with the RMS of its construction", "[matrixsynth][noise]")
{
    // Header: |y| ≤ 1 (|sin| ≤ 1, |r| ≤ 1).  Power E[sin²]·E[r²] = ½·½ = ¼.
    // The estimate over M = rate·T independent ±1 draws: a segment's mean
    // r² is ∫₀¹ 1/(2D) = π/4 with equal end signs (D = (1 − t)² + t²,
    // ∫ dt/D = π/2) and 1 − π/4 with opposite ones, so its standard
    // deviation is π/4 − ½ = 0.285 around ½ (0.571 relative); adjacent
    // segments share an end point, which at most triples the variance of
    // the mean → σ ≤ √3·0.571/√M relative.  Width 0.1 at 2 kHz → 200
    // draws/s, 20 s → M = 4000: σ = 1.6 %; 5σ = 8 %.
    MatrixSynth6 s;
    neutral(s, 2000.0f);
    s.setKind(0, Kind::Noise);
    s.setNoiseWidth(0, 0.1f);
    s.noteOn(1.0f);
    double power = 0.0;
    float peak = 0.0f;
    const int n = 20 * 48000;
    for (int i = 0; i < n; ++i)
    {
        const float v = s.process();
        power += static_cast<double>(v) * v;
        peak = std::max(peak, std::fabs(v));
    }
    REQUIRE(peak <= 1.0f);
    REQUIRE_THAT(power / n / 0.25, WithinAbs(1.0, 0.08));
}

TEST_CASE("MatrixSynth: Noise level does not depend on width or the draw cap", "[matrixsynth][noise]")
{
    // Header: E[r²] = ½ at every position between draws, so the power is ¼
    // whether the draw rate is locked to the carrier (whole-number widths:
    // draws land at the same carrier phases every cycle) or capped at one
    // draw per sample (width 4 at 12 kHz: 48 k draws/s = sr).  Same
    // statistics as above: M ≥ 1·2000·5 = 10⁴ draws → σ ≤ √3·0.571/100 =
    // 1 %; 5σ = 5 %.  (Plain linear interpolation, E[r²] = ⅔ on average,
    // gives 0.96 and 0.85 of its ⅓ at widths 1 and 2, where the draws lock
    // to the carrier, and 1.5 at the cap.)
    for (float centre : { 2000.0f, 12000.0f })
        for (float width : { 1.0f, 2.0f, 4.0f })
        {
            MatrixSynth6 s;
            neutral(s, centre);
            s.setKind(0, Kind::Noise);
            s.setNoiseWidth(0, width);
            s.noteOn(1.0f);
            double power = 0.0;
            const int n = 5 * 48000;
            for (int i = 0; i < n; ++i)
            {
                const double v = s.process();
                power += v * v;
            }
            REQUIRE_THAT(power / n / 0.25, WithinAbs(1.0, 0.05));
        }
}

TEST_CASE("MatrixSynth: a Noise width change keeps the signal continuous", "[matrixsynth][noise]")
{
    // y = sin(2πφ)·r·gain: per sample sin moves ≤ 2π·f_c/sr and r moves
    // ≤ |dr/dt|·Δt with |dr/dt| ≤ 2 (at a = −b, r = (1 − 2t)/√(1 + (1 − 2t)²)
    // has slope 2 at t = ½; at a = b the slope is ≤ 0.77) and Δt ≤
    // width·f_c/sr ≤ 4·f_c/sr; a draw continues r (the new segment starts
    // at b/√2, where the old one ended).  So |Δy| ≤ 2π·f_c/sr + 8·f_c/sr
    // anywhere, including where the width jumps 0.05 → 4 → 0.3; restarting
    // the interpolation or redrawing at the change could jump by up to 2.
    MatrixSynth6 s;
    const float fc = 1000.0f;
    neutral(s, fc);
    s.setKind(0, Kind::Noise);
    s.setNoiseWidth(0, 0.05f);
    s.noteOn(1.0f);
    float prev = s.process();
    float worst = 0.0f;
    for (int i = 1; i < 48000; ++i)
    {
        if (i == 12000) s.setNoiseWidth(0, 4.0f);
        if (i == 24007) s.setNoiseWidth(0, 0.3f);
        const float v = s.process();
        worst = std::max(worst, std::fabs(v - prev));
        prev = v;
    }
    REQUIRE(worst <= (2.0f * static_cast<float>(kPi) + 8.0f) * fc / kSR + 1e-6f);
}

TEST_CASE("MatrixSynth: Noise is a band around the centre", "[matrixsynth][noise]")
{
    // r (draws at rate R = width·f_c) has spectrum |G(f/R)|², the pulse's
    // (noisePulseShare): its main lobe |f| < R holds F = 99.7 % of the
    // power.  Times sin(2π f_c t) it sits at f_c ± R (f_c = 2 kHz, width
    // 0.1 → R = 200 Hz).  Over 2 s (M = 400 draws) the out-of-lobe share
    // (0.3 %) is estimated with relative σ ≈ 1/√M = 5 %: ±0.015 % of the
    // total.  The 2 s rectangular window leaks a component at δ Hz from a
    // band edge by ≤ 1/(π²·T·δ); averaged over a flat 400 Hz band that is
    // 0.4 % (this band's power sits mostly in its middle, so less).  1 %
    // below F covers both and still fails sample-and-hold draws (sinc²:
    // 90.3 %).
    MatrixSynth6 s;
    neutral(s, 2000.0f);
    s.setKind(0, Kind::Noise);
    s.setNoiseWidth(0, 0.1f);
    s.noteOn(1.0f);
    const int n = 96000;
    const auto y = render(s, n);
    double total = 0.0;
    for (float v : y) total += static_cast<double>(v) * v;
    // Parseval with 2/n-scaled bins at 0.5 Hz spacing: Σ|A|²/2 · n = Σ y².
    double inBand = 0.0;
    for (double hz = 1800.0; hz <= 2200.0; hz += 0.5)
    {
        const double a = binAmp(y, 0, n, hz);
        inBand += a * a / 2.0 * n;
    }
    REQUIRE(inBand / total >= noisePulseShare(1.0) - 0.01);
}

TEST_CASE("MatrixSynth: Noise inputs deviate the centre frequency linearly", "[matrixsynth][noise]")
{
    // Header: centre f_c·(1 + d·x).  x = sin(2π f_m t): the carrier is FM
    // with Δf = d·f_c, index β = d·f_c/f_m; its lines c + n·f_m carry
    // J_n(β)², each spread by r's narrow band (the same r for all lines), so
    // the band powers around c and c + f_m are in the ratio J₁(β)²/J₀(β)².
    // f_c = 1 kHz, f_m = 400 Hz, d = 0.4 → β = 1.  Width 0.01 → R = 10 Hz.
    // The ratio is exact but for what leaves each ±200 Hz integration band
    // (and arrives from the neighbours): r's spectrum beyond 20·R
    // (1 − noisePulseShare(20) ≈ 1e-7) plus the 1 s rectangular window's
    // leakage beyond the ≥ 190 Hz between r's band and the band edge,
    // 1/(π²·T·190) = 5.3e-4.  With ε their sum: tolerance ε·J₁²/J₀² +
    // ε·(J₀² + J₂²)/J₀².
    MatrixSynth6 s;
    neutral(s, 1000.0f);
    s.setOutput(0, 0.0f);
    s.setOutput(1, 1.0f);
    s.setFrequency(500.0f);
    s.setRatio(0, 0.8f);  // f_m = 400 Hz
    s.setRatio(1, 2.0f);  // f_c = 1000 Hz
    s.setKind(1, Kind::Noise);
    s.setNoiseWidth(1, 0.01f);
    s.setModulation(0, 1, 0.4f);
    s.noteOn(1.0f);
    const int n = 48000;
    const auto y = render(s, 2 * n);
    auto band = [&](double centre) {
        double p = 0.0;
        for (double hz = centre - 199.0; hz <= centre + 200.0; hz += 1.0)
        {
            const double a = binAmp(y, n, n, hz);
            p += a * a;
        }
        return p;
    };
    const double j0 = besselJ(0, 1.0), j1 = besselJ(1, 1.0), j2 = besselJ(2, 1.0);
    const double expected = (j1 * j1) / (j0 * j0);
    const double eps = (1.0 - noisePulseShare(20.0)) + 1.0 / (kPi * kPi * 190.0);
    const double tol = eps * expected + eps * (j0 * j0 + j2 * j2) / (j0 * j0);
    // Lines at negative frequencies show mirrored, carrying r's spectrum
    // reflected (same magnitude per bin): n = −4 (1000 − 4·400 = −600 Hz)
    // lands in the lower band, n = −5 (−1000 Hz) in the centre band and
    // n = −6 (−1400 Hz) in the upper one.  Each adds to the band's own line
    // with a phase that varies per bin, so a band's amplitude lies between
    // the difference and the sum of the two magnitudes (J₄(1) = 2.5e-3,
    // J₅(1) = 2.5e-4, J₆(1) = 2.1e-5).
    const double j4 = besselJ(4, 1.0), j5 = besselJ(5, 1.0), j6 = besselJ(6, 1.0);
    // Ratio to the centre band, whose J₀ line meets the J₅ one; jm is the
    // mirrored line in the band measured.
    auto between = [&](double ratio, double jm) {
        REQUIRE(ratio >= (j1 - jm) * (j1 - jm) / ((j0 + j5) * (j0 + j5)) - tol);
        REQUIRE(ratio <= (j1 + jm) * (j1 + jm) / ((j0 - j5) * (j0 - j5)) + tol);
    };
    between(band(1400.0) / band(1000.0), j6);
    between(band(600.0) / band(1000.0), j4);
}

TEST_CASE("MatrixSynth: the pitch envelope moves the Noise centre", "[matrixsynth][noise][pitch]")
{
    // Centre f_c·2^(oct), oct = cⁿ (start ratio 2, fall 30 s, c =
    // e^(−6.9078/(30·sr))): over [0.02, 0.12) s it moves 1994 → 1963 Hz;
    // width 0.01 → main lobe ±20 Hz, so the band lies in [1942, 2014] Hz,
    // 142 Hz inside 1800 Hz and 186 Hz inside 2200 Hz.  That range misses
    // the pulse's out-of-lobe share (0.3 %) and the 0.1 s window's leakage,
    // ≤ 1/(π²·T·δ) = 0.71 % below and 0.54 % above: ≥ 98.4 % expected;
    // 97 %.  Without the envelope the band would sit at 1 kHz (≈ 0 here).
    // Parseval with 2/n-scaled bins at 10 Hz.
    MatrixSynth6 s;
    neutral(s, 1000.0f);
    s.setKind(0, Kind::Noise);
    s.setNoiseWidth(0, 0.01f);
    s.setPitchStart(0, 2.0f);
    s.setPitchFall(0, 30.0f);
    s.noteOn(1.0f);
    const int start = 960, n = 4800;
    const auto y = render(s, start + n);
    double total = 0.0;
    for (int i = start; i < start + n; ++i) total += static_cast<double>(y[static_cast<size_t>(i)]) * y[static_cast<size_t>(i)];
    double inBand = 0.0;
    for (double hz = 1800.0; hz <= 2200.0; hz += 10.0)
    {
        const double a = binAmp(y, start, n, hz);
        inBand += a * a / 2.0 * n;
    }
    REQUIRE(inBand / total >= 0.97);
}

// ---------------------------------------------------------------------------
// Filter
// ---------------------------------------------------------------------------

namespace {

// Analog prototype through the bilinear transform at the TPT's prewarped
// cutoff: s = j·tan(ω/2)/tan(π·fc/sr).  Low 1/(s²+ks+1), band s/(…),
// high s²/(…), then the voice's normalisation (low/high by 1/peak, band by
// k).  Q = 0.5·40^res.
double filterGain(Mode mode, double fc, double res, double hz)
{
    const double q = 0.5 * std::pow(40.0, res);
    const double k = 1.0 / q;
    const std::complex<double> s(0.0, std::tan(kPi * hz / kSR) / std::tan(kPi * fc / kSR));
    const std::complex<double> den = s * s + k * s + 1.0;
    const double peakInv = q > 1.0 / std::sqrt(2.0) ? std::sqrt(1.0 - 1.0 / (4.0 * q * q)) / q : 1.0;
    switch (mode)
    {
        case Mode::Low: return std::abs(1.0 / den) * peakInv;
        case Mode::Band: return std::abs(s / den) * k;
        default: return std::abs(s * s / den) * peakInv;
    }
}

} // namespace

TEST_CASE("MatrixSynth: Filter with nothing routed is silent", "[matrixsynth][filter]")
{
    MatrixSynth6 s;
    neutral(s, 440.0f);
    s.setKind(0, Kind::Filter);
    s.setModulation(0, 0, 1.0f); // self-feedback is not read by a Filter
    s.noteOn(1.0f);
    for (float v : render(s, 4800)) REQUIRE(v == 0.0f);
}

TEST_CASE("MatrixSynth: Filter response is the normalised multimode SVF", "[matrixsynth][filter]")
{
    // Sine (op 0, lower index) at amount d into the Filter (op 1, cutoff =
    // ratio 1 × 1 kHz).  Steady-state amplitude = d·|H(f)| (filterGain).
    // After 0.5 s the slowest pole (time constant 2Q/(2π·fc) ≤ 6.4 ms at
    // Q 20) has decayed by e^(−78); float rounding of the TPT update keeps
    // the response within ≈ 1e-5 relative; 1e-4 absolute covers the
    // largest gain (1).
    const float d = 0.5f;
    for (Mode mode : { Mode::Low, Mode::Band, Mode::High })
        for (float res : { 0.0f, 0.5f, 1.0f })
            for (float inRatio : { 0.5f, 1.0f, 2.0f, 4.0f })
            {
                MatrixSynth6 s;
                neutral(s, 1000.0f);
                s.setOutput(0, 0.0f);
                s.setOutput(1, 1.0f);
                s.setRatio(0, inRatio);
                s.setKind(1, Kind::Filter);
                s.setFilterMode(1, mode);
                s.setFilterResonance(1, res);
                s.setModulation(0, 1, d);
                s.noteOn(1.0f);
                const auto y = render(s, 72000);
                const double hz = 1000.0 * inRatio;
                REQUIRE_THAT(binAmp(y, 24000, 48000, hz), WithinAbs(d * filterGain(mode, 1000.0, res, hz), 1e-4));
            }
}

TEST_CASE("MatrixSynth: the normalised filter's Σ|h| stays below 2.5", "[matrixsynth][filter][range]")
{
    // The header's transient bound: Σ|h| of the normalised responses over
    // the cutoff × Q range, from the same TPT equations evaluated in double
    // here (impulse response until the state is below 1e-14).  It is the
    // largest factor by which a Filter's output can exceed its input peak.
    double worst = 0.0;
    for (double fcn : { 5.0 / kSR, 1e-3, 0.01, 0.05, 0.1, 0.2, 0.3, 0.4, 0.45 })
        for (double res = 0.0; res <= 1.0001; res += 0.05)
            for (int m = 0; m < 3; ++m)
            {
                const double q = 0.5 * std::pow(40.0, res), k = 1.0 / q, g = std::tan(kPi * fcn);
                const double a1 = 1.0 / (1.0 + g * (g + k)), a2 = g * a1, a3 = g * a2;
                const double peakInv = q > 1.0 / std::sqrt(2.0) ? std::sqrt(1.0 - 1.0 / (4.0 * q * q)) / q : 1.0;
                double ic1 = 0.0, ic2 = 0.0, sum = 0.0;
                for (int i = 0; i < 4000000; ++i)
                {
                    const double x = i == 0 ? 1.0 : 0.0;
                    const double v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
                    ic1 = 2.0 * v1 - ic1;
                    ic2 = 2.0 * v2 - ic2;
                    const double high = x - k * v1 - v2;
                    sum += std::abs(m == 0 ? v2 * peakInv : m == 1 ? v1 * k : high * peakInv);
                    if (i > 100 && std::abs(ic1) + std::abs(ic2) < 1e-14) break;
                }
                worst = std::max(worst, sum);
            }
    REQUIRE(worst < 2.5);
}

TEST_CASE("MatrixSynth: Filter chains and loops stay finite and within the clamp bound", "[matrixsynth][filter][range]")
{
    // Every operator a Filter at maximum resonance, every edge at amount 1,
    // fed by one Fold: the header's worst case.  Filter inputs are clamped
    // to ±kFilterInputLimit, so each Filter is within ±2.5·limit; outputs
    // are a convex combination of those.
    MatrixSynth6 s;
    neutral(s, 300.0f);
    s.setKind(0, Kind::Fold);
    s.setFoldGain(0, 16.0f);
    for (int op = 1; op < 6; ++op)
    {
        s.setKind(op, Kind::Filter);
        s.setFilterResonance(op, 1.0f);
        s.setRatio(op, 0.5f + static_cast<float>(op));
        s.setOutput(op, 1.0f);
    }
    for (int a = 0; a < 6; ++a)
        for (int b = 0; b < 6; ++b) s.setModulation(a, b, 1.0f);
    s.noteOn(1.0f);
    const float bound = 2.5f * MatrixSynth6::kFilterInputLimit;
    for (int i = 0; i < 10 * 48000; ++i)
    {
        const float v = s.process();
        REQUIRE(std::isfinite(v));
        REQUIRE(std::fabs(v) <= bound);
    }
}

TEST_CASE("MatrixSynth: a Filter mode change crossfades over the glide", "[matrixsynth][filter][glide]")
{
    // The mode only weights the SVF's outputs (its state is shared), so a
    // voice switched Low → High mid-note is w·Low + (1 − w)·High of two
    // voices held in each mode, w falling by 1/G per sample from the sample
    // after the call (glides tick before the operators), and exactly the
    // High voice once the glide lands; G = the glide time in samples (480
    // by default, 1200 at 25 ms).  Rounding: a glided weight is the double
    // line target − step·left rounded once to float (6e-8 of a value ≤ 1);
    // the voice also forms (w₀·low + w₂·high)·p rather than w₀·(low·p) + …,
    // ≤ 4 more roundings (2.4e-7), and its output product one more:
    // ≤ 3.6e-7 of |low| + |high| → 1e-6 (2.8× margin), plus 1e-6 absolute
    // for the product with the gain near a zero of both.
    auto make = [](MatrixSynth6& s, Mode m, float glide) {
        neutral(s, 500.0f);
        s.setOutput(0, 0.0f);
        s.setOutput(1, 1.0f);
        s.setRatio(0, 3.0f);
        s.setShape(0, 2.0f / 3.0f); // saw: content on both sides of the cutoff
        s.setRatio(1, 2.0f);
        s.setKind(1, Kind::Filter);
        s.setFilterResonance(1, 0.5f);
        s.setFilterMode(1, m);
        s.setModulation(0, 1, 1.0f);
        s.setGlideTime(glide);
        s.noteOn(1.0f);
        render(s, 2000);
    };
    for (const auto& [glide, G] : { std::pair<float, int>{ MatrixSynth6::kSmoothingSeconds, kGlide }, { 0.025f, 1200 } })
    {
        MatrixSynth6 a, low, high;
        make(a, Mode::Low, glide);
        make(low, Mode::Low, glide);
        make(high, Mode::High, glide);
        a.setFilterMode(1, Mode::High);
        const auto ya = render(a, 2000), yl = render(low, 2000), yh = render(high, 2000);
        for (int i = 0; i < G; ++i)
        {
            const double wh = static_cast<double>(i + 1) / G;
            const double mix = (1.0 - wh) * yl[static_cast<size_t>(i)] + wh * yh[static_cast<size_t>(i)];
            const double tol = 1e-6 * (std::fabs(yl[static_cast<size_t>(i)]) + std::fabs(yh[static_cast<size_t>(i)])) + 1e-6;
            REQUIRE(std::fabs(ya[static_cast<size_t>(i)] - mix) <= tol);
        }
        for (int i = G; i < 2000; ++i) REQUIRE(ya[static_cast<size_t>(i)] == yh[static_cast<size_t>(i)]);
    }
}

TEST_CASE("MatrixSynth: the pitch envelope moves a Filter's cutoff", "[matrixsynth][filter][pitch]")
{
    // Cutoff = the operator's frequency, pitch envelope included (header).
    // A 4 kHz sine into a Low filter at base cutoff 1 kHz, Q 0.5, start
    // ratio 4, fall 30 s: at sample n the cutoff is 1000·2^(2·cⁿ), c =
    // e^(−6.9078/(30·sr)).  Over [0.02, 0.07) s (200 periods) the measured
    // amplitude lies between filterGain at the window's two cutoffs (≈ 0.49
    // and 0.50, the cutoff near the input); without the envelope it would
    // be filterGain(1 kHz) ≈ 0.056.  1e-3 covers the filter's phase drift
    // over the window (≈ 0.02 rad) and float rounding.
    MatrixSynth6 s;
    neutral(s, 1000.0f);
    s.setOutput(0, 0.0f);
    s.setOutput(1, 1.0f);
    s.setRatio(0, 4.0f);
    s.setKind(1, Kind::Filter);
    s.setFilterResonance(1, 0.0f);
    s.setPitchStart(1, 4.0f);
    s.setPitchFall(1, 30.0f);
    s.setModulation(0, 1, 1.0f);
    s.noteOn(1.0f);
    const int start = 960, n = 2400;
    const auto y = render(s, start + n);
    const double c = std::exp(-6.9078 / (30.0 * kSR));
    auto cutoff = [&](int i) { return 1000.0 * std::exp2(2.0 * std::pow(c, i)); };
    const double g0 = filterGain(Mode::Low, cutoff(start), 0.0, 4000.0);
    const double g1 = filterGain(Mode::Low, cutoff(start + n - 1), 0.0, 4000.0);
    const double amp = binAmp(y, start, n, 4000.0);
    REQUIRE(amp >= std::min(g0, g1) - 1e-3);
    REQUIRE(amp <= std::max(g0, g1) + 1e-3);
}

// ---------------------------------------------------------------------------
// Self-feedback
// ---------------------------------------------------------------------------

TEST_CASE("MatrixSynth: self-feedback acts on Tone, Ring and Fold only", "[matrixsynth][feedback]")
{
    for (Kind k : { Kind::Tone, Kind::Ring, Kind::Fold, Kind::Noise, Kind::Filter })
    {
        auto note = [&](float fb) {
            MatrixSynth6 s;
            neutral(s, 300.0f);
            s.setOutput(0, 0.0f);
            s.setOutput(1, 1.0f);
            s.setKind(1, k);
            s.setModulation(0, 1, 0.3f); // gives Filter something to filter
            s.setModulation(1, 1, fb);
            s.noteOn(1.0f);
            return render(s, 9600);
        };
        const bool periodic = k == Kind::Tone || k == Kind::Ring || k == Kind::Fold;
        if (periodic)
            REQUIRE(note(0.0f) != note(0.2f));
        else
            REQUIRE(note(0.0f) == note(0.2f)); // header: not read
    }
}

// ---------------------------------------------------------------------------
// Loop and pitch envelope
// ---------------------------------------------------------------------------

TEST_CASE("MatrixSynth: a looping carrier cycles while held and the voice ends after its gate", "[matrixsynth][loop]")
{
    // Carrier envelope attack 10 ms, decay 50 ms, sustain 0.2, looped: it
    // cycles between L = S + 0.001·(1 − S) = 0.2008 and 1 every ≈ 53 ms
    // (period timing is tested in test_Envelope.cpp).  Held for 3 s the
    // voice stays active and still cycles; after noteOff it goes idle.
    MatrixSynth6 s;
    neutral(s, 1000.0f);
    s.setAttack(0, 0.01f);
    s.setDecay(0, 0.05f);
    s.setSustain(0, 0.2f);
    s.setRelease(0, 0.05f);
    s.setLoop(0, true);
    s.noteOn(1.0f);
    // Envelope of the output: max |y| per 1 ms = 48 samples = one period of
    // the 1 kHz carrier; the largest of 48 samples of a period lies within
    // π/48 of the crest, so it reads ≥ cos(π/48) = 0.998 of the amplitude.
    std::vector<float> env;
    for (int ms = 0; ms < 3000; ++ms)
    {
        float m = 0.0f;
        for (int i = 0; i < 48; ++i) m = std::max(m, std::fabs(s.process()));
        env.push_back(m);
    }
    REQUIRE(s.isActive());
    // Still cycling after 3 s: the last 200 ms spans several periods and
    // reaches both ends.  A 1 ms window holding the peak reads ≥ 0.998 of a
    // value within one attack slope (0.1 per ms) of 1; the window holding
    // the floor reads ≤ L plus one decay step near the floor
    // ((1 − S)·0.001·6.9078/50 per ms ≈ 1e-4) — 0.01 covers it.
    float hi = 0.0f, lo = 1.0f;
    for (size_t i = env.size() - 200; i < env.size(); ++i)
    {
        hi = std::max(hi, env[i]);
        lo = std::min(lo, env[i]);
    }
    REQUIRE(hi >= 0.998f * (1.0f - 0.1f));
    REQUIRE(lo <= 0.2008f + 0.01f);
    s.noteOff();
    // Release 50 ms from ≤ 1 to the 1e-5 flush: ln(1e5)/6.9078·50 ms =
    // 83 ms; 1 s is ample.
    bool idle = false;
    for (int i = 0; i < 48000 && !idle; ++i)
    {
        s.process();
        idle = !s.isActive();
    }
    REQUIRE(idle);
}

TEST_CASE("MatrixSynth: the pitch envelope follows its documented trajectory", "[matrixsynth][pitch]")
{
    // Model: the multiplier at sample n is 2^(oct_n), oct_0 = log2(start),
    // oct_{n+1} = float(oct_n · c) with c = float exp(−6.9078/(fall·sr)) —
    // the recurrence the header documents, replicated in float — until
    // |oct| < 1e-6, then 1.  Phase accumulated in double as the voice does;
    // the voice's sinf of a float argument differs from the model's double
    // sin by ≤ float(phase) rounding (2^-25 cycle = 1.9e-7 rad) + 2π
    // rounding (3.7e-7) + sinf ulp (6e-8): 1e-6.
    const float start = 4.0f, fall = 0.1f, f0 = 440.0f;
    MatrixSynth6 s;
    neutral(s, f0);
    s.setPitchStart(0, start);
    s.setPitchFall(0, fall);
    s.noteOn(1.0f);
    const auto y = render(s, 24000);
    const float c = std::exp(-6.9078f / (fall * kSR));
    float oct = std::log2(start);
    double phase = 0.0;
    const double inc = static_cast<double>(f0) / kSR;
    double worst = 0.0;
    for (size_t i = 0; i < y.size(); ++i)
    {
        const double mul = oct == 0.0f ? 1.0 : std::exp2(static_cast<double>(oct));
        worst = std::max(worst, std::abs(y[i] - std::sin(2.0 * kPi * phase)));
        phase += inc * mul;
        phase -= std::floor(phase);
        if (oct != 0.0f)
        {
            oct *= c;
            if (std::abs(oct) < 1e-6f) oct = 0.0f;
        }
    }
    REQUIRE(worst <= 1e-5); // 1e-6 per sample + phase-accumulation rounding (double, nil)
    // At t = fall the offset is 1/1000 of its start (2 octaves → 0.002).
    float o = std::log2(start);
    for (int i = 0; i < static_cast<int>(fall * kSR); ++i) o *= c;
    REQUIRE_THAT(o, WithinAbs(0.002, 0.002 * 1e-3)); // e^(−6.9078) = 1.0001e-3 of the start
}

TEST_CASE("MatrixSynth: the pitch envelope restarts on every note", "[matrixsynth][pitch]")
{
    // Phase reset on: a note from silence starts from the same state, so
    // two hits are identical sample for sample.
    MatrixSynth6 s;
    neutral(s, 220.0f);
    s.setPitchStart(0, 0.25f);
    s.setPitchFall(0, 0.05f);
    s.setDecay(0, 0.05f);
    s.setSustain(0, 0.0f);
    s.noteOn(1.0f);
    const auto first = render(s, 9600);
    while (s.isActive()) s.process();
    s.noteOn(1.0f);
    REQUIRE(render(s, 9600) == first);
}

// ---------------------------------------------------------------------------
// Staged notes and kind changes
// ---------------------------------------------------------------------------

namespace {

// A mixed patch applied through any object with the voice's setters (the
// voice itself, or its NextNote).
template <class T>
void mixedPatch(T& t, float freq, uint32_t seed)
{
    gRng = seed;
    t.setFrequency(freq);
    const Kind kinds[6] = { Kind::Tone, Kind::Noise, Kind::Ring, Kind::Fold, Kind::Filter, Kind::Tone };
    for (int op = 0; op < 6; ++op)
    {
        t.setKind(op, kinds[(op + static_cast<int>(seed)) % 6]);
        t.setShape(op, urand());
        t.setRatio(op, 0.5f + 4.0f * urand());
        t.setDetune(op, 10.0f * urand());
        t.setLevel(op, 0.5f + 0.5f * urand());
        t.setAttack(op, 0.005f * urand());
        t.setDecay(op, 0.05f + 0.2f * urand());
        t.setSustain(op, urand());
        t.setRelease(op, 0.1f);
        t.setVelocitySensitivity(op, urand());
        t.setNoiseWidth(op, 0.05f + urand());
        t.setFoldGain(op, 1.0f + 4.0f * urand());
        t.setFoldBias(op, urand() - 0.5f);
        t.setFilterResonance(op, urand());
        t.setFilterMode(op, static_cast<Mode>(op % 3));
        t.setLoop(op, op == 2);
        t.setPitchStart(op, op == 0 ? 2.0f : 1.0f);
        t.setPitchFall(op, 0.05f);
        t.setOutput(op, op < 3 ? 0.5f + 0.5f * urand() : 0.0f);
        for (int dst = 0; dst < 6; ++dst) t.setModulation(op, dst, urand() < 0.4f ? 0.5f * urand() : 0.0f);
    }
}

} // namespace

TEST_CASE("MatrixSynth: a staged note starts exactly like a fresh voice", "[matrixsynth][staging]")
{
    // The old note (patch A) is sounding; patch B is staged and noteOn
    // called.  After the 1 ms fade (kChoke samples, the new note's first
    // sample is the fade's last + 1) the voice must give exactly the
    // samples of a fresh voice set up with patch B and started from
    // silence (phase reset on: envelopes, phases, kind state, noise
    // sequence and pitch envelopes all start from the same state).
    for (uint32_t seed : { 1u, 2u, 3u, 4u, 5u, 6u })
    {
        MatrixSynth6 voice, fresh;
        voice.prepare(kSR);
        fresh.prepare(kSR);
        mixedPatch(voice, 220.0f, seed);
        voice.noteOn(0.9f);
        render(voice, 4000);
        mixedPatch(voice.next(), 330.0f, seed + 100u);
        mixedPatch(fresh, 330.0f, seed + 100u);
        voice.noteOn(0.7f);
        fresh.noteOn(0.7f);
        render(voice, kChoke); // the old note's fade
        REQUIRE(render(voice, 24000) == render(fresh, 24000));
        REQUIRE(voice.next().empty()); // taken by the note start
    }
}

TEST_CASE("MatrixSynth: staged pitch and values start the note without a glide", "[matrixsynth][staging][glide]")
{
    // Long glides everywhere, ratio and frequency included: a staged set
    // still starts the next note on exactly its values (as a fresh voice
    // given them).  The live frequency and ratio changes made during the
    // old note are still gliding when the retrigger comes; the staged patch
    // sets both, so its values replace them and nothing of either glide
    // reaches the new note.  (A live glide with nothing staged over it is
    // taken at its target: MatrixFM's retrigger test.)
    for (uint32_t seed : { 1u, 2u, 3u })
    {
        MatrixSynth6 voice, fresh;
        voice.prepare(kSR);
        fresh.prepare(kSR);
        mixedPatch(voice, 220.0f, seed);
        voice.setGlideTime(2.0f);
        voice.setRatioGlide(true);
        voice.setFrequencyGlideTime(2.0f);
        voice.noteOn(0.9f);
        render(voice, 4000);
        voice.setFrequency(250.0f); // live, gliding when the note restarts
        voice.setRatio(1, 5.0f);
        render(voice, 1000);
        mixedPatch(voice.next(), 330.0f, seed + 100u);
        mixedPatch(fresh, 330.0f, seed + 100u);
        voice.noteOn(0.7f);
        fresh.noteOn(0.7f);
        render(voice, kChoke);
        REQUIRE(render(voice, 24000) == render(fresh, 24000));
    }
}

TEST_CASE("MatrixSynth: shape glides over the set glide time", "[matrixsynth][glide]")
{
    // Shape 0 → ⅓ (sine → triangle) over G = 1200 samples: the wave is
    // sin + w·(tri − sin) with w = (j + 1)/G·(⅓·3) — the crossfade of the
    // header ("shape morphs crossfade neighbours") at the glided shape.  So
    // y_glide − y_sine = w·(y_tri − y_sine), against two voices held at
    // each end; w at ⅓·G samples in is ⅓ (a 10 ms glide would have landed).
    // Rounding: shape = the double line rounded once to float (3e-8 of ⅓),
    // × 3 and the blend a + f·(b − a): ≤ 4 roundings of values ≤ 2
    // (4.8e-7) → 1e-6 absolute.
    const int G = 1200;
    auto make = [](MatrixSynth6& s, float shape) {
        neutral(s, 300.0f);
        s.setShape(0, shape);
        s.setGlideTime(0.025f);
        s.noteOn(1.0f);
        render(s, 1000);
    };
    MatrixSynth6 a, sine, tri;
    make(a, 0.0f);
    make(sine, 0.0f);
    make(tri, 1.0f / 3.0f);
    a.setShape(0, 1.0f / 3.0f);
    const auto ya = render(a, G + 100), ys = render(sine, G + 100), yt = render(tri, G + 100);
    for (int j = 0; j < G + 100; ++j)
    {
        const double w = j + 1 >= G ? 1.0 : static_cast<double>(j + 1) / G;
        const double model = ys[static_cast<size_t>(j)] + w * (yt[static_cast<size_t>(j)] - ys[static_cast<size_t>(j)]);
        REQUIRE_THAT(ya[static_cast<size_t>(j)], WithinAbs(model, 1e-6));
    }
}

TEST_CASE("MatrixSynth: the retrigger fade keeps the old note's values", "[matrixsynth][staging]")
{
    // The tail renders with the live set: a voice with patch B staged and a
    // voice with nothing staged give the same fade samples.
    MatrixSynth6 a, b;
    for (auto* v : { &a, &b })
    {
        v->prepare(kSR);
        mixedPatch(*v, 220.0f, 9u);
        v->noteOn(0.9f);
        render(*v, 4000);
    }
    mixedPatch(a.next(), 660.0f, 77u);
    a.noteOn(0.5f);
    b.noteOn(0.5f);
    REQUIRE(render(a, kChoke) == render(b, kChoke));
}

TEST_CASE("MatrixSynth: isRestarting covers the retrigger fade", "[matrixsynth][notes]")
{
    // The getter is the shared voice core's (MatrixFM's test covers 1×, 2×
    // and repeated noteOns): false from silence, true from a noteOn on a
    // sounding voice until the process call that ends the kChoke-sample
    // fade, on both operator counts.
    auto check = [](auto& v) {
        v.prepare(kSR);
        v.noteOn(1.0f);
        REQUIRE_FALSE(v.isRestarting());
        render(v, 1000);
        v.noteOn(1.0f);
        for (int i = 1; i <= kChoke; ++i)
        {
            REQUIRE(v.isRestarting());
            v.process();
        }
        REQUIRE_FALSE(v.isRestarting());
    };
    MatrixSynth s4;
    MatrixSynth6 s6;
    check(s4);
    check(s6);
}

TEST_CASE("MatrixSynth: a staged note from silence applies at noteOn", "[matrixsynth][staging]")
{
    MatrixSynth6 voice, fresh;
    voice.prepare(kSR);
    fresh.prepare(kSR);
    mixedPatch(voice, 220.0f, 3u);
    mixedPatch(voice.next(), 440.0f, 30u);
    mixedPatch(fresh, 440.0f, 30u);
    voice.noteOn(1.0f);
    fresh.noteOn(1.0f);
    REQUIRE(render(voice, 24000) == render(fresh, 24000));
}

TEST_CASE("MatrixSynth: unstaged changes on a sounding voice still glide", "[matrixsynth][staging][glide]")
{
    // A Ring amount 0 → 1 set live: the glide moves the amount by 1/480 per
    // sample, so the first sample after the call differs from an unchanged
    // voice by ≤ (1/480)·|wave|·|x − 1| ≤ 2/480; once landed the full ring
    // modulation differs by far more than that.
    auto setup = [](MatrixSynth6& s) {
        neutral(s, 1000.0f);
        s.setOutput(0, 0.0f);
        s.setOutput(1, 1.0f);
        s.setRatio(0, 0.5f);
        s.setKind(1, Kind::Ring);
        s.noteOn(1.0f);
        render(s, 1000);
    };
    MatrixSynth6 a, b;
    setup(a);
    setup(b);
    a.setModulation(0, 1, 1.0f);
    const auto ya = render(a, 2000);
    const auto yb = render(b, 2000);
    REQUIRE(std::fabs(ya[0] - yb[0]) <= 2.0f / kGlide + 1e-6f);
    float late = 0.0f;
    for (int i = kGlide; i < 2000; ++i) late = std::max(late, std::fabs(ya[static_cast<size_t>(i)] - yb[static_cast<size_t>(i)]));
    REQUIRE(late > 0.5f);
}

TEST_CASE("MatrixSynth: a kind change on a sounding voice waits for the next noteOn", "[matrixsynth][staging][kind]")
{
    MatrixSynth6 a, b, fresh;
    for (auto* v : { &a, &b })
    {
        neutral(*v, 440.0f);
        v->noteOn(1.0f);
        render(*v, 1000);
    }
    a.setKind(0, Kind::Noise);
    REQUIRE(a.getKind(0) == Kind::Tone); // not yet in effect
    REQUIRE(render(a, 4800) == render(b, 4800));
    a.noteOn(1.0f);
    render(a, kChoke);
    REQUIRE(a.getKind(0) == Kind::Noise);
    neutral(fresh, 440.0f);
    fresh.setKind(0, Kind::Noise);
    fresh.noteOn(1.0f);
    REQUIRE(render(a, 9600) == render(fresh, 9600));
}

TEST_CASE("MatrixSynth: staged values become the live values for later notes", "[matrixsynth][staging]")
{
    // Taken and cleared at the note start: a second note without staging
    // starts with the same values (identical with phase reset).
    MatrixSynth6 s;
    s.prepare(kSR);
    mixedPatch(s, 220.0f, 5u);
    mixedPatch(s.next(), 300.0f, 50u);
    s.noteOn(0.8f);
    const auto first = render(s, 9600);
    s.noteOff();
    while (s.isActive()) s.process();
    s.noteOn(0.8f);
    REQUIRE(render(s, 9600) == first);
}

TEST_CASE("MatrixSynth: a staged value wins over a later live change", "[matrixsynth][staging]")
{
    // Header: a staged value overrides a live change of the same value made
    // after staging.
    MatrixSynth6 voice, fresh;
    neutral(voice, 440.0f);
    neutral(fresh, 440.0f);
    voice.noteOn(1.0f);
    render(voice, 1000);
    voice.next().setLevel(0, 0.25f);
    voice.next().setRatio(0, 2.0f);
    voice.setLevel(0, 0.75f);
    voice.setRatio(0, 3.0f);
    voice.noteOn(1.0f);
    render(voice, kChoke);
    fresh.setLevel(0, 0.25f);
    fresh.setRatio(0, 2.0f);
    fresh.noteOn(1.0f);
    REQUIRE(render(voice, 9600) == render(fresh, 9600));
}

TEST_CASE("MatrixSynth: staging a few values leaves the rest live", "[matrixsynth][staging]")
{
    // Only the staged fields change at the note start; every other value
    // carries over: the new note equals a fresh voice with the old patch
    // plus those changes.
    MatrixSynth6 voice, fresh;
    voice.prepare(kSR);
    fresh.prepare(kSR);
    mixedPatch(voice, 220.0f, 8u);
    mixedPatch(fresh, 220.0f, 8u);
    voice.noteOn(0.9f);
    render(voice, 3000);
    auto changes = [](auto& t) {
        t.setRatio(1, 3.0f);
        t.setFilterMode(4, Mode::High);
        t.setKind(2, Kind::Fold);
        t.setModulation(0, 3, 0.6f);
        t.setPitchStart(5, 0.5f);
    };
    changes(voice.next());
    changes(fresh);
    voice.noteOn(0.6f);
    fresh.noteOn(0.6f);
    render(voice, kChoke);
    REQUIRE(render(voice, 24000) == render(fresh, 24000));
}

TEST_CASE("MatrixSynth: at 2x a staged note equals a fresh voice once the fade has left the decimator", "[matrixsynth][staging][oversampling]")
{
    // As the 1× test, oversampled: the 1 ms fade is 96 2× samples = 48
    // output samples, so the note starts on output sample 48.  The
    // decimator (47 taps at 2×) still holds the fade's last 2× samples for
    // its next 46 2× samples = 23 output samples (header); from there on the
    // output is exactly the fresh voice's (the FIR is linear and the tail's
    // terms are gone).  Kinds are staged too (mixed patches differ in kind).
    for (uint32_t seed : { 1u, 2u, 3u })
    {
        MatrixSynth6 voice, fresh;
        for (auto* v : { &voice, &fresh })
        {
            v->setOversampling(true);
            v->prepare(kSR);
        }
        mixedPatch(voice, 220.0f, seed);
        voice.noteOn(0.9f);
        render(voice, 4000);
        mixedPatch(voice.next(), 330.0f, seed + 100u);
        mixedPatch(fresh, 330.0f, seed + 100u);
        voice.noteOn(0.7f);
        fresh.noteOn(0.7f);
        render(voice, kChoke);
        const auto a = render(voice, 24000), b = render(fresh, 24000);
        REQUIRE(std::vector<float>(a.begin() + 23, a.end()) == std::vector<float>(b.begin() + 23, b.end()));
    }
}

TEST_CASE("MatrixSynth: the latest live kind call decides", "[matrixsynth][staging][kind]")
{
    // Header: setting the kind in effect again cancels a waiting change —
    // whether the voice is still sounding or has gone idle meanwhile; a
    // staged kind wins over a waiting live one.
    MatrixSynth6 tone;
    neutral(tone, 440.0f);
    tone.noteOn(1.0f);
    const auto toneNote = render(tone, 4800);

    MatrixSynth6 s;
    neutral(s, 440.0f);
    s.noteOn(1.0f);
    render(s, 1000);
    s.setKind(0, Kind::Noise);
    s.setKind(0, Kind::Tone); // still sounding: cancels
    s.noteOff();
    while (s.isActive()) s.process();
    s.noteOn(1.0f);
    REQUIRE(s.getKind(0) == Kind::Tone);
    REQUIRE(render(s, 4800) == toneNote);

    s.setKind(0, Kind::Noise); // sounding: waits
    s.noteOff();
    while (s.isActive()) s.process();
    REQUIRE(s.getKind(0) == Kind::Tone);
    s.setKind(0, Kind::Tone); // idle now: the in-effect kind, cancels
    s.noteOn(1.0f);
    REQUIRE(s.getKind(0) == Kind::Tone);
    REQUIRE(render(s, 4800) == toneNote);

    s.setKind(0, Kind::Noise);
    s.next().setKind(0, Kind::Ring);
    s.noteOn(1.0f);
    render(s, kChoke);
    REQUIRE(s.getKind(0) == Kind::Ring);
}

TEST_CASE("MatrixSynth: a kind change during the 2x ring-out waits", "[matrixsynth][staging][kind][oversampling]")
{
    // At 2× the voice stays active while the decimator rings out after the
    // note ends (23 output samples, MatrixFM: isActive); a kind change then
    // is still deferred: the ring-out is unchanged, and the kind applies at
    // the next note start.
    auto make = [](MatrixSynth6& s) {
        neutral(s, 440.0f);
        s.setOversampling(true);
        s.setDecay(0, 0.01f);
        s.setSustain(0, 0.0f);
        s.noteOn(1.0f);
    };
    MatrixSynth6 a, b;
    make(a);
    make(b);
    int end = 0;
    while (a.isActive())
    {
        a.process();
        ++end;
    }
    for (int i = 0; i < end - 10; ++i) b.process();
    b.setKind(0, Kind::Noise);
    REQUIRE(b.getKind(0) == Kind::Tone);
    for (int i = 0; i < 10; ++i) b.process();
    REQUIRE_FALSE(b.isActive());
    REQUIRE(b.getKind(0) == Kind::Tone);
    b.noteOn(1.0f);
    REQUIRE(b.getKind(0) == Kind::Noise);
}

// ---------------------------------------------------------------------------
// Range, stability, clamps
// ---------------------------------------------------------------------------

TEST_CASE("MatrixSynth: random mixed patches stay finite and bounded for 10 s", "[matrixsynth][range]")
{
    // Header bound for any patch: ±2.5·2·(N − 1) = ±25 for N = 6.  Random
    // patches with two Filters that may feed each other and Rings fed by
    // anything; 2× adds the decimator's L1 norm 1.59 (MatrixFM) on top.
    // Long-run: 10 s per patch at 1× and 2×, live changes every 100 ms,
    // retriggers every 0.5 s.
    for (uint32_t seed = 1; seed <= 4; ++seed)
        for (bool os : { false, true })
        {
            MatrixSynth6 s;
            s.setOversampling(os);
            s.prepare(kSR);
            mixedPatch(s, 110.0f, seed);
            s.setKind(static_cast<int>(seed + 1) % 6, Kind::Filter);
            s.setOutput(5, 1.0f);
            s.noteOn(1.0f);
            bool ok = true;
            for (int i = 0; i < 10 * 48000; ++i)
            {
                if (i % 4800 == 0) s.setShape(i / 4800 % 5, urand());
                if (i % 24000 == 0) s.noteOn(urand());
                const float v = s.process();
                if (!std::isfinite(v) || std::fabs(v) > (os ? 25.0f * 1.59f : 25.0f)) ok = false;
            }
            REQUIRE(ok);
        }
}

TEST_CASE("MatrixSynth: setters clamp and ignore out-of-range operators", "[matrixsynth][clamp]")
{
    MatrixSynth6 s;
    s.setModulation(0, 1, 5.0f);
    REQUIRE(s.getModulation(0, 1) == 1.0f);
    s.setModulation(0, 1, -1.0f);
    REQUIRE(s.getModulation(0, 1) == 0.0f);
    s.setShape(0, 2.0f);
    REQUIRE(s.getShape(0) == 1.0f);
    s.setNoiseWidth(0, 100.0f);
    REQUIRE(s.getNoiseWidth(0) == MatrixSynth6::kMaxNoiseWidth);
    s.setNoiseWidth(0, 0.0f);
    REQUIRE(s.getNoiseWidth(0) == MatrixSynth6::kMinNoiseWidth);
    s.setFoldGain(0, 0.0f);
    REQUIRE(s.getFoldGain(0) == MatrixSynth6::kMinFoldGain);
    s.setFoldGain(0, 99.0f);
    REQUIRE(s.getFoldGain(0) == MatrixSynth6::kMaxFoldGain);
    s.setFoldBias(0, -3.0f);
    REQUIRE(s.getFoldBias(0) == -1.0f);
    s.setFilterResonance(0, 7.0f);
    REQUIRE(s.getFilterResonance(0) == 1.0f);
    s.setPitchStart(0, 1000.0f);
    REQUIRE(s.getPitchStart(0) == MatrixSynth6::kMaxPitchStart);
    s.setPitchStart(0, 0.0f);
    REQUIRE(s.getPitchStart(0) == MatrixSynth6::kMinPitchStart);
    s.setPitchFall(0, 1e9f);
    REQUIRE(s.getPitchFall(0) == MatrixSynth6::kMaxPitchFall);
    // Out of range: ignored, no effect, no crash.
    s.setKind(6, Kind::Noise);
    s.setKind(-1, Kind::Noise);
    s.setShape(6, 0.5f);
    s.setModulation(6, 0, 1.0f);
    s.next().setLevel(6, 0.0f);
    s.next().setModulation(0, 6, 1.0f);
    REQUIRE(s.next().empty());
    REQUIRE(s.getKind(6) == Kind::Tone);
    MatrixSynth four;
    four.setKind(4, Kind::Noise);
    REQUIRE(four.getKind(4) == Kind::Tone);
    // Kinds outside the enum clamp to its ends, live and staged.
    s.setKind(0, static_cast<Kind>(7));
    REQUIRE(s.getKind(0) == Kind::Filter);
    s.setKind(0, static_cast<Kind>(-3));
    REQUIRE(s.getKind(0) == Kind::Tone);
    s.next().setKind(1, static_cast<Kind>(42));
    s.noteOn(1.0f);
    REQUIRE(s.getKind(1) == Kind::Filter);
}

TEST_CASE("MatrixSynth: reset silences; an idle voice outputs exactly 0", "[matrixsynth]")
{
    MatrixSynth6 s;
    s.prepare(kSR);
    mixedPatch(s, 200.0f, 11u);
    s.noteOn(1.0f);
    render(s, 2000);
    s.reset();
    REQUIRE_FALSE(s.isActive());
    for (float v : render(s, 1000)) REQUIRE(v == 0.0f);
}
