#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/MatrixFM.h>
#include "PitchAnalysis.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

using Catch::Matchers::WithinAbs;
using ideath::MatrixFM;
using ideath::MatrixFM6;

// 48 kHz throughout: 1 s windows put every integer-Hz component on an exact
// DFT bin, and 30 Hz / 300 Hz / 1 kHz periods are whole sample counts.
static constexpr float kSR = 48000.0f;
static constexpr double kPi = 3.14159265358979323846;
static constexpr int kN = MatrixFM::kNumOperators;

namespace {

/// Amplitude of the sinusoid at `hz` in y[start, start + n) (single-bin DFT;
/// exact when the window holds a whole number of its periods).
double binAmp(const std::vector<float>& y, int start, int n, double hz)
{
    const double w = 2.0 * kPi * hz / kSR;
    double re = 0.0, im = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double v = y[static_cast<size_t>(start + i)];
        re += v * std::cos(w * i);
        im -= v * std::sin(w * i);
    }
    return 2.0 * std::sqrt(re * re + im * im) / n;
}

/// Bessel function of the first kind J_n(x), n ≥ 0, from its power series
/// Σ (−1)^k (x/2)^(2k+n) / (k! (k+n)!).  For x ≤ 15, 80 terms converge (the
/// terms peak near k ≈ x/2 and then fall factorially); cancellation in the
/// alternating sum costs ≈ 5 digits at x = 15 (error ≈ 1e-11), far below
/// the 1e-4 tolerances it is used with.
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

template <class FM>
std::vector<float> render(FM& fm, int n)
{
    std::vector<float> y(static_cast<size_t>(n));
    for (auto& v : y) v = fm.process();
    return y;
}

/// A neutral patch: every operator at ratio 1, level 1, instant attack
/// (1 sample), sustain 1, velocity ignored; operator 0 the only carrier; no
/// modulation.  Called while idle, so every value applies at once.
template <class FM>
void neutral(FM& fm, float freq)
{
    constexpr int ops = FM::kNumOperators;
    fm.setFrequency(freq);
    for (int op = 0; op < ops; ++op)
    {
        fm.setRatio(op, 1.0f);
        fm.setDetune(op, 0.0f);
        fm.setLevel(op, 1.0f);
        fm.setAttack(op, 0.0f);
        fm.setDecay(op, 0.05f);
        fm.setSustain(op, 1.0f);
        fm.setRelease(op, 0.05f);
        fm.setVelocitySensitivity(op, 0.0f);
        fm.setOutput(op, op == 0 ? 1.0f : 0.0f);
        for (int dst = 0; dst < ops; ++dst) fm.setModulation(op, dst, 0.0f);
    }
}

float maxAbsStep(const std::vector<float>& y, int from, int to)
{
    float m = 0.0f;
    for (int i = std::max(from, 1); i < to; ++i)
        m = std::max(m, std::fabs(y[static_cast<size_t>(i)] - y[static_cast<size_t>(i - 1)]));
    return m;
}

/// 10·log10(energy above `fracOfSr`·sr / total energy), Hann-windowed.
double energyAboveDb(const std::vector<float>& y, double fracOfSr)
{
    const size_t fft = 65536;
    std::vector<float> seg(y.end() - static_cast<long>(fft), y.end());
    const auto p = pitch_analysis::powerSpectrum(seg, fft);
    double hi = 0.0, total = 0.0;
    for (size_t k = 1; k < p.size(); ++k)
    {
        total += p[k];
        if (static_cast<double>(k) / fft >= fracOfSr) hi += p[k];
    }
    return 10.0 * std::log10(std::max(hi, 1e-300) / total);
}

/// Positive-going zero crossings in y[start, start + n).
int upCrossings(const std::vector<float>& y, int start, int n)
{
    int c = 0;
    for (int i = start + 1; i < start + n; ++i)
        if (y[static_cast<size_t>(i - 1)] < 0.0f && y[static_cast<size_t>(i)] >= 0.0f) ++c;
    return c;
}

bool allFiniteAndBounded(const std::vector<float>& y, float bound)
{
    for (float v : y)
        if (!std::isfinite(v) || std::fabs(v) > bound) return false;
    return true;
}

} // namespace

// Output bound for every test that checks it: |out| ≤ 1 is the header's
// contract (convex combination of operator outputs, each sin × gains ≤ 1).
// 1e-6 covers float rounding of the weighted sum and its division: ≤ N + 1
// roundings of 2^-24 relative, 3.0e-7 for 4 operators, 4.2e-7 for 6.
static constexpr float kOutBound = 1.0f + 1e-6f;

// Per-sample error of one operator against a double-precision model.  The
// phase is accumulated in double (drift ≤ 2^-53 cycle per sample, nil
// here); the sine argument is then built in float32: float(phase) (≤ 2^-25
// cycle = 1.9e-7 rad), × float(2π) (1.7e-7 rad + 2^-24·2π = 3.7e-7), + the
// phase-modulation sum (2^-24·|arg| with |arg| ≤ 2π + 4 → 6.1e-7, plus the
// sum's own roundings, one per non-zero input — 0·y and + 0 are exact —
// ≈ 4·2.4e-7 for the ≤ 4 non-zero inputs every model test here gives an
// operator; six would add 4.8e-7 → 2.7e-6), and sinf adds ≤ 1 ulp (6e-8):
// together ≤ 2.6e-6 rad, hence ≤ 2.6e-6 on the output.  A modulator's error reaches
// its target × I: a carrier under index I is off by ≤ (1 + I)·2.6e-6.
static constexpr double kOpErr = 2.6e-6;

// Spectral amplitudes: a single-bin DFT moves by ≤ 2·max|error| → for
// I ≤ 4, 2·5·kOpErr = 2.6e-5; 1e-4 keeps a 4× margin and is still 340×
// below the smallest non-zero line checked (J_4(2) = 0.034).
static constexpr double kSpecTol = 1e-4;

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

TEST_CASE("MatrixFM: default-constructed voice plays a sine without prepare", "[matrixfm]")
{
    // Default: 44.1 kHz, 440 Hz, operator 0 the only carrier at level 1,
    // sustain 1 → a steady sine.  Peak over 0.1 s (44 cycles) reaches 1
    // within sin's curvature between samples: 1 − cos(π·440/44100) ≈ 4.9e-4.
    MatrixFM fm;
    fm.noteOn(1.0f);
    float peak = 0.0f;
    for (int i = 0; i < 4410; ++i)
    {
        const float s = fm.process();
        REQUIRE(std::isfinite(s));
        peak = std::max(peak, std::fabs(s));
    }
    REQUIRE(peak <= kOutBound);
    REQUIRE(peak > 1.0f - 1e-3f);
}

TEST_CASE("MatrixFM: noteOff releases to idle; idle output is exactly 0", "[matrixfm]")
{
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 440.0f);
    REQUIRE_FALSE(fm.isActive());
    REQUIRE(fm.process() == 0.0f);

    fm.noteOn(1.0f);
    render(fm, 100);
    REQUIRE(fm.isActive());
    fm.noteOff();
    // Release 50 ms: −60 dB per release time (AdsrEnvelope coefficient
    // convention), flush at 1e-5 = −100 dB → 100/60 × 50 ms = 83 ms; 0.5 s
    // is ample.
    render(fm, static_cast<int>(0.5f * kSR));
    REQUIRE_FALSE(fm.isActive());
    for (int i = 0; i < 100; ++i) REQUIRE(fm.process() == 0.0f);
}

TEST_CASE("MatrixFM: a percussive patch goes idle without noteOff", "[matrixfm]")
{
    // Drums are often hit without a note-off.  Every operator decaying to
    // sustain 0 leaves the voice silent: it must count as idle so the next
    // hit starts at once (no 1 ms fade over silence), values apply without
    // a glide and an oversampling switch is taken.  Decay 50 ms reaches the
    // AdsrEnvelope's snap to sustain (|level − 0| < 1e-4 = −80 dB, i.e.
    // 80/60 × 50 ms = 67 ms); 0.2 s is ample.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 200.0f);
    for (int op = 0; op < kN; ++op) fm.setSustain(op, 0.0f);
    fm.noteOn(1.0f);
    const auto first = render(fm, 100);
    render(fm, static_cast<int>(0.2f * kSR));
    REQUIRE_FALSE(fm.isActive());
    REQUIRE(fm.process() == 0.0f);
    fm.setOversampling(true);
    REQUIRE(fm.getLatencySamples() == 11);
    fm.setOversampling(false);
    // Next hit starts immediately and equals the first (phase reset).
    fm.noteOn(1.0f);
    const auto second = render(fm, 100);
    for (int i = 0; i < 100; ++i) REQUIRE(second[static_cast<size_t>(i)] == first[static_cast<size_t>(i)]);
}

TEST_CASE("MatrixFM: operators nobody hears do not keep the voice active", "[matrixfm]")
{
    // A kick: carrier 0 and modulator 1 decay to sustain 0 (50 ms → idle by
    // 67 ms, as above); operators 2 and 3 keep the default sustain 1 but are
    // not heard (output 0, modulating nothing).  In the second section the
    // modulator itself holds sustain 1 but only modulates the carrier,
    // which has decayed to 0, so it is not heard either.  Both go idle by
    // 0.2 s: the next hit starts at once (bit-exact with the first, no 1 ms
    // fade) and an oversampling switch is taken.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 55.0f);
    fm.setRatio(1, 2.0f);
    fm.setModulation(1, 0, 5.0f);
    fm.setSustain(0, 0.0f);
    SECTION("unrouted operators held at sustain 1") { fm.setSustain(1, 0.0f); }
    SECTION("a held modulator of a silent carrier") {}
    fm.noteOn(1.0f);
    const auto first = render(fm, 100);
    render(fm, static_cast<int>(0.2f * kSR));
    REQUIRE_FALSE(fm.isActive());
    fm.noteOn(1.0f);
    const auto second = render(fm, 100);
    for (int i = 0; i < 100; ++i) REQUIRE(second[static_cast<size_t>(i)] == first[static_cast<size_t>(i)]);
    render(fm, static_cast<int>(0.2f * kSR));
    REQUIRE_FALSE(fm.isActive());
    fm.setOversampling(true);
    REQUIRE(fm.getLatencySamples() == 11);
}

TEST_CASE("MatrixFM: an idle voice stays silent until the next note", "[matrixfm]")
{
    // Carrier 0 decays to sustain 0 → idle (by 67 ms, as above), while
    // operator 2 was still held at sustain 1.  The note is over for every
    // operator: routing the held one to the output, raising the carrier's
    // sustain, or switching oversampling must not bring anything back —
    // the output stays exactly 0 and the voice idle.  The switch is taken
    // at once (the voice is silent).
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 200.0f);
    fm.setSustain(0, 0.0f);
    fm.noteOn(1.0f);
    render(fm, static_cast<int>(0.2f * kSR));
    REQUIRE_FALSE(fm.isActive());
    fm.setOutput(2, 1.0f);
    fm.setSustain(0, 1.0f);
    REQUIRE_FALSE(fm.isActive());
    for (float v : render(fm, 1000)) REQUIRE(v == 0.0f);
    REQUIRE_FALSE(fm.isActive());
    fm.setOversampling(true);
    REQUIRE(fm.getLatencySamples() == 11);
    for (float v : render(fm, 1000)) REQUIRE(v == 0.0f);
    fm.noteOn(1.0f);
    REQUIRE(fm.isActive());
}

TEST_CASE("MatrixFM: muting every output keeps the voice until the glide lands", "[matrixfm]")
{
    const int N = static_cast<int>(std::lround(MatrixFM::kSmoothingSeconds * kSR));
    SECTION("1×")
    {
        // Outputs gliding to 0 are still heard until they land: the voice
        // must not go idle (and drop to 0) mid-glide.  Each step within the
        // output glide allowance 2π·f/sr + 2/N; silent and idle once landed.
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 500.0f);
        fm.noteOn(1.0f);
        auto y = render(fm, 24); // 500 Hz peak
        fm.setOutput(0, 0.0f);
        const auto after = render(fm, N);
        y.insert(y.end(), after.begin(), after.end());
        REQUIRE(maxAbsStep(y, 1, static_cast<int>(y.size())) <= 2 * kPi * 500.0 / kSR + 2.0 / N + 1e-5);
        REQUIRE(y.back() == 0.0f);
        REQUIRE_FALSE(fm.isActive());
    }
    SECTION("2×: the decimator rings out")
    {
        // At 2× the decimator still holds the end of the glide when it
        // lands; the voice must play it out, not cut it.  Reference: the
        // same voice kept sounding by operator 3 — output 0.5 and level 1
        // (heard, live) but velocity factor 0, so it adds exactly 0 and
        // leaves the normalisation (Σ outputs ≤ 1) unchanged; the muted
        // voice has operator 3 at level 0 instead (not heard).  Both run the
        // same arithmetic, so they must match bit for bit through the
        // ring-out, and the muted one goes idle exactly 23 outputs after the
        // glide lands (header: the 47-tap window).  Muted by output and by
        // level.
        for (bool byLevel : { false, true })
        {
            MatrixFM a, b;
            for (MatrixFM* fm : { &a, &b })
            {
                fm->prepare(kSR);
                neutral(*fm, 60.0f);
                fm->setOversampling(true);
                fm->setOutput(0, 0.5f);
                fm->setOutput(3, 0.5f);
                fm->setVelocitySensitivity(3, 1.0f);
            }
            a.setLevel(3, 0.0f);
            a.noteOn(0.0f);
            b.noteOn(0.0f);
            for (int i = 0; i < 200; ++i) REQUIRE(a.process() == b.process()); // 60 Hz peak
            for (MatrixFM* fm : { &a, &b })
            {
                if (byLevel) fm->setLevel(0, 0.0f);
                else fm->setOutput(0, 0.0f);
            }
            INFO("by level " << byLevel);
            for (int i = 0; i < N + 23; ++i)
            {
                REQUIRE(a.isActive());
                REQUIRE(a.process() == b.process());
            }
            REQUIRE_FALSE(a.isActive());
            REQUIRE(a.process() == 0.0f);
        }
    }
}

TEST_CASE("MatrixFM: reset silences and restores a fresh voice", "[matrixfm]")
{
    // After reset() the next note must be sample-for-sample the note of a
    // freshly prepared voice with the same parameters (deterministic state:
    // phases, feedback history, envelopes, glides) → exact equality.
    MatrixFM a, b;
    for (MatrixFM* fm : { &a, &b })
    {
        fm->prepare(kSR);
        neutral(*fm, 220.0f);
        fm->setRatio(1, 2.0f);
        fm->setModulation(1, 0, 2.0f);
        fm->setModulation(0, 0, 0.7f);
    }
    a.noteOn(1.0f);
    render(a, 3001);
    a.setModulation(1, 0, 3.0f); // leave a glide half-way
    render(a, 100);
    a.reset();
    REQUIRE_FALSE(a.isActive());
    REQUIRE(a.process() == 0.0f);

    b.setModulation(1, 0, 3.0f);
    a.noteOn(1.0f);
    b.noteOn(1.0f);
    for (int i = 0; i < 2000; ++i) REQUIRE(a.process() == b.process());
}

TEST_CASE("MatrixFM: prepare at a new sample rate keeps envelope times", "[matrixfm]")
{
    // Attack 10 ms set at 48 kHz, then prepare(96 kHz): the linear attack
    // must take 960 samples, env[n] = (n+1)/960, so |y[n]| ≤ (n+1)/960.  A
    // rate left at its 48 kHz value would rise twice as fast and break the
    // bound at the first sine peak (n ≈ 24 at 1 kHz, 0.05 vs 0.026).  3e-5:
    // the envelope sums its float rate n ≤ 960 times, each add rounding by
    // ≤ 2^-25 below 1 → ≤ 960·2^-25 = 2.9e-5.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 1000.0f);
    fm.setAttack(0, 0.010f);
    fm.prepare(96000.0f);
    fm.setFrequency(1000.0f);
    fm.noteOn(1.0f);
    for (int n = 0; n < 960; ++n)
        REQUIRE(std::fabs(fm.process()) <= (n + 1) / 960.0f + 3e-5f);
}

// ---------------------------------------------------------------------------
// Carrier only
// ---------------------------------------------------------------------------

TEST_CASE("MatrixFM: a lone carrier is a unit sine at the set frequency", "[matrixfm][spectrum]")
{
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 1000.0f);
    fm.noteOn(1.0f);
    const auto y = render(fm, 2 * static_cast<int>(kSR));

    // 1 s window = 1000 whole periods → the 1 kHz bin is exact (kSpecTol).
    const double a = binAmp(y, 48000, 48000, 1000.0);
    REQUIRE_THAT(a, WithinAbs(1.0, kSpecTol));

    // Nothing else: mean square of a unit sine is 1/2; whatever is not the
    // 1 kHz partial is ms − a²/2.  For a pure tone that is only the bin
    // estimate's error a·kSpecTol ≤ 1e-4 (the rounding power kOpErr² is
    // negligible), so the bound is 2·kSpecTol: an extra partial of
    // amplitude b adds b²/2 and fails from b ≈ 0.014 (−37 dB) up.
    double ms = 0.0;
    for (int i = 48000; i < 96000; ++i) ms += static_cast<double>(y[static_cast<size_t>(i)]) * y[static_cast<size_t>(i)];
    ms /= 48000.0;
    REQUIRE(std::fabs(ms - a * a / 2.0) <= 2 * kSpecTol);
}

TEST_CASE("MatrixFM: ratio and detune set the operator frequency", "[matrixfm]")
{
    // f = base × ratio × 2^(cents/1200).  Positive-going zero crossings over
    // exactly 1 s count whole cycles: f·T ± 1 (the count of a periodic
    // crossing over a fixed window is quantised to ±1).
    struct Case { float ratio; float cents; };
    for (Case c : { Case{ 1.0f, 0.0f }, Case{ 1.5f, -100.0f }, Case{ 3.0f, 50.0f }, Case{ 0.5f, 0.0f } })
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 1000.0f);
        fm.setRatio(0, c.ratio);
        fm.setDetune(0, c.cents);
        fm.noteOn(1.0f);
        const auto y = render(fm, 48100);
        const double f = 1000.0 * c.ratio * std::pow(2.0, c.cents / 1200.0);
        REQUIRE(std::abs(upCrossings(y, 100, 48000) - f) <= 1.0 + 1e-9);
    }
}

TEST_CASE("MatrixFM: velocity sensitivity scales operator output", "[matrixfm]")
{
    // y = sin × env × level × (1 + sens·(vel − 1)).  Carrier amplitude at
    // vel 0.5: sens 0 → 1, sens 0.5 → 0.75, sens 1 → 0.5 (kSpecTol).
    for (float sens : { 0.0f, 0.5f, 1.0f })
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 1000.0f);
        fm.setVelocitySensitivity(0, sens);
        fm.noteOn(0.5f);
        const auto y = render(fm, 48000);
        REQUIRE_THAT(binAmp(y, 0, 48000, 1000.0), WithinAbs(1.0 + sens * (0.5 - 1.0), kSpecTol));
    }
}

// ---------------------------------------------------------------------------
// One carrier, one modulator: Bessel sidebands
// ---------------------------------------------------------------------------

// sin(ωc·t + I·sin(ωm·t + φ)) = Σ_n J_n(I)·sin((ωc + n·ωm)·t + n·φ):
// the line at fc + n·fm has amplitude |J_n(I)| (J_−n = (−1)^n J_n).  The
// modulator's phase φ (including a one-sample delay) does not change it.
// Carrier 3 kHz, modulator 300 Hz: the checked lines n = −8…+8 lie in
// 600 Hz…5.4 kHz.  Lines n ≤ −11 fall below 0 Hz and mirror onto checked
// bins (n = −11 onto 300 Hz — unchecked; n = −12 onto 600 Hz, n = −8), at
// most one per bin; at the largest index, I = 4, the largest that lands on
// a checked bin is J_12(4) = 6.3e-6.  Window 0.1 s (from 0.01 s, past the
// one-sample start transient) = 30 modulator periods → every line on an
// exact bin.  Tolerance kSpecTol: the 2.6e-5 rounding budget + 6.3e-6 of
// folded line = 3.2e-5 < 1e-4.
template <class FM = MatrixFM>
static void checkBessel(int carrier, int modulator, float index)
{
    FM fm;
    fm.prepare(kSR);
    neutral(fm, 300.0f);
    // Every other operator at level 0 (exactly 0 output, so the lines are
    // unchanged): a carrier that read some other operator instead of
    // `modulator` would then stay a pure sine.
    for (int op = 0; op < FM::kNumOperators; ++op)
        if (op != carrier && op != modulator) fm.setLevel(op, 0.0f);
    fm.setOutput(0, 0.0f);
    fm.setOutput(carrier, 1.0f);
    fm.setRatio(carrier, 10.0f);
    fm.setRatio(modulator, 1.0f);
    fm.setModulation(modulator, carrier, index);
    fm.noteOn(1.0f);
    const auto y = render(fm, 6000);
    for (int n = -8; n <= 8; ++n)
    {
        const double expected = std::fabs(besselJ(std::abs(n), index));
        INFO("carrier " << carrier << " modulator " << modulator << " I " << index << " n " << n);
        REQUIRE_THAT(binAmp(y, 480, 4800, 3000.0 + 300.0 * n), WithinAbs(expected, kSpecTol));
    }
}

TEST_CASE("MatrixFM: modulator → carrier sidebands follow J_n(I)", "[matrixfm][spectrum]")
{
    // Back edge (src 1 > dst 0, one sample late) and forward edge (src 0 <
    // dst 1, same sample) must give the same magnitudes.  I = 2.4048 puts
    // the carrier on the first zero of J_0.
    for (float index : { 1.0f, 2.0f, 2.4048256f, 4.0f })
    {
        checkBessel(0, 1, index);
        checkBessel(1, 0, index);
        checkBessel(3, 2, index); // any pair, any direction
        checkBessel(2, 3, index);
    }
}

TEST_CASE("MatrixFM: modulator velocity scales the index", "[matrixfm][spectrum]")
{
    // Modulator level at vel 0.5 with sens 1 is 0.5, so its peak phase
    // deviation is 0.5·I: sidebands follow J_n(I/2).  Tolerance as above.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 300.0f);
    fm.setRatio(0, 10.0f);
    fm.setModulation(1, 0, 4.0f);
    fm.setVelocitySensitivity(1, 1.0f);
    fm.noteOn(0.5f);
    const auto y = render(fm, 6000);
    for (int n = -6; n <= 6; ++n)
        REQUIRE_THAT(binAmp(y, 480, 4800, 3000.0 + 300.0 * n),
                     WithinAbs(std::fabs(besselJ(std::abs(n), 2.0)), kSpecTol));
}

// ---------------------------------------------------------------------------
// Evaluation order (documented in the header) — sample-exact model
// ---------------------------------------------------------------------------

// Model: with phase reset and a 1-sample attack, operator i's output at
// sample n is sin(2π·f_i·n/sr + phase input), env = 1 from n = 0.  With
// I = 2 the carrier is off by ≤ (1 + I)·kOpErr = 7.8e-6; 2e-5 is a 2.5×
// margin.  Feedback at β = 0.8 < 1 is a contraction (linearised roots
// 0.86 and −0.46 for c = 1, |z|² = 0.4 for c = −1): an argument error is
// amplified by ≤ 1/(1 − β) = 5 → 1.3e-5; 3e-5 for the same margin.  (β ≥ 1
// would make the loop locally expanding where cos θ ≈ 1, and a float
// implementation would legitimately leave a double model.)
TEST_CASE("MatrixFM: back edges arrive one sample late, forward edges at once", "[matrixfm]")
{
    const double fc = 1000.0, fmHz = 250.0, I = 2.0;
    const double wc = 2.0 * kPi * fc / kSR, wm = 2.0 * kPi * fmHz / kSR;

    SECTION("back edge 1 → 0")
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 250.0f);
        fm.setRatio(0, 4.0f);
        fm.setModulation(1, 0, static_cast<float>(I));
        fm.noteOn(1.0f);
        for (int n = 0; n < 480; ++n)
        {
            const double ymPrev = n == 0 ? 0.0 : std::sin(wm * (n - 1));
            REQUIRE_THAT(fm.process(), WithinAbs(std::sin(wc * n + I * ymPrev), 2e-5));
        }
    }
    SECTION("forward edge 0 → 1")
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 250.0f);
        fm.setOutput(0, 0.0f);
        fm.setOutput(1, 1.0f);
        fm.setRatio(1, 4.0f);
        fm.setModulation(0, 1, static_cast<float>(I));
        fm.noteOn(1.0f);
        for (int n = 0; n < 480; ++n)
            REQUIRE_THAT(fm.process(), WithinAbs(std::sin(wc * n + I * std::sin(wm * n)), 2e-5));
    }
    SECTION("self-feedback reads the mean of the last two outputs")
    {
        const double beta = 0.8;
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 1000.0f);
        fm.setModulation(0, 0, static_cast<float>(beta));
        fm.noteOn(1.0f);
        double y1 = 0.0, y2 = 0.0;
        for (int n = 0; n < 480; ++n)
        {
            const double y = std::sin(wc * n + beta * 0.5 * (y1 + y2));
            REQUIRE_THAT(fm.process(), WithinAbs(y, 3e-5));
            y2 = y1;
            y1 = y;
        }
    }
}

// ---------------------------------------------------------------------------
// Self-feedback
// ---------------------------------------------------------------------------

// Operator `op` alone at output 1 with self-feedback β; every other
// operator at level 0, so it outputs exactly 0 and a feedback read from the
// wrong operator's history would leave a pure sine (h2 = 0 instead of the
// Kepler h2 = J_2(2β)/β = 0.229 at β = 0.5).
template <class FM>
static std::vector<float> renderSelfFeedback(int op, double beta)
{
    FM fm;
    fm.prepare(kSR);
    neutral(fm, 30.0f);
    for (int other = 0; other < FM::kNumOperators; ++other)
        if (other != op) fm.setLevel(other, 0.0f);
    fm.setOutput(0, 0.0f);
    fm.setOutput(op, 1.0f);
    fm.setModulation(op, op, static_cast<float>(beta));
    fm.noteOn(1.0f);
    return render(fm, 96000);
}

TEST_CASE("MatrixFM: self-feedback matches the Kepler series at low pitch", "[matrixfm][feedback]")
{
    // Continuous self-modulation y = sin θ, θ = ωt + β·y, is Kepler's
    // equation (E = M + e·sin E) with the Bessel series
    //   y = Σ_n (2 / (n·β))·J_n(n·β)·sin(n·ω·t)        (β < 1).
    // The discrete loop reads (y[n−1] + y[n−2])/2 instead of y(t): with
    // |y'| ≤ ω/(1 − β) the read differs from y[n] by D ≤ 1.5·ω·T/(1 − β),
    // and the error obeys |e| ≤ β·D + β·|e| → |e| ≤ 1.5·β·ω·T/(1 − β)².
    // β = 0.5, 30 Hz at 48 kHz: |e| ≤ 3·ω·T = 0.0118; a harmonic amplitude
    // moves by ≤ √2·rms(e) ≤ 0.0167.
    // Run on operator 0 of MatrixFM and on operators 4 and 5 of MatrixFM6
    // (the diagonal of the two added operators).
    const double beta = 0.5;
    struct Case { int ops; int op; };
    for (Case c : { Case{ 4, 0 }, Case{ 6, 4 }, Case{ 6, 5 } })
    {
        const auto y = c.ops == 4 ? renderSelfFeedback<MatrixFM>(c.op, beta)
                                  : renderSelfFeedback<MatrixFM6>(c.op, beta);
        for (int n = 1; n <= 4; ++n)
        {
            const double expected = 2.0 / (n * beta) * besselJ(n, n * beta);
            INFO(c.ops << " operators, op " << c.op << ", harmonic " << n);
            REQUIRE_THAT(binAmp(y, 48000, 48000, 30.0 * n), WithinAbs(expected, 0.0167));
        }
    }
}

TEST_CASE("MatrixFM: more feedback, more harmonics", "[matrixfm][feedback]")
{
    // Kepler series: h2/h1 = J_2(2β) / (2·J_1(β)) = 0, 0.123, 0.237, 0.332
    // for β = 0, 0.25, 0.5, 0.75 — strictly increasing.  At β = 0 the
    // operator is a pure sine: h2/h1 ≤ kSpecTol.
    double prev = -1.0;
    for (double beta : { 0.0, 0.25, 0.5, 0.75 })
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 30.0f);
        fm.setModulation(0, 0, static_cast<float>(beta));
        fm.noteOn(1.0f);
        const auto y = render(fm, 96000);
        const double ratio = binAmp(y, 48000, 48000, 60.0) / binAmp(y, 48000, 48000, 30.0);
        if (beta == 0.0) REQUIRE(ratio <= kSpecTol);
        REQUIRE(ratio > prev);
        prev = ratio;
    }
}

// Shared criterion of the two "smooth" tests below: energy above 0.3·sr
// (where the loops' own modes would ring: sr/3 for the averaged feedback,
// sr/2 for a one-sample loop) below −80 dB of the total.  Float rounding
// cannot reach it: each operator is off by ≤ kOpErr·(1 + I) per sample and
// a contracting loop of gain g amplifies that by ≤ 1/(1 − g); even all of it
// above 0.3·sr is ≤ −88.7 dB (feedback, below) and −102.7 dB (loop) of a
// unit sine's 0.5 power.  A ringing mode is held only by the sine's own
// saturation and grows to the signal's level; a 1 % ripple is already
// −40 dB.
static constexpr double kSmoothHighDb = -80.0;

TEST_CASE("MatrixFM: moderate feedback is smooth, with no energy near the loop modes", "[matrixfm][feedback]")
{
    // β = 0.9: the linearised loop z² − (βc/2)z − βc/2 (c = cos(phase))
    // has both roots inside the unit circle for every c ∈ [−1, 1] (c = 1:
    // 0.93, −0.48; c = −1: |z|² = 0.45), so the output is the smooth
    // Kepler-like solution whose harmonics fall as ≈ 0.97^n (n = 480 at
    // 0.3·sr → −131 dB).  Rounding: g = β = 0.9, error ≤ 2.6e-6 / 0.1 =
    // 2.6e-5 → (2.6e-5)² / 0.5 = −88.7 dB.  (Plain one-sample feedback is
    // also stable at 0.9, so this does not tell the two forms apart; the
    // sample-exact β = 0.8 model above pins the formula.)
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 30.0f);
    fm.setModulation(0, 0, 0.9f);
    fm.noteOn(1.0f);
    const auto y = render(fm, 96000);
    REQUIRE(energyAboveDb(y, 0.3) < kSmoothHighDb);
}

TEST_CASE("MatrixFM: maximum feedback stays finite and bounded for 10 s", "[matrixfm][feedback]")
{
    for (float f : { 30.0f, 440.0f, 5000.0f })
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, f);
        fm.setModulation(0, 0, MatrixFM::kMaxModIndex);
        fm.noteOn(1.0f);
        REQUIRE(allFiniteAndBounded(render(fm, 10 * static_cast<int>(kSR)), kOutBound));
    }
}

// ---------------------------------------------------------------------------
// Loops
// ---------------------------------------------------------------------------

TEST_CASE("MatrixFM: a weak two-operator loop is smooth and stable", "[matrixfm][loop]")
{
    // 0 → 1 and 1 → 0 at 0.5 rad each: the per-sample loop gain
    // mod[0][1]·mod[1][0]·c₀·c₁ ≤ 0.25 < 1, so the loop is a contraction and
    // settles on a smooth periodic solution (base 30 Hz, operator 1 at 60 Hz
    // → harmonics of 30 Hz falling geometrically).  Same criterion as the
    // feedback case (kSmoothHighDb; rounding: each operator ≤ 1.5·kOpErr,
    // / (1 − 0.25) → 5.2e-6 → −102.7 dB): no Nyquist limit cycle.  10 s,
    // finite, |y| ≤ 1.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 30.0f);
    fm.setRatio(1, 2.0f);
    fm.setModulation(0, 1, 0.5f);
    fm.setModulation(1, 0, 0.5f);
    fm.noteOn(1.0f);
    const auto y = render(fm, 10 * static_cast<int>(kSR));
    REQUIRE(allFiniteAndBounded(y, kOutBound));
    REQUIRE(energyAboveDb(y, 0.3) < kSmoothHighDb);
    // Still the same periodic signal at the end as after 1 s: fundamental
    // amplitude equal within kSpecTol (both windows carry the same bound).
    REQUIRE_THAT(binAmp(y, 9 * 48000, 48000, 30.0), WithinAbs(binAmp(y, 48000, 48000, 30.0), kSpecTol));
}

TEST_CASE("MatrixFM: strong loops through all operators stay finite and bounded", "[matrixfm][loop]")
{
    // Every operator modulates every other at the maximum index, plus a
    // 3-cycle 1 → 2 → 3 → 1: chaotic, but each operator is a sine times
    // gains ≤ 1, so the output must stay within the ±1 contract.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 110.0f);
    for (int s = 0; s < kN; ++s)
    {
        fm.setRatio(s, 1.0f + 0.37f * s);
        fm.setOutput(s, 1.0f);
        for (int d = 0; d < kN; ++d) fm.setModulation(s, d, MatrixFM::kMaxModIndex);
    }
    fm.noteOn(1.0f);
    REQUIRE(allFiniteAndBounded(render(fm, 10 * static_cast<int>(kSR)), kOutBound));
}

// ---------------------------------------------------------------------------
// Live rewiring
// ---------------------------------------------------------------------------

TEST_CASE("MatrixFM: an index change glides linearly over 10 ms", "[matrixfm][glide]")
{
    // Back edge 1 → 0, index 0 → 2 set between samples k − 1 and k.  The
    // glide moves first, then the sample is computed: I[k + j] = 2·(j + 1)/N
    // for j < N (N = 480 at 48 kHz), 2 from k + N − 1 on.  Sample-exact
    // model as in the evaluation-order test.  The glide computes each value
    // in double as target − step·left (the step's own rounding included,
    // ≈ 1e-16) and rounds it once to float: ≤ 2^-24·2 = 1.2e-7 for an index
    // ≤ 2, which reaches the argument × |y1| ≤ 1; with (1 + I)·kOpErr =
    // 7.8e-6 that is 7.9e-6 → 2e-5 (2.5× margin).
    const int N = static_cast<int>(std::lround(MatrixFM::kSmoothingSeconds * kSR));
    REQUIRE(N == 480);
    const double wc = 2.0 * kPi * 1000.0 / kSR, wm = 2.0 * kPi * 250.0 / kSR;
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 250.0f);
    fm.setRatio(0, 4.0f);
    fm.noteOn(1.0f);
    const int k = 500;
    for (int n = 0; n < 2000; ++n)
    {
        if (n == k) fm.setModulation(1, 0, 2.0f);
        double I = 0.0;
        if (n >= k) I = n - k + 1 >= N ? 2.0 : 2.0 * (n - k + 1) / N;
        const double ymPrev = n == 0 ? 0.0 : std::sin(wm * (n - 1));
        REQUIRE_THAT(fm.process(), WithinAbs(std::sin(wc * n + I * ymPrev), 2e-5));
    }
    REQUIRE(fm.getModulation(1, 0) == 2.0f);
}

// Step allowance while rewiring (header): the output step may not exceed
// what the patch can do on its own plus |Δ|/N.  For carrier 0 fed by a
// back-edge modulator 1:
//   y0[n] = sin(θ[n]),  θ[n] = 2π·φ0[n] + I[n]·y1[n−1]
//   |Δy0| ≤ |Δθ| ≤ 2π·fc/sr + I_max·|Δy1| + |ΔI per sample|·|y1|
//         ≤ 2π·fc/sr + I_max·2π·fm/sr + |ΔI_total|/N.
// 1e-5 covers float rounding.
TEST_CASE("MatrixFM: rewiring a sounding voice keeps steps within the allowance", "[matrixfm][glide]")
{
    const int N = static_cast<int>(std::lround(MatrixFM::kSmoothingSeconds * kSR));
    const double fc = 500.0, fmHz = 50.0;

    SECTION("modulation index jumps, set at the modulator's peak")
    {
        // Modulator period 960 samples, peak at n ≡ 240.  A hard switch by
        // ΔI = 1.5π there would move θ by 1.5π·y1 ≈ 4.7 rad in one sample
        // (an output step up to 2); the allowance is ≈ 0.10.
        for (float to : { 1.5f * static_cast<float>(kPi), MatrixFM::kMaxModIndex })
        {
            MatrixFM fm;
            fm.prepare(kSR);
            neutral(fm, 50.0f);
            fm.setRatio(0, 10.0f);
            fm.noteOn(1.0f);
            auto y = render(fm, 960 * 2 + 240);
            fm.setModulation(1, 0, to);
            const auto after = render(fm, 2 * N);
            y.insert(y.end(), after.begin(), after.end());
            const double allow = 2 * kPi * fc / kSR + to * 2 * kPi * fmHz / kSR + to / N + 1e-5;
            REQUIRE(maxAbsStep(y, 1, static_cast<int>(y.size())) <= allow);
        }
    }
    SECTION("modulation index removed")
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 50.0f);
        fm.setRatio(0, 10.0f);
        fm.setModulation(1, 0, 3.0f);
        fm.noteOn(1.0f);
        auto y = render(fm, 960 * 2 + 240);
        fm.setModulation(1, 0, 0.0f);
        const auto after = render(fm, 2 * N);
        y.insert(y.end(), after.begin(), after.end());
        const double allow = 2 * kPi * fc / kSR + 3.0 * 2 * kPi * fmHz / kSR + 3.0 / N + 1e-5;
        REQUIRE(maxAbsStep(y, 1, static_cast<int>(y.size())) <= allow);
    }
    SECTION("self-feedback switched on")
    {
        // θ = 2π·φ + β·ȳ with ȳ the two-sample mean: |Δy| ≤ 2π·f/sr +
        // β·s + Δβ/N where s is the largest step of y itself → s ≤
        // (2π·f/sr + Δβ/N)/(1 − β) for β < 1.  β 0 → 0.5 at 200 Hz: 0.0544.
        // A hard switch where y ≈ 1 would step θ by 0.5 (output ≈ 0.48).
        const double f = 200.0, beta = 0.5;
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, static_cast<float>(f));
        fm.noteOn(1.0f);
        auto y = render(fm, 60); // 200 Hz peak at n = 60
        fm.setModulation(0, 0, static_cast<float>(beta));
        const auto after = render(fm, 2 * N);
        y.insert(y.end(), after.begin(), after.end());
        const double allow = (2 * kPi * f / kSR + beta / N) / (1.0 - beta) + 1e-5;
        REQUIRE(maxAbsStep(y, 1, static_cast<int>(y.size())) <= allow);
    }
    SECTION("a second carrier faded in and out")
    {
        // out = Σ w_i·y_i, w_i = o_i / max(1, Σo).  |Δout| ≤ max_i |Δy_i| +
        // Σ_i |Δw_i|, and moving one o_j by δ moves Σ|w_i| by ≤ 2δ (∂w_j/∂o_j
        // ≤ 1/S, Σ_{i≠j}|∂w_i/∂o_j| ≤ 1/S).  Carriers 500 Hz and 750 Hz:
        // allowance 2π·750/sr + 2/N = 0.1023.  A hard switch of the second
        // carrier at its peak would step by ≈ 0.5.
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 500.0f);
        fm.setRatio(1, 1.5f);
        fm.noteOn(1.0f);
        auto y = render(fm, 16); // 750 Hz peak at n = 16
        fm.setOutput(1, 1.0f);
        auto more = render(fm, 2 * N + 16);
        y.insert(y.end(), more.begin(), more.end());
        fm.setOutput(1, 0.0f);
        more = render(fm, 2 * N);
        y.insert(y.end(), more.begin(), more.end());
        const double allow = 2 * kPi * 750.0 / kSR + 2.0 / N + 1e-5;
        REQUIRE(maxAbsStep(y, 1, static_cast<int>(y.size())) <= allow);
    }
    SECTION("operator level dropped to 0")
    {
        // y = sin·level: |Δy| ≤ 2π·f/sr + Δlevel/N = 0.0654 + 1/480.
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 500.0f);
        fm.noteOn(1.0f);
        auto y = render(fm, 24); // peak
        fm.setLevel(0, 0.0f);
        const auto after = render(fm, 2 * N);
        y.insert(y.end(), after.begin(), after.end());
        REQUIRE(maxAbsStep(y, 1, static_cast<int>(y.size())) <= 2 * kPi * 500.0 / kSR + 1.0 / N + 1e-5);
        REQUIRE(std::fabs(y.back()) == 0.0f);
    }
}

TEST_CASE("MatrixFM: values set while idle apply at once", "[matrixfm][glide]")
{
    // No glide on a silent voice: the first sample of the note already uses
    // the new index (as in the evaluation-order test's sample-exact model: at
    // n = 1 the output is sin(wc + I·y1[0]) with y1[0] = 0, at n = 2 it is
    // sin(2wc + I·sin(wm))).  Compare with a voice built directly at I = 2.
    MatrixFM a, b;
    for (MatrixFM* fm : { &a, &b })
    {
        fm->prepare(kSR);
        neutral(*fm, 250.0f);
        fm->setRatio(0, 4.0f);
    }
    a.setModulation(1, 0, 5.0f);
    a.setModulation(1, 0, 2.0f);
    b.setModulation(1, 0, 2.0f);
    a.noteOn(1.0f);
    b.noteOn(1.0f);
    for (int i = 0; i < 500; ++i) REQUIRE(a.process() == b.process());
}

// ---------------------------------------------------------------------------
// setFrequency every sample (pitch drop)
// ---------------------------------------------------------------------------

TEST_CASE("MatrixFM: per-sample setFrequency keeps the phase continuous", "[matrixfm]")
{
    // Kick-style drop 400 → 50 Hz, exponential over 50 ms, set every sample.
    // Model: y[n] = sin(2π·Σ_{k<n} f[k]/sr) (phase advances after each
    // sample).  The model accumulates f/sr in double exactly as the voice
    // does, so only the float argument differs: kOpErr → 1e-5 (3.8×
    // margin).  And no step beyond a sine's slope at the highest
    // frequency: 2π·400/sr + 1e-5.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 400.0f);
    fm.noteOn(1.0f);
    double phase = 0.0;
    std::vector<float> y;
    for (int n = 0; n < 2400; ++n)
    {
        const float f = 400.0f * std::pow(50.0f / 400.0f, n / 2400.0f);
        fm.setFrequency(f);
        const float s = fm.process();
        REQUIRE_THAT(s, WithinAbs(std::sin(2.0 * kPi * phase), 1e-5));
        phase += static_cast<double>(f) / kSR;
        y.push_back(s);
    }
    REQUIRE(maxAbsStep(y, 1, static_cast<int>(y.size())) <= 2 * kPi * 400.0 / kSR + 1e-5);
}

// ---------------------------------------------------------------------------
// Note starts: phase reset, choke
// ---------------------------------------------------------------------------

TEST_CASE("MatrixFM: with phase reset every hit is identical", "[matrixfm][notes]")
{
    // Same parameters + phases, feedback history, envelopes and glides all
    // restarted → the same sample sequence, bit for bit.  The hit after a
    // sounding note starts kChokeSeconds·sr samples after noteOn.
    const int choke = static_cast<int>(std::lround(MatrixFM::kChokeSeconds * kSR));
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 180.0f);
    fm.setRatio(1, 2.7f);
    fm.setModulation(1, 0, 3.0f);
    fm.setModulation(1, 1, 1.0f);
    fm.setDecay(1, 0.08f);
    fm.setSustain(1, 0.0f);
    REQUIRE(choke == 48);

    fm.noteOn(1.0f);
    const auto first = render(fm, 2000);
    fm.noteOn(1.0f); // still sounding → choke, then restart
    render(fm, choke);
    const auto second = render(fm, 2000);
    fm.noteOff();
    render(fm, static_cast<int>(kSR)); // to idle
    REQUIRE_FALSE(fm.isActive());
    fm.noteOn(1.0f); // from idle → immediate
    const auto third = render(fm, 2000);
    for (int i = 0; i < 2000; ++i)
    {
        REQUIRE(second[static_cast<size_t>(i)] == first[static_cast<size_t>(i)]);
        REQUIRE(third[static_cast<size_t>(i)] == first[static_cast<size_t>(i)]);
    }
}

TEST_CASE("MatrixFM: without phase reset operators keep running", "[matrixfm][notes]")
{
    // 1 kHz carrier (48-sample period), retriggered after 1000 samples; the
    // restart comes 48 samples later, so the second note starts 1048 samples
    // = 21.83 periods into the phase: second[i] − first[i] is a sine of
    // amplitude 2·|sin(π·0.833)| = 1.0.  Require > 0.5 (far above rounding)
    // somewhere in the first 100 samples; with phase reset it would be 0.
    const int C = static_cast<int>(std::lround(MatrixFM::kChokeSeconds * kSR));
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 1000.0f);
    fm.setPhaseReset(false);
    fm.noteOn(1.0f);
    const auto first = render(fm, 1000);
    fm.noteOn(1.0f);
    render(fm, C);
    const auto second = render(fm, 100);
    float maxDiff = 0.0f;
    for (int i = 0; i < 100; ++i)
        maxDiff = std::max(maxDiff, std::fabs(second[static_cast<size_t>(i)] - first[static_cast<size_t>(i)]));
    REQUIRE(maxDiff > 0.5f);
}

TEST_CASE("MatrixFM: retriggering a sounding voice fades out without a click", "[matrixfm][notes]")
{
    // Half-cosine fade g(p) = (1 + cos(π·(p + 1)/C))/2 over C = 48 samples:
    // |Δg| ≤ π/(2C) = 0.0327.  |Δ(g·y)| ≤ |Δg| + |Δy| ≤ π/(2C) + 2π·f/sr.
    // The last faded sample is 0, the next is the new note's first sample
    // (phase 0 → sin(0) = 0 with no modulation).  A hard restart at a
    // 1 kHz peak would step by 1.
    const int C = static_cast<int>(std::lround(MatrixFM::kChokeSeconds * kSR));
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 1000.0f);
    fm.noteOn(1.0f);
    auto y = render(fm, 48 * 10 + 12); // at a peak
    fm.noteOn(1.0f);
    const auto after = render(fm, 2 * C);
    y.insert(y.end(), after.begin(), after.end());
    REQUIRE(maxAbsStep(y, 1, static_cast<int>(y.size())) <= kPi / (2 * C) + 2 * kPi * 1000.0 / kSR + 1e-5);
    REQUIRE(y[48 * 10 + 12 + C - 1] == 0.0f);
}

TEST_CASE("MatrixFM: noteOff during the retrigger fade releases the new note", "[matrixfm][notes]")
{
    // A gate shorter than the 1 ms fade keeps its length: after the fade the
    // note plays exactly like a fresh voice given noteOn, the same gate,
    // noteOff (bit-exact, as in the phase-reset test) — it neither vanishes
    // nor sticks.  The gate counts from the latest noteOn; a second noteOff
    // (on the fresh voice it would land in the release, changing nothing)
    // does not lengthen it.
    const int C = static_cast<int>(std::lround(MatrixFM::kChokeSeconds * kSR));
    const int gate = 10;
    const int release = static_cast<int>(0.2f * kSR); // 50 ms release → idle by ≈ 83 ms
    MatrixFM a, b;
    for (MatrixFM* fm : { &a, &b })
    {
        fm->prepare(kSR);
        neutral(*fm, 440.0f);
    }
    a.noteOn(1.0f);
    render(a, 1000);
    int intoFade = 0;
    int secondOff = 0;
    SECTION("one retrigger") {}
    SECTION("a second retrigger during the fade restarts the gate")
    {
        a.noteOn(1.0f);
        render(a, 5);
        intoFade = 5;
    }
    SECTION("a second noteOff during the fade keeps the first gate") { secondOff = 10; }
    a.noteOn(1.0f);
    render(a, gate);
    a.noteOff();
    if (secondOff > 0)
    {
        render(a, secondOff);
        a.noteOff();
    }
    render(a, C - gate - intoFade - secondOff); // the fade ends: a restarts

    b.noteOn(1.0f);
    float peak = 0.0f;
    for (int i = 0; i < gate + release; ++i)
    {
        if (i == gate) b.noteOff();
        const float vb = b.process();
        peak = std::max(peak, std::fabs(vb));
        REQUIRE(a.process() == vb);
    }
    // The note sounded: the release starts at envelope 1 and the 440 Hz sine
    // peaks 0.57 ms later, when a 50 ms release has lost ≈ 1 %.
    REQUIRE(peak > 0.5f);
    REQUIRE_FALSE(a.isActive());
}

TEST_CASE("MatrixFM: the new velocity applies after the fade", "[matrixfm][notes]")
{
    // Retrigger at velocity 0.5 (sens 1): after the C-sample fade (1 ms, so
    // C scales with the rate) the note is the same as a fresh hit at 0.5
    // (bit-exact, as in the phase-reset test).  A second noteOn during the
    // fade does not restart it; the latest velocity wins.
    float sr = kSR;
    bool twice = false;
    SECTION("48 kHz") {}
    SECTION("96 kHz") { sr = 96000.0f; }
    SECTION("two retriggers during one fade") { twice = true; }
    const int C = static_cast<int>(std::lround(MatrixFM::kChokeSeconds * sr));
    MatrixFM a, b;
    for (MatrixFM* fm : { &a, &b })
    {
        fm->prepare(sr);
        neutral(*fm, 440.0f);
        fm->setVelocitySensitivity(0, 1.0f);
    }
    a.noteOn(1.0f);
    render(a, 700);
    if (twice)
    {
        a.noteOn(0.2f);
        render(a, 5);
    }
    a.noteOn(0.5f);
    render(a, C - (twice ? 5 : 0));
    b.noteOn(0.5f);
    for (int i = 0; i < 1000; ++i) REQUIRE(a.process() == b.process());
}

TEST_CASE("MatrixFM: at 2× the retrigger fade is 1 ms and the new hit matches a fresh one", "[matrixfm][notes][oversampling]")
{
    // At 2× the fade runs 1 ms at 2·sr = 96 internal samples = 48 output
    // samples, so the restart lands on an output boundary.  The decimator
    // still holds the end of the fade (header: the 2× overlap): output n
    // reads 2× samples 2n + 1 − 46 … 2n + 1 of the new note, all of them
    // the new note's once 2n − 45 ≥ 0, i.e. from n = 23.  From there the
    // retriggered voice equals a fresh hit from silence bit-exactly (same
    // inputs, same fixed summation order).  A fade of the wrong length
    // would misalign the two by whole samples and fail at once.
    const int C = static_cast<int>(std::lround(MatrixFM::kChokeSeconds * kSR));
    MatrixFM a, b;
    for (MatrixFM* fm : { &a, &b })
    {
        fm->prepare(kSR);
        neutral(*fm, 440.0f);
        fm->setModulation(1, 0, 2.0f);
        fm->setOversampling(true);
    }
    a.noteOn(1.0f);
    render(a, 700);
    a.noteOn(1.0f);
    render(a, C);
    b.noteOn(1.0f);
    for (int n = 0; n < 2000; ++n)
    {
        const float va = a.process();
        const float vb = b.process();
        if (n >= 23) REQUIRE(va == vb);
    }
}

TEST_CASE("MatrixFM: isRestarting is true only while a retrigger fade runs", "[matrixfm][notes]")
{
    // The fade is C = round(kChokeSeconds · rate) internal samples and the
    // restart runs on its last one.  1×: C = 48 at 48 kHz, so true after
    // process calls 1 … 47 and false after the 48th.  2×: 1 ms at 2·sr is
    // 96 internal samples, two per process call, so the restart lands on
    // the second half of the same 48th call.  (Here a 2× fade one internal
    // sample short would also end on call 48; its exact length is pinned by
    // the bit-exact 2× fade test above.)  A second noteOn during the fade
    // does not lengthen it (header: Notes), so it ends on the same call.
    // An oversampling switch requested during the fade waits for silence
    // (header: setOversampling), so the 1× fade still ends on call 48 and
    // 1× stays in effect.  A noteOn on a silent voice starts at once: never
    // true.
    bool twice = false;
    bool oversampled = false;
    bool switchMid = false;
    SECTION("1×") {}
    SECTION("2×") { oversampled = true; }
    SECTION("a second noteOn during the fade") { twice = true; }
    SECTION("an oversampling switch during the fade") { switchMid = true; }
    const int C = static_cast<int>(std::lround(MatrixFM::kChokeSeconds * kSR));
    REQUIRE(C == 48);
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 440.0f);
    fm.setOversampling(oversampled);
    REQUIRE_FALSE(fm.isRestarting());

    fm.noteOn(1.0f); // silent → starts at once
    REQUIRE_FALSE(fm.isRestarting());
    REQUIRE(fm.getLatencySamples() == (oversampled ? MatrixFM::kOversampledLatency : 0));
    render(fm, 1000);
    REQUIRE_FALSE(fm.isRestarting());

    fm.noteOn(1.0f); // sounding → fade
    REQUIRE(fm.isRestarting());
    if (switchMid) fm.setOversampling(true);
    for (int i = 1; i <= C; ++i)
    {
        fm.process();
        if (twice && i == 10) fm.noteOn(0.5f);
        if (i < C)
            REQUIRE(fm.isRestarting());
        else
            REQUIRE_FALSE(fm.isRestarting());
    }
    REQUIRE(fm.isActive());
    REQUIRE(fm.getLatencySamples() == (oversampled ? MatrixFM::kOversampledLatency : 0));

    // reset() abandons a fade.
    fm.noteOn(1.0f);
    REQUIRE(fm.isRestarting());
    fm.reset();
    REQUIRE_FALSE(fm.isRestarting());
}

TEST_CASE("MatrixFM: a noteOn during the 2× ring-out is not a restart", "[matrixfm][notes][oversampling]")
{
    // At 2× the call on which the note ends sets 23 ring-out samples
    // ((47 − 1)/2, header: isActive), so isActive() turns false 23 calls
    // after the note ended.  A twin measures that call k; 10 calls before
    // it the voice is inside the ring-out (note ended, isActive() true).
    // A noteOn there starts at once (header: Notes), so isRestarting() is
    // false — a noteOn on a sounding voice would make it true.
    MatrixFM a, twin;
    for (MatrixFM* fm : { &a, &twin })
    {
        fm->prepare(kSR);
        neutral(*fm, 440.0f);
        fm->setOversampling(true);
        fm->noteOn(1.0f);
        render(*fm, 1000);
        fm->noteOff();
    }
    int k = 0;
    while (twin.isActive())
    {
        twin.process();
        ++k;
    }
    // The note ends on call k − 23, which must come after noteOff (call 1 or
    // later) for call k − 10 to be inside the ring-out: k > 23.  The 50 ms
    // release alone takes 2400 calls.
    REQUIRE(k > 23);
    render(a, k - 10);
    REQUIRE(a.isActive());
    a.noteOn(1.0f);
    REQUIRE_FALSE(a.isRestarting());
    a.process();
    REQUIRE_FALSE(a.isRestarting());
}

TEST_CASE("MatrixFM: a change set once isRestarting is false glides from the note start", "[matrixfm][notes][glide]")
{
    // A retrigger whose new note should start at level 0.25 and glide to 1
    // over the glide time: 0.25 is set during the fade (taken by the
    // restart as the start value), 1 once isRestarting() is false.  From
    // the restart on the voice is then the same as a fresh voice that is
    // given 0.25 while idle (at once), noteOn, then 1 (a live change on a
    // sounding voice: glides) — bit-exact, as in the phase-reset test
    // (same inputs, every state restarted).  Set during the fade instead,
    // 1 is taken by the restart: the same as a fresh voice started at 1.
    // At 2× the decimator holds the faded tail for the first 23 outputs
    // (see the 2× fade test), so the comparison starts at n = 23.  The
    // 0.25 → 1 glide spans 0.05 s = 2400 samples (4800 at 2×), so the two
    // references differ over the 3000 samples compared.
    bool oversampled = false;
    bool duringFade = false;
    SECTION("1×") {}
    SECTION("2×") { oversampled = true; }
    SECTION("set during the fade: taken at the restart") { duringFade = true; }
    MatrixFM a, glided, atOnce;
    for (MatrixFM* fm : { &a, &glided, &atOnce })
    {
        fm->prepare(kSR);
        neutral(*fm, 1000.0f);
        fm->setGlideTime(0.05f);
        fm->setOversampling(oversampled);
    }
    a.noteOn(1.0f);
    render(a, 1000);
    a.noteOn(1.0f);
    a.setLevel(0, 0.25f);
    if (duringFade) a.setLevel(0, 1.0f);
    while (a.isRestarting()) a.process();
    if (!duringFade) a.setLevel(0, 1.0f);

    glided.setLevel(0, 0.25f);
    glided.noteOn(1.0f);
    glided.setLevel(0, 1.0f);
    atOnce.noteOn(1.0f);

    const int n = 3000;
    const auto ya = render(a, n), yg = render(glided, n), y1 = render(atOnce, n);
    const auto& expected = duringFade ? y1 : yg;
    const int from = oversampled ? 23 : 0;
    REQUIRE(yg != y1);
    for (int i = from; i < n; ++i) REQUIRE(ya[static_cast<size_t>(i)] == expected[static_cast<size_t>(i)]);
}

// ---------------------------------------------------------------------------
// Output range, clamping
// ---------------------------------------------------------------------------

// 300 random patches (deterministic LCG), each with live rewiring and a
// retrigger, 0.2 s each.  Bound: kOutBound (header contract).
template <class FM>
static void checkRandomWirings()
{
    constexpr int kN = FM::kNumOperators;
    uint32_t s = 12345u;
    auto rnd = [&s] { s = s * 1664525u + 1013904223u; return (s >> 8) / 16777216.0f; };
    for (int patch = 0; patch < 300; ++patch)
    {
        FM fm;
        fm.prepare(kSR);
        fm.setFrequency(20.0f + 2000.0f * rnd());
        fm.setPhaseReset(rnd() < 0.5f);
        for (int a = 0; a < kN; ++a)
        {
            fm.setRatio(a, 0.5f + 8.0f * rnd());
            fm.setDetune(a, 200.0f * rnd() - 100.0f);
            fm.setLevel(a, rnd());
            fm.setOutput(a, rnd() < 0.5f ? 0.0f : rnd());
            fm.setAttack(a, 0.01f * rnd());
            fm.setDecay(a, 0.3f * rnd());
            fm.setSustain(a, rnd());
            fm.setVelocitySensitivity(a, rnd());
            for (int b = 0; b < kN; ++b)
                fm.setModulation(a, b, rnd() < 0.5f ? 0.0f : FM::kMaxModIndex * rnd());
        }
        fm.noteOn(rnd());
        REQUIRE(allFiniteAndBounded(render(fm, 4800), kOutBound));
        for (int a = 0; a < kN; ++a)
        {
            fm.setOutput(a, rnd());
            fm.setModulation(a, (a + 1) % kN, FM::kMaxModIndex * rnd());
        }
        fm.noteOn(rnd());
        REQUIRE(allFiniteAndBounded(render(fm, 4800), kOutBound));
    }
}

TEST_CASE("MatrixFM: random wirings never leave ±1", "[matrixfm][range]")
{
    checkRandomWirings<MatrixFM>();
}

TEST_CASE("MatrixFM: setters clamp", "[matrixfm][clamp]")
{
    MatrixFM fm;
    fm.prepare(kSR);

    fm.setFrequency(1.0e6f);
    REQUIRE(fm.getFrequency() == 0.45f * kSR);
    fm.setFrequency(-5.0f);
    REQUIRE(fm.getFrequency() == 0.0f);

    fm.setModulation(1, 0, 100.0f);
    REQUIRE(fm.getModulation(1, 0) == MatrixFM::kMaxModIndex);
    fm.setModulation(1, 0, -3.0f);
    REQUIRE(fm.getModulation(1, 0) == 0.0f);
    fm.setOutput(2, 7.0f);
    REQUIRE(fm.getOutput(2) == 1.0f);
    fm.setOutput(2, -1.0f);
    REQUIRE(fm.getOutput(2) == 0.0f);

    // Out-of-range indices are ignored and read as 0.
    fm.setModulation(-1, 0, 1.0f);
    fm.setModulation(0, kN, 1.0f);
    fm.setOutput(kN, 1.0f);
    fm.setRatio(-1, 2.0f);
    fm.setLevel(kN, 0.5f);
    fm.setAttack(kN, 1.0f);
    fm.setVelocitySensitivity(-1, 0.0f);
    REQUIRE(fm.getModulation(-1, 0) == 0.0f);
    REQUIRE(fm.getOutput(kN) == 0.0f);

    // ... and change nothing: a voice given every out-of-range call plays
    // bit-identically to an untouched one, through a noteOff.
    MatrixFM a, b;
    for (MatrixFM* v : { &a, &b })
    {
        v->prepare(kSR);
        neutral(*v, 220.0f);
        v->setModulation(1, 0, 2.0f);
        v->setOutput(1, 0.5f);
    }
    for (int op : { -1, kN })
    {
        a.setModulation(op, 0, 1.0f);
        a.setModulation(0, op, 1.0f);
        a.setOutput(op, 1.0f);
        a.setRatio(op, 3.0f);
        a.setDetune(op, 50.0f);
        a.setLevel(op, 0.2f);
        a.setAttack(op, 0.5f);
        a.setDecay(op, 0.001f);
        a.setSustain(op, 0.1f);
        a.setRelease(op, 5.0f);
        a.setVelocitySensitivity(op, 1.0f);
    }
    a.noteOn(0.7f);
    b.noteOn(0.7f);
    for (int i = 0; i < 4000; ++i)
    {
        if (i == 1000) { a.noteOff(); b.noteOff(); }
        REQUIRE(a.process() == b.process());
    }
}

TEST_CASE("MatrixFM: clamped values sound like the clamp limit", "[matrixfm][clamp]")
{
    // A clamped setter must give exactly the output of the limit value.
    auto pair = [](auto&& configureA, auto&& configureB) {
        MatrixFM a, b;
        for (MatrixFM* fm : { &a, &b })
        {
            fm->prepare(kSR);
            neutral(*fm, 220.0f);
            fm->setVelocitySensitivity(0, 1.0f);
        }
        configureA(a);
        configureB(b);
        for (int i = 0; i < 2000; ++i)
            if (a.process() != b.process()) return false;
        return true;
    };
    REQUIRE(pair([](MatrixFM& f) { f.setModulation(1, 0, 99.0f); f.noteOn(1.0f); },
                 [](MatrixFM& f) { f.setModulation(1, 0, MatrixFM::kMaxModIndex); f.noteOn(1.0f); }));
    REQUIRE(pair([](MatrixFM& f) { f.setRatio(0, 0.01f); f.noteOn(1.0f); },
                 [](MatrixFM& f) { f.setRatio(0, MatrixFM::kMinRatio); f.noteOn(1.0f); }));
    REQUIRE(pair([](MatrixFM& f) { f.setRatio(0, 1000.0f); f.noteOn(1.0f); },
                 [](MatrixFM& f) { f.setRatio(0, MatrixFM::kMaxRatio); f.noteOn(1.0f); }));
    REQUIRE(pair([](MatrixFM& f) { f.setDetune(0, 900.0f); f.noteOn(1.0f); },
                 [](MatrixFM& f) { f.setDetune(0, MatrixFM::kMaxDetuneCents); f.noteOn(1.0f); }));
    REQUIRE(pair([](MatrixFM& f) { f.setLevel(0, 3.0f); f.noteOn(1.0f); },
                 [](MatrixFM& f) { f.setLevel(0, 1.0f); f.noteOn(1.0f); }));
    REQUIRE(pair([](MatrixFM& f) { f.noteOn(4.0f); },
                 [](MatrixFM& f) { f.noteOn(1.0f); }));
    REQUIRE(pair([](MatrixFM& f) { f.setVelocitySensitivity(0, 9.0f); f.noteOn(0.3f); },
                 [](MatrixFM& f) { f.setVelocitySensitivity(0, 1.0f); f.noteOn(0.3f); }));
    REQUIRE(pair([](MatrixFM& f) { f.setDetune(0, -900.0f); f.noteOn(1.0f); },
                 [](MatrixFM& f) { f.setDetune(0, -MatrixFM::kMaxDetuneCents); f.noteOn(1.0f); }));
    REQUIRE(pair([](MatrixFM& f) { f.setSustain(0, 5.0f); f.setDecay(0, 0.01f); f.noteOn(1.0f); },
                 [](MatrixFM& f) { f.setSustain(0, 1.0f); f.setDecay(0, 0.01f); f.noteOn(1.0f); }));
    REQUIRE(pair([](MatrixFM& f) { f.setSustain(0, -5.0f); f.setDecay(0, 0.01f); f.noteOn(1.0f); },
                 [](MatrixFM& f) { f.setSustain(0, 0.0f); f.setDecay(0, 0.01f); f.noteOn(1.0f); }));

    // Stage times: negative → 0; beyond kMaxEnvelopeSeconds (huge or
    // infinite) → the cap.  Decay and release with sustain 0.5 and a
    // noteOff at sample 500, so each stage is heard within the 2000 compared
    // samples.  The bit-exact match shows the rate taken, even though a
    // 30 s stage has barely moved by then.
    auto stages = [](float attack, float decay, float release) {
        return [=](MatrixFM& f) {
            f.setAttack(0, attack);
            f.setDecay(0, decay);
            f.setSustain(0, 0.5f);
            f.setRelease(0, release);
            f.noteOn(1.0f);
        };
    };
    auto withOff = [](auto configure) {
        return [=](MatrixFM& f) {
            configure(f);
            for (int i = 0; i < 500; ++i) f.process();
            f.noteOff();
        };
    };
    const float maxT = MatrixFM::kMaxEnvelopeSeconds;
    const float inf = std::numeric_limits<float>::infinity();
    REQUIRE(pair(withOff(stages(-1.0f, 0.005f, -1.0f)), withOff(stages(0.0f, 0.005f, 0.0f))));
    REQUIRE(pair(stages(0.0f, -1.0f, 0.1f), stages(0.0f, 0.0f, 0.1f)));
    REQUIRE(pair(stages(1.0e30f, 0.1f, 0.1f), stages(maxT, 0.1f, 0.1f)));
    REQUIRE(pair(stages(inf, 0.1f, 0.1f), stages(maxT, 0.1f, 0.1f)));
    REQUIRE(pair(stages(0.0f, 1.0e30f, 0.1f), stages(0.0f, maxT, 0.1f)));
    REQUIRE(pair(withOff(stages(0.0f, 0.005f, inf)), withOff(stages(0.0f, 0.005f, maxT))));
    // ... and the capped release still ends: −100 dB (AdsrEnvelope's idle
    // threshold 1e-5) after 30 s · 100/60 = 50 s.  The float coefficient
    // rounds by ≤ 2^-25 against 1 − c = 6.9078/(30·48000) = 4.8e-6 (0.7 %),
    // and each level × c rounds by ≤ ½ ulp against a decrease of 40–80 ulp
    // (≤ 1.25 %): ≤ 2 % time error in all, so idle by 50 s · 1.05.
    MatrixFM held;
    held.prepare(kSR);
    neutral(held, 220.0f);
    held.setRelease(0, inf);
    held.noteOn(1.0f);
    render(held, 100);
    held.noteOff();
    for (int i = 0; i < static_cast<int>(52.5f * kSR) && held.isActive(); ++i) held.process();
    REQUIRE_FALSE(held.isActive());

    // Velocity 0 with full sensitivity, level 0, or no carrier: silence.
    for (int which = 0; which < 3; ++which)
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 220.0f);
        fm.setModulation(1, 0, 3.0f);
        if (which == 0) { fm.setVelocitySensitivity(0, 1.0f); fm.noteOn(-1.0f); }
        if (which == 1) { fm.setLevel(0, 0.0f); fm.noteOn(1.0f); }
        if (which == 2) { fm.setOutput(0, 0.0f); fm.noteOn(1.0f); }
        for (float v : render(fm, 1000)) REQUIRE(v == 0.0f);
    }
}

// ---------------------------------------------------------------------------
// Extremes, long run
// ---------------------------------------------------------------------------

TEST_CASE("MatrixFM: extreme parameter combinations stay finite and bounded", "[matrixfm][range]")
{
    SECTION("everything at maximum: index, ratio, detune, frequency")
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 1.0e9f);
        for (int s = 0; s < kN; ++s)
        {
            fm.setRatio(s, 1.0e9f);
            fm.setDetune(s, 1.0e9f);
            fm.setOutput(s, 1.0f);
            for (int d = 0; d < kN; ++d) fm.setModulation(s, d, 1.0e9f);
        }
        fm.noteOn(1.0f);
        REQUIRE(allFiniteAndBounded(render(fm, 48000), kOutBound));
    }
    SECTION("0 Hz base with maximum feedback and loops")
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 0.0f);
        for (int s = 0; s < kN; ++s)
            for (int d = 0; d < kN; ++d) fm.setModulation(s, d, MatrixFM::kMaxModIndex);
        fm.noteOn(1.0f);
        REQUIRE(allFiniteAndBounded(render(fm, 48000), kOutBound));
    }
    SECTION("per-sample pitch sweep × maximum wiring × 10 ms retriggers, no phase reset")
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 100.0f);
        fm.setPhaseReset(false);
        for (int s = 0; s < kN; ++s)
        {
            fm.setRatio(s, MatrixFM::kMaxRatio / (s + 1));
            fm.setOutput(s, 1.0f);
            for (int d = 0; d < kN; ++d) fm.setModulation(s, d, MatrixFM::kMaxModIndex);
        }
        std::vector<float> y;
        for (int n = 0; n < 2 * 48000; ++n)
        {
            if (n % 480 == 0) fm.noteOn(1.0f);
            fm.setFrequency(20.0f + 0.45f * kSR * (n % 4800) / 4800.0f);
            y.push_back(fm.process());
        }
        REQUIRE(allFiniteAndBounded(y, kOutBound));
    }
}

TEST_CASE("MatrixFM: 10 s of a modulated patch is stable and does not drift", "[matrixfm][range]")
{
    // Carrier 0 at 300 Hz, modulator 1 at 300 Hz (I = 2), a 3 → 1 chain and
    // feedback on 3: periodic at 300 Hz.  The partials in the last second
    // equal the first second's: the double phase accumulators drift apart by
    // ≤ 2^-53 cycle per sample (≈ 5e-11 cycle over 10 s), so the operators'
    // relative phases — and with them the timbre — hold (kSpecTol).
    // (float32 accumulators drift ≈ sr·2^-24 Hz apart and moved these
    // partials by 4e-3 here.)
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 300.0f);
    fm.setModulation(1, 0, 2.0f);
    fm.setModulation(3, 1, 1.0f);
    fm.setModulation(3, 3, 0.6f);
    fm.setRatio(3, 2.0f);
    fm.noteOn(1.0f);
    const auto y = render(fm, 10 * static_cast<int>(kSR));
    REQUIRE(allFiniteAndBounded(y, kOutBound));
    for (double h : { 300.0, 600.0, 900.0 })
        REQUIRE_THAT(binAmp(y, 9 * 48000, 48000, h), WithinAbs(binAmp(y, 48000, 48000, h), kSpecTol));
}

// ---------------------------------------------------------------------------
// Aliasing (1×) and 2× oversampling
// ---------------------------------------------------------------------------

#include "AliasMetric.h"
#include <complex>

namespace {

double fold(double f, double rate)
{
    const double g = std::fmod(std::fabs(f), rate);
    return g > rate / 2 ? rate - g : g;
}

/// |H(f)|² of the 47-tap halfband at the 2× rate.
double halfbandPower(double f, double rate2x)
{
    const auto& h = ideath::detail::Halfband2x::taps();
    std::complex<double> s = 0.0;
    for (size_t j = 0; j < h.size(); ++j)
        s += static_cast<double>(h[j]) * std::polar(1.0, -2.0 * kPi * f / rate2x * static_cast<double>(j));
    return std::norm(s);
}

/// Alias/harmonic energy ratio (dB) that ideally sampled FM must have:
/// every line fc + n·fm carries J_n(I)², lines above Nyquist fold (at 2×:
/// fold at 2·sr, weighted by the halfband's |H|², then fold at sr), and
/// lines are classed with AliasMetric's own rule (within ±6 bins of a
/// harmonic k·f0 below sr/2 → harmonic).  Valid when no two lines land on
/// the same frequency (powers add only for distinct lines).
double predictedAliasDb(double fc, double fmHz, double I, double f0, bool twoX)
{
    const double bin = kSR / alias_metric::kFftSize;
    double harmonic = 0.0, alias = 0.0;
    for (int n = -600; n <= 600; ++n)
    {
        double p = besselJ(std::abs(n), I);
        p *= p;
        const double f = fc + n * fmHz;
        double g = fold(f, kSR);
        if (twoX)
        {
            const double g2 = fold(f, 2.0 * kSR);
            p *= halfbandPower(g2, 2.0 * kSR);
            g = fold(g2, kSR);
        }
        if (g < 20.0) continue;
        const double k = std::round(g / f0);
        const bool isHarmonic = k >= 1.0 && k * f0 < 0.5 * kSR && std::fabs(g - k * f0) <= 6.0 * bin;
        (isHarmonic ? harmonic : alias) += p;
    }
    return 10.0 * std::log10(alias / harmonic);
}

std::vector<float> renderSteady(float f, float ratio, float index, bool twoX)
{
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, f);
    fm.setOversampling(twoX);
    fm.setRatio(1, ratio);
    fm.setModulation(1, 0, index);
    fm.noteOn(1.0f);
    return render(fm, alias_metric::kSkip + alias_metric::kFftSize);
}

struct AliasCase { float f; float index; };

// Carrier : modulator 1 : 3.5 (a metallic drum ratio): lines at
// f·(1 + 3.5n) never coincide (1 + 3.5n = ±(1 + 3.5m) only for n = m), and
// they all sit on the grid of f/2.  Cases span alias from −60 dB to above
// the harmonic energy; each predicted level is ≥ −60 dB, 30 dB above
// AliasMetric's floor (Blackman-Harris side lobes −92 dB), so the floor
// moves a measurement by ≤ 10·log10(1 + 10^-3) = 0.004 dB.  Float rounding
// ((1 + I)·kOpErr ≤ 3.5e-5 at I = 4π, −89 dB re the tone, 29 dB under the
// −60 dB case) adds ≤ 0.005 dB.  ±0.1 dB is ≈ 10× that
// residue: the measurement must be the ideal sampled FM, no more alias and
// no less.
const AliasCase kAliasCases[] = { { 1760.0f, 2.0f }, { 1760.0f, 4.0f }, { 1760.0f, 8.0f },
                                  { 440.0f, MatrixFM::kMaxModIndex } };

} // namespace

TEST_CASE("MatrixFM: at 1× the alias is exactly the Bessel energy above Nyquist", "[matrixfm][alias]")
{
    // Records the behaviour: no anti-aliasing at 1×, and nothing added
    // beyond sampling — the folded sidebands J_n(I)² of the lines above
    // sr/2 (up to +2.8 dB alias/harmonic at 1760 Hz, I = 8).
    for (const auto& c : kAliasCases)
    {
        const auto y = renderSteady(c.f, 3.5f, c.index, false);
        INFO("f " << c.f << " I " << c.index);
        REQUIRE_THAT(alias_metric::aliasDb(y, c.f / 2, kSR),
                     WithinAbs(predictedAliasDb(c.f, 3.5 * c.f, c.index, c.f / 2, false), 0.1));
    }
}

TEST_CASE("MatrixFM: at 2× the alias is what the halfband lets through", "[matrixfm][alias][oversampling]")
{
    // Same prediction with the operators run at 2·sr and the halfband's
    // |H|² applied (taps from Antialiasing.h).  The prediction itself puts
    // 2× at 9–34 dB below 1× for these cases.
    for (const auto& c : kAliasCases)
    {
        const auto y = renderSteady(c.f, 3.5f, c.index, true);
        const double predicted2x = predictedAliasDb(c.f, 3.5 * c.f, c.index, c.f / 2, true);
        INFO("f " << c.f << " I " << c.index);
        REQUIRE_THAT(alias_metric::aliasDb(y, c.f / 2, kSR), WithinAbs(predicted2x, 0.1));
        REQUIRE(predicted2x < predictedAliasDb(c.f, 3.5 * c.f, c.index, c.f / 2, false) - 9.0);
    }
}

TEST_CASE("MatrixFM: 2× output is the 1× signal through the halfband, 11 samples late", "[matrixfm][oversampling]")
{
    // Decimation keeps the odd 2× sample: the 47-tap linear-phase filter
    // (centre 23 at 2×) aligns output n with the 2× sample 2n + 1 − 23 =
    // 2(n − 11), i.e. base time n − 11.  A lone 1 kHz carrier must read
    // |H(1 kHz)|·sin(2π·f·(n − 11)/sr).  Error: kOpErr through the filter's
    // L1 norm (1.59) plus 47 float multiply-adds (≤ 47·2^-24 = 2.8e-6):
    // 7e-6 → 2e-5.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 1000.0f);
    fm.setOversampling(true);
    REQUIRE(fm.getOversampling());
    REQUIRE(fm.getLatencySamples() == 11);
    fm.noteOn(1.0f);
    const double gain = std::sqrt(halfbandPower(1000.0, 2.0 * kSR));
    for (int n = 0; n < 4800; ++n)
    {
        const float y = fm.process();
        if (n < 47) continue; // filter filling with the note's start
        REQUIRE_THAT(y, WithinAbs(gain * std::sin(2.0 * kPi * 1000.0 * (n - 11) / kSR), 2e-5));
    }

    MatrixFM plain;
    REQUIRE_FALSE(plain.getOversampling());
    REQUIRE(plain.getLatencySamples() == 0);
}

TEST_CASE("MatrixFM: 2× keeps times in seconds and the 2× bound", "[matrixfm][oversampling]")
{
    // Envelope, glide and fade lengths are in seconds, so at 2× they span
    // twice the internal samples: a 10 ms attack still takes 10 ms, not 5
    // (or 20).  The linear attack at 2·sr is (k + 1)/960 at 2× sample k;
    // output n reads 2× samples up to k = 2n + 1, so |y[n]| ≤ Σ|h| ·
    // (2n + 2)/960 = l1·(n + 1)/480 (+ 1e-5 rounding, kOpErr through l1).
    // Below 251 that is < 0.84, while a 5 ms attack would put a full-scale
    // 1 kHz sine there.  After the attack (n ≥ 480 + 11) one 1 kHz period
    // must peak at the filter gain |H(1 kHz)| × cos(π·1000/48000) (largest
    // miss of a sampled peak) − 1e-5: a 20 ms attack would still be at 0.5.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 1000.0f);
    fm.setOversampling(true);
    fm.setAttack(0, 0.010f);
    fm.noteOn(1.0f);
    const auto y = render(fm, 11 + 480 + 48);
    float l1 = 0.0f;
    for (float h : ideath::detail::Halfband2x::taps()) l1 += std::fabs(h);
    for (int n = 0; n < 251; ++n)
        REQUIRE(std::fabs(y[static_cast<size_t>(n)]) <= l1 * static_cast<float>(n + 1) / 480.0f + 1e-5f);
    float peak = 0.0f;
    for (int n = 11 + 480; n < 11 + 480 + 48; ++n) peak = std::max(peak, std::fabs(y[static_cast<size_t>(n)]));
    REQUIRE(peak >= std::sqrt(halfbandPower(1000.0, 2.0 * kSR)) * std::cos(kPi * 1000.0 / kSR) - 1e-5);

    // Output bound at 2×: the downsampler's L1 norm on a ±1 2× signal,
    // Σ|h| = 1.59 (CLAUDE.md output table).  Random maximum wirings.
    uint32_t s = 777u;
    auto rnd = [&s] { s = s * 1664525u + 1013904223u; return (s >> 8) / 16777216.0f; };
    for (int patch = 0; patch < 50; ++patch)
    {
        MatrixFM v;
        v.prepare(kSR);
        v.setOversampling(true);
        v.setFrequency(20.0f + 4000.0f * rnd());
        for (int a = 0; a < kN; ++a)
        {
            v.setRatio(a, 0.5f + 16.0f * rnd());
            v.setOutput(a, rnd());
            for (int b = 0; b < kN; ++b) v.setModulation(a, b, MatrixFM::kMaxModIndex * rnd());
        }
        v.noteOn(1.0f);
        REQUIRE(allFiniteAndBounded(render(v, 4800), l1 + 1e-5f));
    }
}

TEST_CASE("MatrixFM: 2× keeps times in seconds at the highest rate", "[matrixfm][oversampling]")
{
    // At 768 kHz the envelopes run at 2 × 768 kHz, the top of the span
    // prepare() accepts; clamped to 768 kHz they would run twice as fast.
    // As at 48 kHz above: the linear 10 ms attack is (k + 1)/15360 at 2×
    // sample k, output n reads k ≤ 2n + 1, so |y[n]| ≤ l1·(n + 1)/7680
    // (+ 1e-5 rounding).  Up to n = 3000 a doubled attack would put a
    // full-scale 1 kHz sine above 0.78, the bound there is ≤ 0.62.  After
    // the attack one 1 kHz period (768 samples) peaks at |H(1 kHz)| ×
    // cos(π·1000/768000) − 1e-5.
    constexpr float sr = 768000.0f;
    MatrixFM fm;
    fm.prepare(sr);
    neutral(fm, 1000.0f);
    fm.setOversampling(true);
    fm.setAttack(0, 0.010f);
    fm.noteOn(1.0f);
    const auto y = render(fm, 11 + 7680 + 768);
    float l1 = 0.0f;
    for (float h : ideath::detail::Halfband2x::taps()) l1 += std::fabs(h);
    for (int n = 0; n < 3000; ++n)
        REQUIRE(std::fabs(y[static_cast<size_t>(n)]) <= l1 * static_cast<float>(n + 1) / 7680.0f + 1e-5f);
    float peak = 0.0f;
    for (int n = 11 + 7680; n < 11 + 7680 + 768; ++n) peak = std::max(peak, std::fabs(y[static_cast<size_t>(n)]));
    REQUIRE(peak >= std::sqrt(halfbandPower(1000.0, 2.0 * sr)) * std::cos(kPi * 1000.0 / sr) - 1e-5);
}

TEST_CASE("MatrixFM: switching oversampling waits for silence", "[matrixfm][oversampling]")
{
    // Changing the rate mid-note would cut the filter and every phase step;
    // the switch is taken when the voice is idle.  While a note sounds the
    // output stays the 1× signal (sample-exact against an untouched voice);
    // after the note ends the next note plays at 2× (latency 11).
    MatrixFM a, b;
    for (MatrixFM* fm : { &a, &b })
    {
        fm->prepare(kSR);
        neutral(*fm, 440.0f);
    }
    a.noteOn(1.0f);
    b.noteOn(1.0f);
    render(a, 100);
    render(b, 100);
    a.setOversampling(true);
    REQUIRE(a.getOversampling());          // requested
    REQUIRE(a.getLatencySamples() == 0);   // not yet taken
    for (int i = 0; i < 1000; ++i) REQUIRE(a.process() == b.process());
    a.noteOff();
    render(a, static_cast<int>(0.5f * kSR));
    REQUIRE_FALSE(a.isActive());
    a.process();
    REQUIRE(a.getLatencySamples() == 11);

    // And back: a 2× note keeps sounding at 2× after setOversampling(false)
    // (bit-exact against a voice left at 2×); once silent, the next hit is
    // a 1× hit from silence, bit-exact against a voice that never left 1×.
    MatrixFM twoX, plain;
    plain.prepare(kSR);
    neutral(plain, 440.0f);
    twoX.prepare(kSR);
    neutral(twoX, 440.0f);
    twoX.setOversampling(true);
    a.noteOn(1.0f);
    twoX.noteOn(1.0f);
    render(a, 100);
    render(twoX, 100);
    a.setOversampling(false);
    REQUIRE(a.getLatencySamples() == 11);
    for (int i = 0; i < 1000; ++i) REQUIRE(a.process() == twoX.process());
    a.noteOff();
    render(a, static_cast<int>(0.5f * kSR));
    REQUIRE_FALSE(a.isActive());
    a.noteOn(1.0f);
    plain.noteOn(1.0f);
    REQUIRE(a.getLatencySamples() == 0);
    for (int i = 0; i < 1000; ++i) REQUIRE(a.process() == plain.process());
}

TEST_CASE("MatrixFM: prepare keeps the 2× mode at the new rate", "[matrixfm][oversampling]")
{
    // prepare(96 kHz) on a sounding 2× voice: silent, still 2× (latency 11),
    // and the next note runs at 2·96 kHz — a lone 1 kHz carrier reads
    // |H(1 kHz at 192 kHz)|·sin(2π·1000·(n − 11)/96000) within the 2e-5 of
    // the 48 kHz test above (same derivation).
    const float sr = 96000.0f;
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 1000.0f);
    fm.setOversampling(true);
    fm.noteOn(1.0f);
    render(fm, 100);
    fm.prepare(sr);
    REQUIRE_FALSE(fm.isActive());
    REQUIRE(fm.getLatencySamples() == 11);
    fm.noteOn(1.0f);
    const double gain = std::sqrt(halfbandPower(1000.0, 2.0 * sr));
    for (int n = 0; n < 9600; ++n)
    {
        const float y = fm.process();
        if (n < 47) continue;
        REQUIRE_THAT(y, WithinAbs(gain * std::sin(2.0 * kPi * 1000.0 * (n - 11) / sr), 2e-5));
    }
}

TEST_CASE("MatrixFM: 2× with phase reset repeats hits from silence exactly", "[matrixfm][oversampling]")
{
    // From idle the filter history is cleared with everything else, so two
    // hits from silence are bit-identical (as at 1×).
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 180.0f);
    fm.setOversampling(true);
    fm.setModulation(1, 0, 3.0f);
    fm.noteOn(1.0f);
    const auto first = render(fm, 1000);
    fm.noteOff();
    render(fm, static_cast<int>(0.5f * kSR));
    REQUIRE_FALSE(fm.isActive());
    fm.noteOn(1.0f);
    const auto second = render(fm, 1000);
    for (int i = 0; i < 1000; ++i) REQUIRE(second[static_cast<size_t>(i)] == first[static_cast<size_t>(i)]);
}

// ---------------------------------------------------------------------------
// Six operators (MatrixFM6)
// ---------------------------------------------------------------------------

TEST_CASE("MatrixFM6: with operators 4 and 5 unrouted it plays the same samples as MatrixFM", "[matrixfm][six]")
{
    // Header ("Operator count"): an unrouted operator adds 0·y = ±0 to every
    // phase sum and 0 to the output sum and weights, and x + ±0 = x in IEEE
    // arithmetic; it is not heard, so the note ends on the same sample.  The
    // two voices must therefore agree bit for bit, isActive included,
    // through feedback, a loop, two carriers, live rewiring, a retrigger
    // fade and a release, at 1× and at 2×.  Operators 4 and 5 keep the
    // default sustain 1: held but unheard, they must not hold the voice.
    bool oversample = false;
    SECTION("1×") {}
    SECTION("2×") { oversample = true; }

    MatrixFM four;
    MatrixFM6 six;
    auto both = [&](auto&& f) { f(four); f(six); };
    both([&](auto& fm) {
        fm.prepare(kSR);
        fm.setOversampling(oversample);
        fm.setFrequency(220.0f);
        const float ratio[4] = { 1.0f, 2.0f, 3.5f, 0.5f };
        for (int op = 0; op < 4; ++op)
        {
            fm.setRatio(op, ratio[op]);
            fm.setAttack(op, 0.002f * static_cast<float>(op));
            fm.setDecay(op, 0.1f + 0.1f * static_cast<float>(op));
            fm.setSustain(op, 0.25f * static_cast<float>(op));
            fm.setRelease(op, 0.1f);
        }
        fm.setDetune(2, 7.0f);
        fm.setModulation(1, 0, 3.0f);
        fm.setModulation(2, 1, 1.5f);
        fm.setModulation(0, 2, 0.8f); // loop 0 → 2 → 1 → 0
        fm.setModulation(3, 3, 1.2f);
        fm.setModulation(3, 0, 2.0f);
        fm.setOutput(3, 0.4f);
    });
    int mismatches = 0;
    auto compare = [&](int n) {
        for (int i = 0; i < n; ++i)
        {
            const float a = four.process();
            const float b = six.process();
            if (a != b || four.isActive() != six.isActive()) ++mismatches;
        }
    };
    both([](auto& fm) { fm.noteOn(0.8f); });
    compare(4800);
    both([](auto& fm) {
        fm.setModulation(2, 0, 5.0f);
        fm.setOutput(1, 0.7f);
        fm.setLevel(2, 0.3f);
    });
    compare(4800);
    both([](auto& fm) { fm.noteOn(0.6f); }); // sounding: 1 ms fade, restart
    compare(4800);
    both([](auto& fm) { fm.noteOff(); });
    // Release 0.1 s → flush at −100 dB after 167 ms (as in "noteOff releases
    // to idle"); 1 s is ample.
    compare(48000);
    REQUIRE(mismatches == 0);
    REQUIRE_FALSE(six.isActive());
}

TEST_CASE("MatrixFM6: operators 4 and 5 modulate and carry like the others", "[matrixfm][six][spectrum]")
{
    // Same check and tolerance as "modulator → carrier sidebands follow
    // J_n(I)", for every pair with operator 4 or 5 as the modulator and as
    // the carrier, in both directions (a back edge arrives one sample late,
    // a forward edge at once; the magnitudes do not depend on that delay).
    const int pairs[][2] = { { 0, 4 }, { 4, 0 }, { 0, 5 }, { 5, 0 },
                             { 4, 5 }, { 5, 4 }, { 3, 5 }, { 5, 3 } };
    for (float index : { 1.0f, 2.4048256f, 4.0f })
        for (const auto& p : pairs)
            checkBessel<MatrixFM6>(p[0], p[1], index);
}

TEST_CASE("MatrixFM6: two three-operator stacks match the evaluation-order model", "[matrixfm][six]")
{
    // Stack A 2 → 1 → 0 (back edges, each one sample late) beside stack B
    // 3 → 4 → 5 (forward edges, same sample); carriers 0 and 5 at output 1,
    // so out = (y0 + y5) / 2 (normalised by Σ output = 2).  Modelled in
    // double straight from the header's phase-input formula.  Error budget:
    // kOpErr per operator plus each modulator's error × the index it
    // drives.  Stack A (I = 1.5, then 2): op 2 1, op 1 1 + 1.5 = 2.5, op 0
    // 1 + 2·2.5 = 6 (× kOpErr).  Stack B (I = 2, then 1.5): op 4 3, op 5
    // 1 + 1.5·3 = 5.5.  The mean is off by ≤ 5.75·kOpErr = 1.5e-5 (each
    // operator has one input edge, so its phase sum rounds once, inside the
    // kOpErr budget); 4e-5 keeps the ≈ 2.5× margin of the 4-operator model
    // test.
    constexpr int kOps = MatrixFM6::kNumOperators;
    const double base = 100.0;
    const double ratio[kOps] = { 1.0, 2.0, 3.0, 1.5, 3.5, 2.0 };
    double m[kOps][kOps] = {};
    m[2][1] = 1.5;
    m[1][0] = 2.0;
    m[3][4] = 2.0;
    m[4][5] = 1.5;

    MatrixFM6 fm;
    fm.prepare(kSR);
    neutral(fm, static_cast<float>(base));
    for (int op = 0; op < kOps; ++op)
    {
        fm.setRatio(op, static_cast<float>(ratio[op]));
        for (int dst = 0; dst < kOps; ++dst)
            fm.setModulation(op, dst, static_cast<float>(m[op][dst]));
    }
    fm.setOutput(5, 1.0f);
    fm.noteOn(1.0f);

    double prev[kOps] = {};
    double cur[kOps] = {};
    for (int n = 0; n < 4800; ++n)
    {
        for (int dst = 0; dst < kOps; ++dst)
        {
            double pm = 0.0;
            for (int src = 0; src < dst; ++src) pm += m[src][dst] * cur[src];
            for (int src = dst + 1; src < kOps; ++src) pm += m[src][dst] * prev[src];
            cur[dst] = std::sin(2.0 * kPi * base * ratio[dst] * n / kSR + pm);
        }
        REQUIRE_THAT(fm.process(), WithinAbs(0.5 * (cur[0] + cur[5]), 4e-5));
        std::copy(std::begin(cur), std::end(cur), std::begin(prev));
    }
}

TEST_CASE("MatrixFM6: operator 5 as the only carrier holds and ends the note", "[matrixfm][six]")
{
    // isActive follows the heard operator wherever it sits: operator 5
    // alone at output 1, modulated by 4; operators 0–4 hold sustain 1 but
    // are not heard (4 modulates a carrier that has decayed).  Decay 50 ms
    // to sustain 0 → idle by 67 ms (as in "a percussive patch goes idle
    // without noteOff"); held at sustain 1 it stays active until noteOff
    // plus the 50 ms release (−100 dB flush at 83 ms, as in "noteOff
    // releases to idle").
    MatrixFM6 fm;
    fm.prepare(kSR);
    neutral(fm, 200.0f);
    fm.setOutput(0, 0.0f);
    fm.setOutput(5, 1.0f);
    fm.setModulation(4, 5, 2.0f);
    SECTION("percussive")
    {
        fm.setSustain(5, 0.0f);
        fm.noteOn(1.0f);
        render(fm, static_cast<int>(0.2f * kSR));
        REQUIRE_FALSE(fm.isActive());
        REQUIRE(fm.process() == 0.0f);
    }
    SECTION("held")
    {
        fm.noteOn(1.0f);
        render(fm, static_cast<int>(0.2f * kSR));
        REQUIRE(fm.isActive());
        fm.noteOff();
        render(fm, static_cast<int>(0.5f * kSR));
        REQUIRE_FALSE(fm.isActive());
    }
}

TEST_CASE("MatrixFM6: detune, level and velocity sensitivity reach operators 4 and 5", "[matrixfm][six]")
{
    SECTION("ratio and detune of carrier 5")
    {
        // As "ratio and detune set the operator frequency": f = base ×
        // ratio × 2^(cents/1200), counted over exactly 1 s to ±1 cycle.
        MatrixFM6 fm;
        fm.prepare(kSR);
        neutral(fm, 1000.0f);
        fm.setOutput(0, 0.0f);
        fm.setOutput(5, 1.0f);
        fm.setRatio(5, 1.5f);
        fm.setDetune(5, -100.0f);
        fm.noteOn(1.0f);
        const auto y = render(fm, 48100);
        const double f = 1000.0 * 1.5 * std::pow(2.0, -100.0 / 1200.0);
        REQUIRE(std::abs(upCrossings(y, 100, 48000) - f) <= 1.0 + 1e-9);
    }
    SECTION("level and velocity of carrier 4")
    {
        // y = sin × env × level × (1 + sens·(vel − 1)): level 0.5, sens 0.5,
        // vel 0.5 → 0.5 × 0.75 = 0.375 (kSpecTol, as "velocity sensitivity
        // scales operator output").
        MatrixFM6 fm;
        fm.prepare(kSR);
        neutral(fm, 1000.0f);
        fm.setOutput(0, 0.0f);
        fm.setOutput(4, 1.0f);
        fm.setLevel(4, 0.5f);
        fm.setVelocitySensitivity(4, 0.5f);
        fm.noteOn(0.5f);
        const auto y = render(fm, 48000);
        REQUIRE_THAT(binAmp(y, 0, 48000, 1000.0), WithinAbs(0.375, kSpecTol));
    }
    SECTION("level and velocity of modulator 5 scale its index")
    {
        // As "modulator velocity scales the index": modulator 5 at level
        // 0.5 under vel 1, or at level 1 with sens 1 under vel 0.5, puts
        // 0.5·I on carrier 0, so the lines follow J_n(I/2) = J_n(2).
        for (bool viaVelocity : { false, true })
        {
            MatrixFM6 fm;
            fm.prepare(kSR);
            neutral(fm, 300.0f);
            fm.setRatio(0, 10.0f);
            fm.setModulation(5, 0, 4.0f);
            if (viaVelocity)
                fm.setVelocitySensitivity(5, 1.0f);
            else
                fm.setLevel(5, 0.5f);
            fm.noteOn(viaVelocity ? 0.5f : 1.0f);
            const auto y = render(fm, 6000);
            for (int n = -6; n <= 6; ++n)
                REQUIRE_THAT(binAmp(y, 480, 4800, 3000.0 + 300.0 * n),
                             WithinAbs(std::fabs(besselJ(std::abs(n), 2.0)), kSpecTol));
        }
    }
}

TEST_CASE("MatrixFM6: operators 0-5 are addressable, 6 is not; MatrixFM stops at 3", "[matrixfm][six][clamp]")
{
    MatrixFM6 six;
    six.setModulation(5, 4, 1.0f);
    six.setModulation(4, 5, 2.0f);
    six.setOutput(5, 0.5f);
    REQUIRE(six.getModulation(5, 4) == 1.0f);
    REQUIRE(six.getModulation(4, 5) == 2.0f);
    REQUIRE(six.getOutput(5) == 0.5f);
    six.setModulation(6, 0, 1.0f);
    six.setOutput(6, 1.0f);
    REQUIRE(six.getModulation(6, 0) == 0.0f);
    REQUIRE(six.getOutput(6) == 0.0f);

    MatrixFM four;
    four.setModulation(4, 0, 1.0f);
    four.setOutput(4, 1.0f);
    REQUIRE(four.getModulation(4, 0) == 0.0f);
    REQUIRE(four.getOutput(4) == 0.0f);
}

TEST_CASE("MatrixFM6: random wirings never leave ±1", "[matrixfm][six][range]")
{
    checkRandomWirings<MatrixFM6>();
}

// ---------------------------------------------------------------------------
// Glide time and pitch glides
// ---------------------------------------------------------------------------

namespace {

/// Level of carrier 0 in y relative to a voice held at level 1, sample by
/// sample, where |ref| ≥ 0.5: both voices play the same neutral patch, so
/// their sines and envelopes are the same floats and only the level
/// differs.  y = sin·((env·level)·vel) against sin·((env·1)·vel): the two
/// products round twice each, the output once more, so the ratio is the
/// level to ≤ 6·2^-24 = 3.6e-7 relative.  The glided level itself is the
/// double line target − step·left (step rounding included, ≈ 1e-16) rounded
/// once to float: ≤ 2^-24 of a value ≤ 1 = 6e-8.  Together ≤ 4.2e-7:
/// kLevelTol = 1e-5 is 24× that, and 30× below the
/// smallest one-sample step any test here checks (0.75 / 2400 = 3.1e-4),
/// so a glide landing a sample early or late fails.
constexpr double kLevelTol = 1e-5;

template <class Check>
void forEachLevel(const std::vector<float>& y, const std::vector<float>& ref, Check check)
{
    for (size_t i = 0; i < y.size(); ++i)
        if (std::fabs(ref[i]) >= 0.5f) check(static_cast<int>(i), static_cast<double>(y[i]) / ref[i]);
}

/// Frequency in Hz of the sinusoid in y over the centres [from, to): least
/// squares on y[i − 1] + y[i + 1] = 2·cos ω·y[i], exact for a constant
/// frequency at any constant amplitude.  For a moving frequency it is the
/// window's mean ω (each centre measures the increments i − 1 → i and
/// i → i + 1).  Error budget, used by every test below:
///   - rounding: each sample is within kOpErr of the exact sinusoid, which
///     moves the numerator and the denominator (2·Σy² = W over whole
///     periods) by ≤ 4·kOpErr·Σ|y| = 4·kOpErr·(2/π)·W each, so cos ω by
///     ≤ 8·(2/π)·kOpErr = 1.3e-5 and ω by ≤ 1.3e-5 / sin ω;
///   - a chirp's bias: with φ advancing by ω + α per sample, the identity
///     picks up cos ω·(α/2)·Σ sin φ cos φ / Σ sin² φ; |Σ sin 2φ| over any
///     window is ≤ 1/|sin ω| (geometric sum), so it is bounded per test.
double lsFreq(const std::vector<float>& y, int from, int to)
{
    double num = 0.0, den = 0.0;
    for (int i = from; i < to; ++i)
    {
        const double a = y[static_cast<size_t>(i - 1)], b = y[static_cast<size_t>(i)], c = y[static_cast<size_t>(i + 1)];
        num += (a + c) * b;
        den += 2.0 * b * b;
    }
    return std::acos(num / den) * kSR / (2.0 * kPi);
}

/// Sign changes in y between samples (from, to]: zero crossings.
int crossings(const std::vector<float>& y, int from, int to)
{
    int c = 0;
    for (int i = from + 1; i <= to; ++i)
        if ((y[static_cast<size_t>(i - 1)] < 0.0f) != (y[static_cast<size_t>(i)] < 0.0f)) ++c;
    return c;
}

} // namespace

TEST_CASE("MatrixFM: glide parameters default to the 10 ms glide and instant pitch", "[matrixfm][glide]")
{
    MatrixFM fm;
    REQUIRE(fm.getGlideTime() == MatrixFM::kSmoothingSeconds);
    REQUIRE(fm.getFrequencyGlideTime() == 0.0f);
    REQUIRE_FALSE(fm.getRatioGlide());

    // Clamped to [0, kMaxGlideSeconds].
    fm.setGlideTime(-1.0f);
    REQUIRE(fm.getGlideTime() == 0.0f);
    fm.setGlideTime(1000.0f);
    REQUIRE(fm.getGlideTime() == MatrixFM::kMaxGlideSeconds);
    fm.setFrequencyGlideTime(-1.0f);
    REQUIRE(fm.getFrequencyGlideTime() == 0.0f);
    fm.setFrequencyGlideTime(1000.0f);
    REQUIRE(fm.getFrequencyGlideTime() == MatrixFM::kMaxGlideSeconds);
    fm.setRatioGlide(true);
    REQUIRE(fm.getRatioGlide());
}

TEST_CASE("MatrixFM: a set glide time lands a level change after that many samples", "[matrixfm][glide]")
{
    // Level 0.25 → 1 set between samples: the glide ticks before each
    // sample, so sample j (from 0) plays 0.25 + 0.75·(j + 1)/N for
    // j + 1 < N and exactly 1 from j = N − 1 on, N = round(T·sr).
    for (float seconds : { 0.05f, 0.5f, 0.0f })
    {
        const int N = std::max(1, static_cast<int>(std::lround(seconds * kSR)));
        MatrixFM a, ref;
        for (auto* v : { &a, &ref })
        {
            v->prepare(kSR);
            neutral(*v, 1000.0f);
            v->noteOn(1.0f);
        }
        a.setLevel(0, 0.25f); // sounding: glides over the default 10 ms
        render(a, 1000);
        render(ref, 1000);
        a.setGlideTime(seconds);
        a.setLevel(0, 1.0f);
        const int n = N + 1000;
        const auto ya = render(a, n), yr = render(ref, n);
        forEachLevel(ya, yr, [&](int j, double level) {
            const double expected = j + 1 >= N ? 1.0 : 0.25 + 0.75 * (j + 1) / N;
            REQUIRE_THAT(level, WithinAbs(expected, kLevelTol));
        });
    }
}

TEST_CASE("MatrixFM: a long glide does not stall on float resolution", "[matrixfm][glide]")
{
    // Level 1 → 0.999 over 20 s: 1.04e-9 per sample, below half an ulp of
    // 1 (6e-8), so a float glide that added its step each sample would stay
    // at 1 and jump at the end.  The value read is the double line rounded
    // to float, so it moves in float steps (one every ≈ 57 samples) within
    // half a step of the line.  Half-way it is 0.9995: 5e-4 from 1, 50×
    // kLevelTol.
    const int N = static_cast<int>(std::lround(20.0f * kSR));
    MatrixFM a, ref;
    for (auto* v : { &a, &ref })
    {
        v->prepare(kSR);
        neutral(*v, 1000.0f);
        v->setRelease(0, 30.0f);
        v->noteOn(1.0f);
        render(*v, 100);
    }
    a.setGlideTime(20.0f);
    a.setLevel(0, 0.999f);
    const int half = N / 2;
    render(a, half - 100);
    render(ref, half - 100);
    const auto ya = render(a, 200), yr = render(ref, 200);
    forEachLevel(ya, yr, [&](int j, double level) {
        const int k = half - 100 + j; // samples since the call, from 0
        REQUIRE_THAT(level, WithinAbs(1.0 - 0.001 * (k + 1) / N, kLevelTol));
    });
}

TEST_CASE("MatrixFM: a new target mid-glide glides on from the current value", "[matrixfm][glide]")
{
    // 0.25 → 1 over N = 2400; after 1200 samples (level 0.625) the target
    // becomes 0.4: from there 0.625 + (0.4 − 0.625)·(k + 1)/N.  Starting
    // over from 0.25, or jumping to either target, is ≥ 0.2 away.
    const int N = 2400;
    MatrixFM a, ref;
    for (auto* v : { &a, &ref })
    {
        v->prepare(kSR);
        neutral(*v, 1000.0f);
        v->noteOn(1.0f);
    }
    a.setLevel(0, 0.25f);
    render(a, 1000);
    render(ref, 1000);
    a.setGlideTime(0.05f);
    a.setLevel(0, 1.0f);
    render(a, N / 2);
    render(ref, N / 2);
    a.setLevel(0, 0.4f);
    const auto y2 = render(a, N + 500), r2 = render(ref, N + 500);
    forEachLevel(y2, r2, [&](int k, double level) {
        const double expected = k + 1 >= N ? 0.4 : 0.625 + (0.4 - 0.625) * (k + 1) / N;
        REQUIRE_THAT(level, WithinAbs(expected, kLevelTol));
    });
}

TEST_CASE("MatrixFM: a moving glide keeps its end when the glide time changes", "[matrixfm][glide]")
{
    // Carrier level 0.25 → 1 over 2400 samples; 100 samples in, the glide
    // time drops to 10 ms and an unrouted operator's level changes (silent,
    // but it starts a 480-sample glide).  The carrier's glide still follows
    // its own 2400-sample schedule to the end.
    const int N = 2400;
    MatrixFM a, ref;
    for (auto* v : { &a, &ref })
    {
        v->prepare(kSR);
        neutral(*v, 1000.0f);
        v->noteOn(1.0f);
    }
    a.setLevel(0, 0.25f);
    render(a, 1000);
    render(ref, 1000);
    a.setGlideTime(0.05f);
    a.setLevel(0, 1.0f);
    render(a, 100);
    render(ref, 100);
    a.setGlideTime(0.01f);
    a.setLevel(2, 0.5f);
    const auto ya = render(a, N), yr = render(ref, N);
    forEachLevel(ya, yr, [&](int i, double level) {
        const int j = i + 100;
        const double expected = j + 1 >= N ? 1.0 : 0.25 + 0.75 * (j + 1) / N;
        REQUIRE_THAT(level, WithinAbs(expected, kLevelTol));
    });
}

TEST_CASE("MatrixFM: a set glide time stretches the index glide", "[matrixfm][glide]")
{
    // As "an index change glides linearly over 10 ms", over 30 ms: I[k + j]
    // = 2·(j + 1)/N, N = 1440.  Error: (1 + I)·kOpErr = 7.8e-6 for the
    // carrier, plus the glided index (double line rounded once to float:
    // 1.2e-7 for a value ≤ 2) times |y1| ≤ 1: 7.9e-6 → 2e-5 (2.5× margin).
    const int N = static_cast<int>(std::lround(0.03f * kSR));
    REQUIRE(N == 1440);
    const double wc = 2.0 * kPi * 1000.0 / kSR, wm = 2.0 * kPi * 250.0 / kSR;
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 250.0f);
    fm.setRatio(0, 4.0f);
    fm.setGlideTime(0.03f);
    fm.noteOn(1.0f);
    const int k = 500;
    for (int n = 0; n < 3000; ++n)
    {
        if (n == k) fm.setModulation(1, 0, 2.0f);
        double I = 0.0;
        if (n >= k) I = n - k + 1 >= N ? 2.0 : 2.0 * (n - k + 1) / N;
        const double ymPrev = n == 0 ? 0.0 : std::sin(wm * (n - 1));
        REQUIRE_THAT(fm.process(), WithinAbs(std::sin(wc * n + I * ymPrev), 2e-5));
    }
}

TEST_CASE("MatrixFM: a ratio glide moves at a constant rate in octaves", "[matrixfm][glide][pitch]")
{
    // Base 2 kHz, ratio 1 → 4 over T = 0.5 s (N = 24000) with ratio glides
    // on: the factor is 4^((j + 1)/N) at sample j (the glide ticks first,
    // then the sample uses the increment), so the centres from N/2 − 12 to
    // N/2 + 11 measure increments whose mean exponent is exactly ½ → 2,
    // 4 kHz.  (A glide linear in the ratio would give 2.5.)
    // Tolerance, relative (lsFreq budget): rounding ≤ 1.3e-5 / sin ω /
    // ω — 1.95e-4 at 2 kHz, 5e-5 at 4 kHz, 1.4e-5 at 8 kHz; the chirp bias
    // over 24 samples = whole periods at 2, 4 and 8 kHz is ≈ 0 (≤ 1e-7); a
    // one-sample misalignment would add 4^(1/N) − 1 = 5.8e-5.  ≤ 2.5e-4 →
    // 5e-4 (2× margin), 500× below the 25 % of a linear glide.
    const int N = 24000;
    constexpr double kTol = 5e-4;
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 2000.0f);
    fm.setGlideTime(0.5f);
    fm.setRatioGlide(true);
    fm.noteOn(1.0f);
    const auto before = render(fm, 1000);
    REQUIRE_THAT(lsFreq(before, 500, 524) / 2000.0, WithinAbs(1.0, kTol));

    SECTION("ratio")
    {
        fm.setRatio(0, 4.0f);
        const auto y = render(fm, N + 1000);
        REQUIRE_THAT(lsFreq(y, N / 2 - 12, N / 2 + 12) / 4000.0, WithinAbs(1.0, kTol));
        REQUIRE_THAT(lsFreq(y, N + 100, N + 124) / 8000.0, WithinAbs(1.0, kTol));
    }
    SECTION("detune")
    {
        // +100 cents: 50 cents half-way, 2058.8 Hz (instant would be +5.9 %
        // there).  The windows do not hold whole periods: the chirp bias is
        // (α/2)·|Σ sin φ cos φ|/Σ sin² φ ≤ (α/2)·(½/sin ω)/12 with α =
        // ω·(ln 2/12)/N = 6.5e-7, i.e. 5e-8 on cos ω, 7e-7 relative on ω.
        fm.setDetune(0, 100.0f);
        const auto y = render(fm, N + 1000);
        REQUIRE_THAT(lsFreq(y, N / 2 - 12, N / 2 + 12) / (2000.0 * std::pow(2.0, 50.0 / 1200.0)), WithinAbs(1.0, kTol));
        REQUIRE_THAT(lsFreq(y, N + 100, N + 124) / (2000.0 * std::pow(2.0, 100.0 / 1200.0)), WithinAbs(1.0, kTol));
    }
}

TEST_CASE("MatrixFM: ratio changes apply at once unless ratio glides are on", "[matrixfm][glide][pitch]")
{
    // Default: the new ratio is in effect from the next sample, exactly as
    // a voice that started with it (same factor, same increment) — the
    // phase carries on, so compare frequencies: 8 kHz at once.
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 2000.0f);
    fm.setGlideTime(0.5f); // not used by ratios with ratio glides off
    fm.noteOn(1.0f);
    render(fm, 1000);
    fm.setRatio(0, 4.0f);
    const auto y = render(fm, 100);
    REQUIRE_THAT(lsFreq(y, 2, 26) / 8000.0, WithinAbs(1.0, 5e-4)); // tolerance as the ratio-glide test
}

TEST_CASE("MatrixFM: a frequency glide crosses zero as often as its integral says", "[matrixfm][glide][pitch]")
{
    // Base 1 kHz → 8 kHz over T = 0.5 s (N = 24000), log-rate: f(t) =
    // f0·8^(t/T).  A sine crosses zero twice per cycle, so the glide holds
    // 2·∫f dt = 2·f0·T·7/ln 8 = 3366.2 crossings (linear in Hz would be
    // 4500, instant 8000).  Bound: the count is an integer within 1 of
    // twice the phase advance; the discrete increments (f at the end of
    // each sample, glide first) exceed the integral by ≈ (f1 − f0)/(2·sr)
    // cycles = 0.073, 0.146 crossings; the float target log2(8000) (½ ulp
    // of 13 = 4.8e-7 octave → 3.3e-7 relative on the increments; the glide
    // itself runs in double) adds ≤ 2·1683·3.3e-7 = 1.1e-3 → 1.15, checked
    // as ≤ 1.2.  Then 0.25 s at 8 kHz: 4000 ± 1.
    const int N = 24000;
    const double expected = 2.0 * 1000.0 * 0.5 * 7.0 / std::log(8.0);
    for (bool twoX : { false, true })
    {
        MatrixFM fm;
        fm.prepare(kSR);
        fm.setOversampling(twoX);
        neutral(fm, 1000.0f);
        fm.setFrequencyGlideTime(0.5f);
        fm.noteOn(1.0f);
        render(fm, 1000);
        fm.setFrequency(8000.0f);
        REQUIRE(fm.getFrequency() == 8000.0f);
        const auto y = render(fm, N + 12000 + 100);
        // At 2× the output is the decimator's linear-phase delay of the
        // operators: 11 samples later, the same crossings.
        const int d = fm.getLatencySamples();
        INFO("2x = " << twoX);
        REQUIRE(std::fabs(crossings(y, d, d + N) - expected) <= 1.2);
        REQUIRE(std::abs(crossings(y, d + N, d + N + 12000) - 4000) <= 1);
    }
}

TEST_CASE("MatrixFM: a new frequency target mid-glide glides on from where it is", "[matrixfm][glide][pitch]")
{
    // 1 kHz → 8 kHz over N = 24000; half-way (f_r = 1000·8^½ = 2828.4 Hz)
    // the target becomes 1.5 kHz.  The 24 centres before and after the call
    // average increments within 12 samples of it: the frequency there is
    // within 12·3/N = 1.5e-3 octave (1.04e-3 relative) of f_r on the rising
    // side, less on the falling (0.915 octave over N).  lsFreq rounding at
    // 2828 Hz (sin ω = 0.36): 1.3e-5 / 0.36 / 0.37 = 9.8e-5; chirp bias
    // (α = ω·ln 8/N = 3.2e-5, |Σ sin 2φ| ≤ 1/sin ω = 2.8 over Σ sin² ≈ 12):
    // 1.3e-5.  ≤ 1.15e-3 → 2.5e-3 (2.2× margin).  Starting over from 1 kHz
    // or jumping to 1.5 kHz is ≥ 47 % off.  After N more samples: 1.5 kHz
    // (rounding 1.3e-5 / sin ω / ω = 3.4e-4 → 5e-4).
    const int N = 24000;
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 1000.0f);
    fm.setFrequencyGlideTime(0.5f);
    fm.noteOn(1.0f);
    render(fm, 1000);
    fm.setFrequency(8000.0f);
    auto y = render(fm, N / 2); // the last increment is f0·8^½
    fm.setFrequency(1500.0f);
    const auto after = render(fm, N + 200);
    y.insert(y.end(), after.begin(), after.end());
    const double fr = 1000.0 * std::sqrt(8.0);
    REQUIRE_THAT(lsFreq(y, N / 2 - 24, N / 2) / fr, WithinAbs(1.0, 2.5e-3));
    REQUIRE_THAT(lsFreq(y, N / 2, N / 2 + 24) / fr, WithinAbs(1.0, 2.5e-3));
    REQUIRE_THAT(lsFreq(y, N / 2 + N + 50, N / 2 + N + 74) / 1500.0, WithinAbs(1.0, 5e-4));
}

TEST_CASE("MatrixFM: a glide to or from 0 Hz applies at once", "[matrixfm][glide][pitch]")
{
    // No octave path from or to 0 Hz: the new frequency is in effect on
    // the next sample (lsFreq tolerance as the ratio-glide test).
    SECTION("from 0 Hz")
    {
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 0.0f);
        fm.setFrequencyGlideTime(1.0f);
        fm.noteOn(1.0f);
        render(fm, 100);
        fm.setFrequency(4000.0f);
        const auto y = render(fm, 100);
        REQUIRE_THAT(lsFreq(y, 2, 26) / 4000.0, WithinAbs(1.0, 5e-4));
    }
    SECTION("to 0 Hz, mid-glide")
    {
        // 4 → 8 kHz over 1 s, then 0 Hz 1000 samples in: from the next
        // sample on the phase stands still, so every sample is the same.
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 4000.0f);
        fm.setFrequencyGlideTime(1.0f);
        fm.noteOn(1.0f);
        render(fm, 100);
        fm.setFrequency(8000.0f);
        render(fm, 1000);
        fm.setFrequency(0.0f);
        const auto y = render(fm, 200);
        for (size_t i = 1; i < y.size(); ++i) REQUIRE(y[i] == y[0]);
    }
}

TEST_CASE("MatrixFM: a pitch target set every sample follows as a one-pole lag", "[matrixfm][glide][pitch]")
{
    // Each call restarts an N-sample glide from where the pitch is, and the
    // sample after it moves 1/N of the way: in octaves x[k] = x[k − 1] +
    // (T[k] − x[k − 1])/N (header: "a target set every sample").  Target
    // sweeping up 0.1 octave/s from 4 kHz (ratio 1 for the ratio case),
    // N = 48000 (1 s): the lag grows to ≈ 0.1·(1 − e^(−t)) octave.  The
    // target changes by 1.44e-6 relative per sample, ≥ 6 float steps, so
    // every call is a new target (checked).  Measured at 1, 2 and 3 s with
    // lsFreq over 24 centres against the model's mean increment there.
    // Tolerance 5e-4 relative as the ratio-glide test: rounding at 4–5 kHz
    // (sin ω ≥ 0.5) ≤ 1.3e-5/0.5/0.52 = 5e-5; the chirp moves ω by
    // α ≈ 7.5e-7 per sample, a bias ≤ (α/2)·(½/sin ω)/12 ≈ 3e-8; the float
    // targets differ from the model's double ones by ≤ ½ ulp of 13 octaves
    // (3.3e-7 relative).  A float position would move in whole float steps
    // (≈ 2 per sample here against 2.2 needed): ≈ 10 % more lag, 0.6 %
    // off, 12× the tolerance; no lag at all is 6–7 % off.
    const int N = 48000;
    const int total = 3 * N + 100;
    for (bool ratio : { false, true })
    {
        INFO("ratio = " << ratio);
        MatrixFM fm;
        fm.prepare(kSR);
        neutral(fm, 4000.0f);
        if (ratio)
        {
            fm.setRatioGlide(true);
            fm.setGlideTime(1.0f);
        }
        else
        {
            fm.setFrequencyGlideTime(1.0f);
        }
        fm.noteOn(1.0f);
        render(fm, 100);
        std::vector<float> y(static_cast<size_t>(total));
        std::vector<double> inc(static_cast<size_t>(total));
        double x = std::log2(ratio ? 1.0 : 4000.0);
        float last = -1.0f;
        for (int k = 0; k < total; ++k)
        {
            const double t = static_cast<double>(k) / kSR;
            const float v = static_cast<float>((ratio ? 1.0 : 4000.0) * std::exp2(0.1 * t));
            if (k > 0) REQUIRE(v != last);
            last = v;
            if (ratio)
                fm.setRatio(0, v);
            else
                fm.setFrequency(v);
            if (k > 0) x += (std::log2(static_cast<double>(v)) - x) / N;
            const double hz = ratio ? 4000.0 * std::exp2(x) : std::exp2(x);
            inc[static_cast<size_t>(k)] = hz / kSR;
            y[static_cast<size_t>(k)] = fm.process();
        }
        for (int c : { N, 2 * N, 3 * N })
        {
            // Centre i measures the increments i − 1 and i.
            double mean = 0.0;
            for (int i = c - 12; i < c + 12; ++i)
                mean += 0.5 * (inc[static_cast<size_t>(i - 1)] + inc[static_cast<size_t>(i)]);
            const double expected = mean / 24.0 * kSR;
            REQUIRE_THAT(lsFreq(y, c - 12, c + 12) / expected, WithinAbs(1.0, 5e-4));
        }
    }
}

TEST_CASE("MatrixFM: turning ratio glides off lets a moving glide land", "[matrixfm][glide][pitch]")
{
    // Ratio 1 → 4 over N = 24000 at 2 kHz; ratio glides go off N/4 in.
    // The glide carries on (2 at N/2, 4 after N), and the next ratio
    // change applies at once (ratio 1: 2 kHz from the next sample).
    // lsFreq tolerance as the ratio-glide test.
    const int N = 24000;
    MatrixFM fm;
    fm.prepare(kSR);
    neutral(fm, 2000.0f);
    fm.setGlideTime(0.5f);
    fm.setRatioGlide(true);
    fm.noteOn(1.0f);
    render(fm, 1000);
    fm.setRatio(0, 4.0f);
    auto y = render(fm, N / 4);
    fm.setRatioGlide(false);
    const auto rest = render(fm, N - N / 4 + 200);
    y.insert(y.end(), rest.begin(), rest.end());
    REQUIRE_THAT(lsFreq(y, N / 2 - 12, N / 2 + 12) / 4000.0, WithinAbs(1.0, 5e-4));
    REQUIRE_THAT(lsFreq(y, N + 100, N + 124) / 8000.0, WithinAbs(1.0, 5e-4));
    fm.setRatio(0, 1.0f);
    const auto z = render(fm, 100);
    REQUIRE_THAT(lsFreq(z, 2, 26) / 2000.0, WithinAbs(1.0, 5e-4));
}

TEST_CASE("MatrixFM: pitch glides set while idle apply at once at the next note", "[matrixfm][glide][pitch]")
{
    // An idle voice renders nothing, so its glides do not move; the note
    // start takes every value at its target: the same samples as a voice
    // given the same values with no glides at all.
    MatrixFM a, b;
    for (auto* v : { &a, &b })
    {
        v->prepare(kSR);
        neutral(*v, 500.0f);
        v->setModulation(1, 0, 1.0f);
    }
    a.setGlideTime(1.0f);
    a.setRatioGlide(true);
    a.setFrequencyGlideTime(1.0f);
    for (auto* v : { &a, &b })
    {
        v->setFrequency(700.0f);
        v->setRatio(1, 3.0f);
        v->setDetune(0, 30.0f);
        v->setLevel(1, 0.5f);
        v->noteOn(1.0f);
    }
    REQUIRE(render(a, 4800) == render(b, 4800));
}

TEST_CASE("MatrixFM: a retrigger starts the new note on the pitch targets", "[matrixfm][glide][pitch]")
{
    // noteOn on a sounding voice: after the 1 ms fade the note restarts
    // with every glide at its target (header: Notes) — pitch glides too.
    // From then on the samples equal a fresh voice's with those values.
    MatrixFM a, fresh;
    for (auto* v : { &a, &fresh })
    {
        v->prepare(kSR);
        neutral(*v, 500.0f);
        v->setModulation(1, 0, 1.0f);
    }
    a.setRatioGlide(true);
    a.setGlideTime(1.0f);
    a.setFrequencyGlideTime(1.0f);
    a.noteOn(1.0f);
    render(a, 1000);
    a.setFrequency(900.0f);
    a.setRatio(1, 2.5f);
    a.noteOn(1.0f);
    render(a, static_cast<int>(std::lround(MatrixFM::kChokeSeconds * kSR)));
    fresh.setFrequency(900.0f);
    fresh.setRatio(1, 2.5f);
    fresh.noteOn(1.0f);
    REQUIRE(render(a, 4800) == render(fresh, 4800));
}
