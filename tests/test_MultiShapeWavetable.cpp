#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/MultiShapeWavetable.h>
#include "WavetableAnalysis.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using Catch::Matchers::WithinAbs;
using ideath::MultiShapeWavetable;

static constexpr float kSampleRate = 44100.0f;
static constexpr float kPi = 3.14159265358979323846f;

// Goertzel-style single-bin amplitude estimator.
// Returns the peak amplitude of a sinusoid at `targetHz` present in `buf[0..n)`.
// Result: |X(targetHz)| * 2 / N (i.e. peak amplitude of that frequency component),
// so a unit sine at exactly `targetHz` yields ~1.0.
static double binAmplitude(const float* buf, int n, double sr, double targetHz)
{
    const double w = 2.0 * 3.14159265358979323846 * targetHz / sr;
    const double cw = std::cos(w);
    const double sw = std::sin(w);
    double re = 0.0;
    double im = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double t = static_cast<double>(i);
        re += static_cast<double>(buf[i]) * std::cos(w * t);
        im -= static_cast<double>(buf[i]) * std::sin(w * t);
    }
    (void)cw; (void)sw;
    return 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(n);
}

// ---------------------------------------------------------------------------
// Construction / lifecycle
// ---------------------------------------------------------------------------

TEST_CASE("MultiShapeWavetable: default constructible, prepare initialises", "[multiwt]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    wt.setFrequency(440.0f);

    // process() must produce finite output even before any setShape call
    // (default position 0 = Sine).
    for (int i = 0; i < 1000; ++i)
    {
        float s = wt.process();
        REQUIRE(std::isfinite(s));
    }
}

TEST_CASE("MultiShapeWavetable: reset zeroes phase", "[multiwt]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    wt.setFrequency(440.0f);

    for (int i = 0; i < 500; ++i) wt.process();
    REQUIRE(wt.getPhase() > 0.0f);

    wt.reset();
    REQUIRE_THAT(wt.getPhase(), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("MultiShapeWavetable: reset preserves frequency and shape", "[multiwt]")
{
    // Library convention: reset = zero state, preserve configuration.
    // Matches Biquad / Wavetable / SVFilter behaviour.
    MultiShapeWavetable a, b;
    a.prepare(kSampleRate);
    b.prepare(kSampleRate);
    a.setFrequency(440.0f);
    b.setFrequency(440.0f);
    a.setShape(MultiShapeWavetable::Shape::Saw);
    b.setShape(MultiShapeWavetable::Shape::Saw);

    for (int i = 0; i < 500; ++i) a.process();
    a.reset();

    for (int i = 0; i < 16; ++i)
    {
        float sa = a.process();
        float sb = b.process();
        REQUIRE_THAT(sa, WithinAbs(sb, 1e-6f));
    }
}

// ---------------------------------------------------------------------------
// Output range — every shape must stay within ±1.05.
// Tables are peak-normalised to 1.0 inside generateTable(); linear interp
// between adjacent samples cannot exceed the maximum table sample (1.0).
// The 0.05 headroom accounts for shape morph crossfade which can briefly
// sum two shapes whose peaks land near each other in phase.
// ---------------------------------------------------------------------------

TEST_CASE("MultiShapeWavetable: output stays in [-1.05, 1.05] for every shape", "[multiwt]")
{
    const int n = static_cast<int>(MultiShapeWavetable::shapeCount());
    for (int s = 0; s < n; ++s)
    {
        MultiShapeWavetable wt;
        wt.prepare(kSampleRate);
        wt.setFrequency(440.0f);
        wt.setShape(static_cast<MultiShapeWavetable::Shape>(s));

        constexpr int N = 44100;
        float peak = 0.0f;
        for (int i = 0; i < N; ++i)
        {
            float v = std::abs(wt.process());
            if (v > peak) peak = v;
        }
        INFO("shape index = " << s);
        REQUIRE(peak <= 1.05f);
        // Anti-silence: every shape must be audible at +440 Hz, position-matched.
        // Floor 0.1 = -20 dB; well below any real shape's amplitude after peak
        // normalisation (worst case Spectral with 1/h² rolloff still has h=1
        // dominating the time-domain peak at ≈ 0.85 of unity).
        REQUIRE(peak >= 0.1f);
    }
}

// ---------------------------------------------------------------------------
// Frequency correctness
// ---------------------------------------------------------------------------

TEST_CASE("MultiShapeWavetable: sine frequency via zero crossings", "[multiwt]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    wt.setFrequency(440.0f);
    wt.setShape(MultiShapeWavetable::Shape::Sine);

    constexpr int N = 44100;
    int crossings = 0;
    float prev = wt.process();
    for (int i = 1; i < N; ++i)
    {
        float s = wt.process();
        if ((prev >= 0.0f && s < 0.0f) || (prev < 0.0f && s >= 0.0f))
            ++crossings;
        prev = s;
    }

    // 440 Hz × 2 crossings/cycle = 880 crossings/second. 44100/440 = 100.227
    // → 440 full cycles plus 0.227 of one more, so 880 ±2 covers the partial
    // cycle at the window edge.
    REQUIRE(crossings >= 878);
    REQUIRE(crossings <= 882);
}

// ---------------------------------------------------------------------------
// Spectral content per shape (DFT bin amplitudes)
// ---------------------------------------------------------------------------

TEST_CASE("MultiShapeWavetable: Sine has only fundamental", "[multiwt][spectrum]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    const float f0 = 100.0f; // integer cycles per second window → no leakage
    wt.setFrequency(f0);
    wt.setShape(MultiShapeWavetable::Shape::Sine);

    constexpr int N = 44100;
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i) buf[i] = wt.process();

    const double a1 = binAmplitude(buf.data(), N, kSampleRate, f0);
    const double a2 = binAmplitude(buf.data(), N, kSampleRate, 2.0 * f0);
    const double a3 = binAmplitude(buf.data(), N, kSampleRate, 3.0 * f0);

    // Pure sine: fundamental ≈ 1.0 (peak amp), all other harmonics ≈ 0.
    // Tolerance 0.05 for fundamental: table is 2048-sample additive sine,
    // peak normalisation = unity exactly, but DFT bin width vs phase
    // discretisation costs ≲ 1%.  Other harmonics floor at < 1% (-40 dB);
    // this also bounds any residual DC + numerical noise.
    REQUIRE(a1 > 0.95);
    REQUIRE(a1 < 1.05);
    REQUIRE(a2 < 0.01);
    REQUIRE(a3 < 0.01);
}

TEST_CASE("MultiShapeWavetable: Saw has all harmonics with 1/h rolloff", "[multiwt][spectrum]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    const float f0 = 100.0f;
    wt.setFrequency(f0);
    wt.setShape(MultiShapeWavetable::Shape::Saw);

    constexpr int N = 44100;
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i) buf[i] = wt.process();

    const double a1 = binAmplitude(buf.data(), N, kSampleRate, f0);
    const double a2 = binAmplitude(buf.data(), N, kSampleRate, 2.0 * f0);
    const double a3 = binAmplitude(buf.data(), N, kSampleRate, 3.0 * f0);
    const double a4 = binAmplitude(buf.data(), N, kSampleRate, 4.0 * f0);

    // Additive saw: harmonic amplitudes ∝ 1/h.  Peak normalisation scales all
    // bins uniformly so the RATIO a2/a1 ≈ 1/2, a4/a2 ≈ 1/2 is preserved
    // regardless of the absolute peak.  Tolerance ±15%: peak normalisation
    // depends on the time-domain peak which is dominated by the fundamental
    // but receives small contributions from all harmonics, so the per-bin
    // scaling deviates a few percent from 1/h analytic.
    REQUIRE(a1 > 0.4);                    // fundamental non-trivial
    REQUIRE(a2 / a1 > 0.40); REQUIRE(a2 / a1 < 0.60);   // ≈ 0.5
    REQUIRE(a3 / a1 > 0.27); REQUIRE(a3 / a1 < 0.40);   // ≈ 0.333
    REQUIRE(a4 / a1 > 0.20); REQUIRE(a4 / a1 < 0.30);   // ≈ 0.25
}

TEST_CASE("MultiShapeWavetable: Square has only odd harmonics", "[multiwt][spectrum]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    const float f0 = 100.0f;
    wt.setFrequency(f0);
    wt.setShape(MultiShapeWavetable::Shape::Square);

    constexpr int N = 44100;
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i) buf[i] = wt.process();

    const double a1 = binAmplitude(buf.data(), N, kSampleRate, f0);
    const double a2 = binAmplitude(buf.data(), N, kSampleRate, 2.0 * f0);
    const double a3 = binAmplitude(buf.data(), N, kSampleRate, 3.0 * f0);
    const double a4 = binAmplitude(buf.data(), N, kSampleRate, 4.0 * f0);
    const double a5 = binAmplitude(buf.data(), N, kSampleRate, 5.0 * f0);

    // Square = additive odd harmonics only with amp ∝ 1/h.
    // Even harmonics are explicitly 0 in the additive sum, so a2/a1 and a4/a1
    // should be at numerical-noise floor.  Threshold 0.02 = -34 dB is loose
    // enough for any windowing leakage from adjacent odd bins (sinc sidelobes
    // of bin 100 evaluated at bin 200 are < 0.01).
    REQUIRE(a1 > 0.5);
    REQUIRE(a2 < 0.02);
    REQUIRE(a4 < 0.02);
    // Odd harmonics rolloff ≈ 1/h:  a3/a1 ≈ 1/3, a5/a1 ≈ 1/5
    REQUIRE(a3 / a1 > 0.27); REQUIRE(a3 / a1 < 0.40);
    REQUIRE(a5 / a1 > 0.16); REQUIRE(a5 / a1 < 0.25);
}

TEST_CASE("MultiShapeWavetable: Triangle has only odd harmonics with 1/h² rolloff", "[multiwt][spectrum]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    const float f0 = 100.0f;
    wt.setFrequency(f0);
    wt.setShape(MultiShapeWavetable::Shape::Triangle);

    constexpr int N = 44100;
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i) buf[i] = wt.process();

    const double a1 = binAmplitude(buf.data(), N, kSampleRate, f0);
    const double a2 = binAmplitude(buf.data(), N, kSampleRate, 2.0 * f0);
    const double a3 = binAmplitude(buf.data(), N, kSampleRate, 3.0 * f0);
    const double a5 = binAmplitude(buf.data(), N, kSampleRate, 5.0 * f0);

    // Triangle = additive odd harmonics with amp ∝ 1/h².
    // a3/a1 = 1/9 ≈ 0.111, a5/a1 = 1/25 = 0.04.
    REQUIRE(a1 > 0.5);
    REQUIRE(a2 < 0.02);
    REQUIRE(a3 / a1 > 0.08); REQUIRE(a3 / a1 < 0.14);
    REQUIRE(a5 / a1 > 0.025); REQUIRE(a5 / a1 < 0.06);
}

TEST_CASE("MultiShapeWavetable: Spectral has odd harmonics with 1/h² rolloff", "[multiwt][spectrum]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    const float f0 = 100.0f;
    wt.setFrequency(f0);
    wt.setShape(MultiShapeWavetable::Shape::Spectral);

    constexpr int N = 44100;
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i) buf[i] = wt.process();

    const double a1 = binAmplitude(buf.data(), N, kSampleRate, f0);
    const double a2 = binAmplitude(buf.data(), N, kSampleRate, 2.0 * f0);
    const double a3 = binAmplitude(buf.data(), N, kSampleRate, 3.0 * f0);

    // Spectral uses amp = (h odd) ? 1/(h² × 0.5) : 0 — same 1/h² envelope as
    // Triangle but with a 0.5 factor (steeper than 1/h² because of the
    // 0.5 factor making h=1 dominant after peak normalisation).
    // a3/a1 ≈ 1/9.  No even harmonics.
    REQUIRE(a1 > 0.5);
    REQUIRE(a2 < 0.02);
    REQUIRE(a3 / a1 > 0.08); REQUIRE(a3 / a1 < 0.14);
}

TEST_CASE("MultiShapeWavetable: Pulse has near-flat harmonic spectrum", "[multiwt][spectrum]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    const float f0 = 100.0f;
    wt.setFrequency(f0);
    wt.setShape(MultiShapeWavetable::Shape::Pulse);

    constexpr int N = 44100;
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i) buf[i] = wt.process();

    const double a1 = binAmplitude(buf.data(), N, kSampleRate, f0);
    const double a2 = binAmplitude(buf.data(), N, kSampleRate, 2.0 * f0);
    const double a3 = binAmplitude(buf.data(), N, kSampleRate, 3.0 * f0);
    const double a5 = binAmplitude(buf.data(), N, kSampleRate, 5.0 * f0);

    // Pulse is implemented as "all harmonics, constant amplitude" — the Fourier
    // description of a band-limited narrow pulse (Dirac comb).  After peak
    // normalisation the time-domain peak (which scales with harmonic count) is
    // pulled down so each harmonic gets the same small amplitude.  Signature:
    // a2/a1 ≈ 1.0 and a3/a1 ≈ 1.0 — distinct from every other shape (Saw=0.5,
    // Square=0, Triangle=0, Spectral=0).
    REQUIRE(a1 > 0.01);
    REQUIRE(a2 / a1 > 0.7);  REQUIRE(a2 / a1 < 1.3);
    REQUIRE(a3 / a1 > 0.7);  REQUIRE(a3 / a1 < 1.3);
    REQUIRE(a5 / a1 > 0.7);  REQUIRE(a5 / a1 < 1.3);
}

TEST_CASE("MultiShapeWavetable: Metallic has irregular harmonic distribution", "[multiwt][spectrum]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    const float f0 = 100.0f;
    wt.setFrequency(f0);
    wt.setShape(MultiShapeWavetable::Shape::Metallic);

    constexpr int N = 44100;
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i) buf[i] = wt.process();

    // Metallic writes non-integer-cycle sines (ratios 1, 1.47, 2.09, 2.56,
    // 3.14, 4.2) into a 2048-sample loop.  When looped at f0, the table's
    // periodicity forces the spectrum onto integer-bin harmonics of f0 — the
    // signature is therefore NOT "peak at 1.47×f0" but an irregular distribution
    // across integer bins, where some higher harmonic rivals the fundamental
    // (because the 1.47×, 2.09×, 2.56× partials all leak energy into bins 2-3-4
    // via the table-loop discontinuity).
    const double a1 = binAmplitude(buf.data(), N, kSampleRate, 1.0 * f0);
    const double a2 = binAmplitude(buf.data(), N, kSampleRate, 2.0 * f0);
    const double a3 = binAmplitude(buf.data(), N, kSampleRate, 3.0 * f0);
    const double a4 = binAmplitude(buf.data(), N, kSampleRate, 4.0 * f0);
    const double a5 = binAmplitude(buf.data(), N, kSampleRate, 5.0 * f0);

    // Saw / Square / Triangle / Spectral / Sine all have STRICTLY DECREASING
    // harmonic amplitudes (the 1/h or 1/h² envelope is monotone).  Metallic's
    // partials sit at non-integer cycle counts in the table — each leaks energy
    // into multiple integer bins via the table-loop discontinuity, producing
    // an irregular spectrum where some higher harmonic exceeds its predecessor.
    //
    // Empirically (sr=44100, f0=100) the strongest non-monotonicity is at
    // h=5 > h=4 (the 4.2 partial's leak into bin 4 partially cancels with
    // other partials' contributions there, while bin 5 receives net positive
    // sum from the 4.2 + 5.x neighborhood).  This single inequality is enough
    // to distinguish Metallic from every other 1/h or 1/h² shape.
    REQUIRE(a1 > 0.1);
    REQUIRE(a5 > a4);
    // And the spectrum still has substantial mid-harmonic content (not silent
    // beyond h=2 — that would be sine).  Sum a2..a5 > 30% of a1 confirms
    // the harmonic richness that gives Metallic its bell-like character.
    REQUIRE((a2 + a3 + a4 + a5) > a1 * 0.5);
}

TEST_CASE("MultiShapeWavetable: FormantA and FormantO have distinct spectra with multiple peaks", "[multiwt][spectrum]")
{
    // Important: formant peaks are placed at ABSOLUTE Hz (730/1090/2440 for A,
    // 570/840/2410 for O) during table generation against the mipmap's baseFreq,
    // so the playback spectrum's formant locations PITCH-TRACK with the played
    // fundamental (a wavetable formant is not a
    // fixed-frequency resonator).  Instead of asserting peak position, we verify
    // the two formant shapes produce measurably different spectra AND each has
    // non-monotonic harmonic distribution (= multiple peaks, the hallmark of a
    // formant shape vs a simple 1/h saw).
    MultiShapeWavetable a, o;
    a.prepare(kSampleRate);
    o.prepare(kSampleRate);
    // f0=64 lands on mipmap level 1 boundary where baseFreq=64, so the table-h
    // and absolute Hz line up cleanly for inspection.
    const float f0 = 64.0f;
    a.setFrequency(f0);
    o.setFrequency(f0);
    a.setShape(MultiShapeWavetable::Shape::FormantA);
    o.setShape(MultiShapeWavetable::Shape::FormantO);

    constexpr int N = 44100;
    std::vector<float> bufA(N), bufO(N);
    for (int i = 0; i < N; ++i) { bufA[i] = a.process(); bufO[i] = o.process(); }

    // Distinctness — sum of per-bin absolute differences over the first 40 harmonics
    // (covers F1 region for both shapes).  If FormantA == FormantO this is ~0.
    double diff = 0.0;
    for (int h = 1; h <= 40; ++h)
    {
        const double xa = binAmplitude(bufA.data(), N, kSampleRate, h * f0);
        const double xo = binAmplitude(bufO.data(), N, kSampleRate, h * f0);
        diff += std::abs(xa - xo);
    }
    // Threshold 0.1 ≈ -20 dB cumulative: any meaningful formant differentiation
    // produces several harmonics with >0.05 amplitude difference each.
    REQUIRE(diff > 0.1);

    // Multi-peak check: at least one mid-range harmonic (h=10..40) of FormantA
    // exceeds 30% of the loudest harmonic in h=1..40.  A plain 1/h saw shape's
    // h=10 sits at 1/10 = 0.1 of the fundamental, well below this threshold.
    double peakA = 0.0;
    double peakMidA = 0.0;
    for (int h = 1; h <= 40; ++h)
    {
        const double x = binAmplitude(bufA.data(), N, kSampleRate, h * f0);
        if (x > peakA) peakA = x;
        if (h >= 10 && x > peakMidA) peakMidA = x;
    }
    REQUIRE(peakMidA > peakA * 0.3);
}

TEST_CASE("MultiShapeWavetable: SuperSaw has high-harmonic notching vs plain Saw", "[multiwt][spectrum]")
{
    MultiShapeWavetable saw;
    MultiShapeWavetable super;
    saw.prepare(kSampleRate);
    super.prepare(kSampleRate);
    const float f0 = 100.0f;
    saw.setFrequency(f0);
    super.setFrequency(f0);
    saw.setShape(MultiShapeWavetable::Shape::Saw);
    super.setShape(MultiShapeWavetable::Shape::SuperSaw);

    constexpr int N = 44100;
    std::vector<float> sawBuf(N), superBuf(N);
    for (int i = 0; i < N; ++i)
    {
        sawBuf[i]   = saw.process();
        superBuf[i] = super.process();
    }

    // SuperSaw is implemented as 7 phase-offset saws summed inside ONE wavetable
    // (phaseOff = detune * h * 2.5).  Because the
    // table loops periodically at f0, the harmonics still land on integer bins —
    // SuperSaw does NOT produce inter-bin energy.  The audible signature is
    // amplitude notching at high harmonics: per harmonic h, the 7 detune-offset
    // contributions sum coherently at low h (sum cos(small angles) ≈ 7) but
    // cancel as h grows.  At h=10, expected per-harmonic gain ≈ |sum cos(h·dt·2.5)|/7
    // ≈ |cos(3)·2 + cos(2)·2 + cos(1)·2 + 1| / 7 ≈ 0.10.
    //
    // So a10/a1 for SuperSaw should be much smaller than Saw's 1/10 = 0.1.
    // Specifically: (SuperSaw a10/a1) < 0.5 × (Saw a10/a1) is the signature.
    const double sawA1 = binAmplitude(sawBuf.data(), N, kSampleRate, 1.0 * f0);
    const double sawA10 = binAmplitude(sawBuf.data(), N, kSampleRate, 10.0 * f0);
    const double superA1 = binAmplitude(superBuf.data(), N, kSampleRate, 1.0 * f0);
    const double superA10 = binAmplitude(superBuf.data(), N, kSampleRate, 10.0 * f0);

    const double sawRatio   = sawA10   / sawA1;     // ≈ 0.1
    const double superRatio = superA10 / superA1;   // expected ≪ 0.1

    REQUIRE(sawRatio > 0.07);                       // sanity-check Saw is normal
    REQUIRE(superRatio < sawRatio * 0.5);           // SuperSaw notches h=10
}

// ---------------------------------------------------------------------------
// Anti-aliasing — the core promise of mipmap band-limiting
// ---------------------------------------------------------------------------

TEST_CASE("MultiShapeWavetable: high-freq Saw has no aliased content above Nyquist", "[multiwt][antialias]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    // 4000 Hz fundamental.  Under the alias-safe selector this picks level 7
    // (baseFreq=4096, maxHarmonics ≈ 5 — exactly the harmonics 1..5 that
    // playback at 4000 Hz can hold within Nyquist=22050).  A naive saw at
    // 4000 Hz aliases catastrophically (harmonic 6 = 24000 folds to 20100,
    // harmonic 10 = 40000 folds to 4100, etc.) — those folded bins are what
    // we explicitly check here.
    wt.setFrequency(4000.0f);
    wt.setShape(MultiShapeWavetable::Shape::Saw);

    constexpr int N = 44100;
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i) buf[i] = wt.process();

    const double a4000 = binAmplitude(buf.data(), N, kSampleRate, 4000.0);
    REQUIRE(a4000 > 0.2);

    // The predicted alias frequencies for naive saw harmonics h=6..10 of
    // 4000 Hz fundamental at sr=44100:
    //   h=6:  24000 → sr - 24000 = 20100 Hz
    //   h=7:  28000 → sr - 28000 = 16100 Hz
    //   h=8:  32000 → sr - 32000 = 12100 Hz
    //   h=9:  36000 → sr - 36000 =  8100 Hz
    //   h=10: 40000 → sr - 40000 =  4100 Hz
    // Each would arrive at amplitude 1/h ≈ 0.1 under the naive saw — that's
    // -20 dB, deeply audible.  Threshold -40 dB (0.01 of fundamental) is the
    // pass criterion: anything above that means the mipmap selection failed.
    const double bins[] = { 4100.0, 8100.0, 12100.0, 16100.0, 20100.0 };
    for (double f : bins)
    {
        const double a = binAmplitude(buf.data(), N, kSampleRate, f);
        INFO("aliased bin " << f);
        REQUIRE(a < a4000 * 0.01);
    }
}

// ---------------------------------------------------------------------------
// Mipmap level selection
// ---------------------------------------------------------------------------

TEST_CASE("MultiShapeWavetable: mipmapLevelFor picks alias-safe level", "[multiwt]")
{
    // Selection rule: smallest k where baseFreq[k] >= freq.  This is the level
    // whose table's harmonic count guarantees max_h × freq <= nyquist.
    // Boundaries (baseFreq = [32, 64, 128, 256, 512, 1024, 2048, 4096, 8192]):
    //   freq ≤ 32       → 0
    //   32 < freq ≤ 64  → 1
    //   64 < freq ≤ 128 → 2  (etc.)
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(20.0f)    == 0);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(32.0f)    == 0);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(33.0f)    == 1);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(64.0f)    == 1);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(65.0f)    == 2);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(128.0f)   == 2);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(129.0f)   == 3);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(256.0f)   == 3);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(1024.0f)  == 5);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(1025.0f)  == 6);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(8192.0f)  == 8);
    REQUIRE(MultiShapeWavetable::mipmapLevelFor(20000.0f) == 8); // above 8192: cap
}

// ---------------------------------------------------------------------------
// Shape morphing
// ---------------------------------------------------------------------------

TEST_CASE("MultiShapeWavetable: shape position 0.5 mixes adjacent shapes", "[multiwt]")
{
    // Position 0 = Sine, position 1 = Square.  Position 0.5 should produce a
    // 50/50 mix: smaller than full Square but bigger fundamental than full Sine
    // (because the square contribution adds amplitude at higher harmonics too).
    MultiShapeWavetable a, b, mix;
    a.prepare(kSampleRate);
    b.prepare(kSampleRate);
    mix.prepare(kSampleRate);
    const float f0 = 100.0f;
    a.setFrequency(f0);
    b.setFrequency(f0);
    mix.setFrequency(f0);
    a.setShape(MultiShapeWavetable::Shape::Sine);
    b.setShape(MultiShapeWavetable::Shape::Square);
    mix.setShapePosition(0.5f);

    constexpr int N = 44100;
    std::vector<float> bufA(N), bufB(N), bufMix(N);
    for (int i = 0; i < N; ++i) { bufA[i] = a.process(); bufB[i] = b.process(); bufMix[i] = mix.process(); }

    const double h3_A   = binAmplitude(bufA.data(),   N, kSampleRate, 300.0);
    const double h3_B   = binAmplitude(bufB.data(),   N, kSampleRate, 300.0);
    const double h3_Mix = binAmplitude(bufMix.data(), N, kSampleRate, 300.0);

    // Sine has no 3rd harmonic, Square has a strong 3rd.  50/50 morph should
    // have ≈ half the 3rd-harmonic energy of pure Square.  ±25% tolerance
    // covers small peak-normalisation shifts inside each per-shape table
    // (each table is normalised independently before mixing).
    REQUIRE(h3_A < 0.02);
    REQUIRE(h3_B > 0.2);
    REQUIRE(h3_Mix > h3_B * 0.35);
    REQUIRE(h3_Mix < h3_B * 0.65);
}

TEST_CASE("MultiShapeWavetable: setShape and setShapePosition equivalence", "[multiwt]")
{
    // setShape(Saw) must produce identical output to setShapePosition(2.0)
    // (Saw is index 2 in the enum).
    MultiShapeWavetable a, b;
    a.prepare(kSampleRate);
    b.prepare(kSampleRate);
    a.setFrequency(440.0f);
    b.setFrequency(440.0f);
    a.setShape(MultiShapeWavetable::Shape::Saw);
    b.setShapePosition(static_cast<float>(MultiShapeWavetable::Shape::Saw));

    for (int i = 0; i < 1000; ++i)
    {
        float sa = a.process();
        float sb = b.process();
        REQUIRE_THAT(sa, WithinAbs(sb, 1e-6f));
    }
}

// ---------------------------------------------------------------------------
// Parameter boundary behaviour
// ---------------------------------------------------------------------------

TEST_CASE("MultiShapeWavetable: frequency above Nyquist clamps", "[multiwt]")
{
    // setFrequency clamps to sr*0.5 = 22050 — instance at 99999 must produce
    // same samples as instance at 22050.
    MultiShapeWavetable a, b;
    a.prepare(kSampleRate);
    b.prepare(kSampleRate);
    a.setFrequency(22050.0f);
    b.setFrequency(99999.0f);

    for (int i = 0; i < 1000; ++i)
    {
        float sa = a.process();
        float sb = b.process();
        REQUIRE(sa == sb);
    }
}

TEST_CASE("MultiShapeWavetable: shape position clamps to [0, count-1]", "[multiwt]")
{
    MultiShapeWavetable a, b, c;
    a.prepare(kSampleRate);
    b.prepare(kSampleRate);
    c.prepare(kSampleRate);
    a.setFrequency(440.0f);
    b.setFrequency(440.0f);
    c.setFrequency(440.0f);

    a.setShapePosition(-5.0f);                                            // clamps to 0
    b.setShapePosition(0.0f);
    c.setShapePosition(static_cast<float>(MultiShapeWavetable::shapeCount() + 10)); // clamps to last

    MultiShapeWavetable last;
    last.prepare(kSampleRate);
    last.setFrequency(440.0f);
    last.setShapePosition(static_cast<float>(MultiShapeWavetable::shapeCount() - 1));

    for (int i = 0; i < 1000; ++i)
    {
        float sa = a.process();
        float sb = b.process();
        float sc = c.process();
        float sl = last.process();
        REQUIRE(sa == sb);
        REQUIRE(sc == sl);
    }
}

TEST_CASE("MultiShapeWavetable: frequency 0 Hz produces constant output", "[multiwt]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    wt.setShape(MultiShapeWavetable::Shape::Saw);
    wt.setFrequency(0.0f);

    float first = wt.process();
    for (int i = 1; i < 1000; ++i)
    {
        float s = wt.process();
        REQUIRE(s == first);
    }
}

// ---------------------------------------------------------------------------
// Long-run stability
// ---------------------------------------------------------------------------

TEST_CASE("MultiShapeWavetable: 10-second stability across all shapes", "[multiwt]")
{
    const int n = static_cast<int>(MultiShapeWavetable::shapeCount());
    for (int s = 0; s < n; ++s)
    {
        MultiShapeWavetable wt;
        wt.prepare(kSampleRate);
        wt.setFrequency(440.0f);
        wt.setShape(static_cast<MultiShapeWavetable::Shape>(s));

        // 10 s at 44100 Hz = 441000 samples.  Catches phase-accumulator drift
        // (must stay in [0, 1) after wrap) and denormal accumulation (not
        // applicable here — no feedback state — but the bound check guards it).
        constexpr int N = 441000;
        for (int i = 0; i < N; ++i)
        {
            float v = wt.process();
            REQUIRE(v >= -1.05f);
            REQUIRE(v <= 1.05f);
        }
        REQUIRE(wt.getPhase() >= 0.0f);
        REQUIRE(wt.getPhase() < 1.0f);
    }
}

// ---------------------------------------------------------------------------
// readAt — stateless read at a caller-owned phase
// ---------------------------------------------------------------------------

namespace {
namespace wa = wavetable_analysis;
constexpr int kTable = MultiShapeWavetable::kTableSize;
constexpr int kFft = 65536;

// Float rounding floor of a read: the table entries, the interpolation
// fraction and the output are each rounded to 24 bits, ≤ (2⁻²⁴)²/12 ≈ 3e-16
// of the signal energy apiece (≈ −155 dB).  1e-13 (−130 dB) is far above
// their sum and far below every alias level asserted against it.
constexpr double kRoundingFloor = 1e-13;
} // namespace

TEST_CASE("MultiShapeWavetable: readAt reproduces process() bit for bit", "[multiwt][readat]")
{
    // process() advances the phase, then reads at it; readAt at that phase
    // with the same increment must return the identical float — both modes.
    const float shapes[] = {0.0f, 2.0f, 2.5f, 4.0f, 5.3f, 7.75f, 9.0f};
    // A spread of frequencies; the band edges 32·2^k Hz and their float
    // neighbours are covered by the model test at the end of the file.
    const float freqs[] = {0.0f, 7.0f, 20.0f, 100.0f, 440.0f, 1500.0f, 3000.0f, 6000.0f, 12000.0f};
    for (bool xf : {false, true})
        for (float shape : shapes)
            for (float f : freqs)
            {
                MultiShapeWavetable wt;
                wt.prepare(kSampleRate);
                wt.setMipmapCrossfade(xf);
                wt.setShapePosition(shape);
                wt.setFrequency(f);
                const float inc = wt.getFrequency() / kSampleRate;
                for (int i = 0; i < 3000; ++i)
                {
                    const float v = wt.process();
                    const float r = wt.readAt(static_cast<double>(wt.getPhase()), inc, shape);
                    INFO("xf " << xf << " shape " << shape << " f " << f << " i " << i);
                    REQUIRE(v == r);
                }
            }
}

TEST_CASE("MultiShapeWavetable: readAt value at arbitrary phase", "[multiwt][readat]")
{
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);

    // Sine tables hold sin(2π i/N) peak-normalised to exactly 1 (sample N/4
    // is sin(π/2)).  Linear interpolation of sin(2πφ) on an N-point grid
    // errs by at most (2π/N)²/8 = π²/(2N²) = 1.18e-6 at N = 2048; table
    // generation in float (sin of a float angle, summed and normalised) adds
    // ≤ a few float ulps of 1 (≈ 1.2e-7 each).  Bound 2e-6 covers both.
    const double tol = 2e-6;
    for (int i = 0; i < 5000; ++i)
    {
        const double phase = -37.0 + 0.0151 * i; // negative through > 1
        const double expected = std::sin(2.0 * M_PI * phase);
        REQUIRE_THAT(wt.readAt(phase, 440.0f / kSampleRate, 0.0f), WithinAbs(expected, tol));
    }

    // Wrapping is exact: φ + k reads the same point as φ.  Dyadic φ so
    // φ ± k is exact in double.
    const double dyadic[] = {0.0, 0.3125, 0.5, 0.71875, 0.998046875};
    for (double phi : dyadic)
        for (double k : {1.0, -1.0, 7.0, -12.0, 1.0e6, -1.0e9})
            for (float shape : {2.0f, 6.5f})
                REQUIRE(wt.readAt(phi + k, 0.01f, shape) == wt.readAt(phi, 0.01f, shape));
}

TEST_CASE("MultiShapeWavetable: readAt mipmap depends on |increment| only", "[multiwt][readat]")
{
    // A reversed read at −inc is band-limited exactly as a forward read at
    // +inc: identical value at every phase, increment and shape.
    for (bool xf : {false, true})
    {
        MultiShapeWavetable wt;
        wt.prepare(kSampleRate);
        wt.setMipmapCrossfade(xf);
        for (int i = 0; i < 400; ++i)
        {
            const float inc = 0.5f * std::pow(1.025f, -static_cast<float>(i)); // 22 kHz down to < 1 Hz
            for (double phase : {0.0, 0.123, 0.5, 0.877})
                for (float shape : {0.0f, 2.0f, 4.5f, 9.0f})
                    REQUIRE(wt.readAt(phase, -inc, shape) == wt.readAt(phase, inc, shape));
        }
    }
}

TEST_CASE("MultiShapeWavetable: readAt non-finite and out-of-range inputs", "[multiwt][readat]")
{
    MultiShapeWavetable unprepared;
    REQUIRE(unprepared.readAt(0.25, 0.01f, 2.0f) == 0.0f);

    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    const float inf = std::numeric_limits<float>::infinity();
    const double dinf = std::numeric_limits<double>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    // Non-finite phase reads at 0; tiny negative phase that rounds to 1.0
    // reads at 0 (the same point of the cycle).
    REQUIRE(wt.readAt(std::nan(""), 0.01f, 2.0f) == wt.readAt(0.0, 0.01f, 2.0f));
    REQUIRE(wt.readAt(dinf, 0.01f, 2.0f) == wt.readAt(0.0, 0.01f, 2.0f));
    REQUIRE(wt.readAt(-1e-20, 0.01f, 2.0f) == wt.readAt(0.0, 0.01f, 2.0f));
    // Shape clamps like setShapePosition; NaN reads shape 0.
    REQUIRE(wt.readAt(0.3, 0.01f, -4.0f) == wt.readAt(0.3, 0.01f, 0.0f));
    REQUIRE(wt.readAt(0.3, 0.01f, 99.0f) == wt.readAt(0.3, 0.01f, 9.0f));
    REQUIRE(wt.readAt(0.3, 0.01f, nan) == wt.readAt(0.3, 0.01f, 0.0f));
    // NaN increment → lowest level (increment 0); infinite → highest.
    REQUIRE(wt.readAt(0.3, nan, 2.0f) == wt.readAt(0.3, 0.0f, 2.0f));
    REQUIRE(wt.readAt(0.3, inf, 2.0f) == wt.readAt(0.3, 0.4f, 2.0f));
}

TEST_CASE("MultiShapeWavetable: forward and reversed reads alias only by interpolation images", "[multiwt][readat][antialias]")
{
    // Exactly periodic read at increment k/F (k odd): rectangular-window FFT,
    // harmonics in bins j·k.  The band limit (no table harmonic above
    // Nyquist) leaves interpolation images as the only alias source; their
    // energy, computed from the table actually played, bounds the measured
    // alias (WavetableAnalysis.h).  A read that picked its level from the
    // signed increment would play level 0 backwards (689 harmonics at 44.1
    // kHz): every harmonic above Nyquist/f folds, tens of dB over the bound.
    // A reversed read is the forward sequence mirrored in time, so its
    // magnitude spectrum — and alias — is the same (to float rounding).
    const int ks[] = {11, 93, 371, 1489, 5945, 11881}; // 7 Hz … 8 kHz
    for (bool xf : {false, true})
        for (float shape : {2.0f, 1.0f, 4.0f, 7.4f})
            for (int k : ks)
            {
                MultiShapeWavetable wt;
                wt.prepare(kSampleRate);
                wt.setMipmapCrossfade(xf);
                const float inc = static_cast<float>(k) / kFft;
                auto read = [&](double p, float i) { return wt.readAt(p, i, shape); };
                const auto table = wa::extractTable(read, kTable, inc);

                // Band limit: no harmonic of the played table above Nyquist.
                // Each level holds harmonics ≤ (sr/2)/bandEdge with f ≤ band
                // edge, so j·inc ≤ 1/2 for every non-zero j; what is left is
                // the rounding noise of the float table build.  Its sine
                // argument 2π·h·i/N is rounded in float, an error of ≈ u·2πh
                // rad (u = 2⁻²⁴) on a term of amplitude aₕ; for a 1/h series
                // the per-sample error RMS is ≈ 2πu·√(H/3)/peak = 3.7e-6
                // (H = 1024 harmonics, saw peak 1.85).  One DFT bin of such
                // noise has amplitude ≈ 2·rms/√N = 1.6e-7 (N = 2048), and the
                // largest of ≈ 1000 bins (Rayleigh, √(2 ln 1000) = 3.7×)
                // ≈ 6e-7 → 1e-6.  A harmonic actually left above Nyquist
                // would be the shape's own amplitude there.  The first
                // harmonic checked is never above h = 352 (k = 93: level 1
                // holds harmonics ≤ 344, Nyquist at h > 352), where the
                // weakest shape checked, Spectral (2/h², normalised by a peak
                // ≤ Σ 2/h² = 2.47) at morph weight 0.6 (shape 7.4), still has
                // ≥ 0.6·2/(352²·2.47) = 3.9e-6.
                const auto c = wa::harmonicAmplitudes(table);
                for (int j = 1; j < kTable / 2; ++j)
                    if (j * static_cast<double>(inc) > 0.5)
                        REQUIRE(c[static_cast<size_t>(j)] < 1e-6);

                std::vector<float> fwd(kFft), rev(kFft);
                for (int n = 0; n < kFft; ++n)
                {
                    const double ph = static_cast<double>(n) * k / kFft;
                    fwd[static_cast<size_t>(n)] = wt.readAt(ph, inc, shape);
                    rev[static_cast<size_t>(n)] = wt.readAt(-ph, -inc, shape);
                }
                const double bound = wa::aliasRatioBound(table, inc, kFft) + kRoundingFloor;
                const double aFwd = wa::measuredAliasRatio(fwd, k);
                const double aRev = wa::measuredAliasRatio(rev, k);
                INFO("xf " << xf << " shape " << shape << " k " << k << " fwd " << wa::toDb(aFwd)
                           << " rev " << wa::toDb(aRev) << " bound " << wa::toDb(bound));
                REQUIRE(aFwd <= bound);
                REQUIRE(aRev <= bound);
                // Mirror identity: rev[n] = fwd[−n], |X_rev(b)| = |X_fwd(b)|.
                // 0.01 dB (0.23 %) is far above float-rounding differences.
                REQUIRE(std::fabs(wa::toDb(aRev) - wa::toDb(aFwd)) < 0.01);
            }
}

TEST_CASE("MultiShapeWavetable: through-zero phase modulation stays band-limited", "[multiwt][readat][antialias]")
{
    // Pure phase modulation through zero: φ(n) = A·sin(2π n j/F), so the
    // increment swings between ±fmax and crosses zero twice per period.
    // The read is F-periodic with j periods: legitimate content sits on bins
    // that are multiples of j, folded content does not (j odd).
    //
    // Bound: at fm = j·sr/F = 2 Hz the read is locally a stationary read at
    // the instantaneous increment (PM sidebands reach only a few fm past the
    // instantaneous frequency, and the crossfade weight of a harmonic within
    // 10 Hz of Nyquist is ≤ 2·10/22050 → < −60 dB below its amplitude).  The
    // alias of a locally stationary signal is the power-weighted mean of the
    // local alias ratios, so it cannot exceed their maximum over the
    // increments visited — computed from the tables played (image energy,
    // no coherence: the PM read is not periodic in any table harmonic).
    const int j = 3;
    MultiShapeWavetable wt;
    wt.prepare(kSampleRate);
    wt.setMipmapCrossfade(true);
    for (float shape : {2.0f, 4.0f})
        for (double fmax : {1000.0, 3000.0, 8000.0})
        {
            const double incMax = fmax / kSampleRate;
            const double amp = incMax / (2.0 * M_PI * j / kFft);
            std::vector<float> y(kFft);
            for (int n = 0; n < kFft; ++n)
            {
                const double th = 2.0 * M_PI * n * j / kFft;
                y[static_cast<size_t>(n)] =
                    wt.readAt(amp * std::sin(th), static_cast<float>(incMax * std::cos(th)), shape);
            }
            double worst = 0.0;
            auto read = [&](double p, float i) { return wt.readAt(p, i, shape); };
            for (int i = 0; i <= 400; ++i)
            {
                const float inc = static_cast<float>(incMax * i / 400.0);
                worst = std::max(worst, wa::predictedAliasRatio(wa::extractTable(read, kTable, inc), inc));
            }
            const double measured = wa::measuredAliasRatio(y, j);
            INFO("shape " << shape << " fmax " << fmax << " measured " << wa::toDb(measured)
                          << " worst stationary " << wa::toDb(worst));
            REQUIRE(measured <= worst + kRoundingFloor);
        }
}

TEST_CASE("MultiShapeWavetable: mipmap crossfade leaves no spectral step at band edges", "[multiwt][readat]")
{
    // The table played at each increment, read back exactly (fraction 0),
    // gives the harmonic amplitudes as a function of the increment.  Across
    // each band edge b = 32·2^k Hz, compare b·(1 − ε) with b·(1 + ε).
    //
    // Crossfade: below the edge the blend is 2ε·T_k + (1 − 2ε)·T_k+1, above
    // it (1 − ε)·T_k+1 + ε·T_k+2 (or T_k+1 alone at the top level), so any
    // harmonic moves by ≤ ε·(2A + A + A) = 4εA, A = largest harmonic
    // amplitude of any table.  ε itself is off by the float rounding of
    // the increment and of |inc|·sr (relative u = 2⁻²⁴ each), so
    // 4(ε + 2u)A.  Each read rounds:
    // the shape morph a + f·(b − a) (3 roundings) and the level blend
    // (3 more) of values ≤ 1.05, ≤ 6.3u per sample on each side; a DFT
    // amplitude of an error ≤ E is ≤ 2E, so the two sides add ≤ 2·2·6.3u
    // = 25.2u.  The switch instead drops every harmonic above the next
    // level's limit at once: at least the amplitude of the first dropped
    // one.
    const double eps = 1e-5;
    for (float shape : {2.0f, 1.0f, 3.5f})
    {
        MultiShapeWavetable on, off;
        on.prepare(kSampleRate);
        off.prepare(kSampleRate);
        on.setMipmapCrossfade(true);
        for (int k = 0; k < MultiShapeWavetable::kMipmapLevels - 1; ++k)
        {
            const double edge = 32.0 * std::pow(2.0, k);
            const auto below = static_cast<float>(edge * (1.0 - eps) / kSampleRate);
            const auto above = static_cast<float>(edge * (1.0 + eps) / kSampleRate);
            auto readOn = [&](double p, float i) { return on.readAt(p, i, shape); };
            auto readOff = [&](double p, float i) { return off.readAt(p, i, shape); };
            const auto onLo = wa::harmonicAmplitudes(wa::extractTable(readOn, kTable, below));
            const auto onHi = wa::harmonicAmplitudes(wa::extractTable(readOn, kTable, above));
            const auto offLo = wa::harmonicAmplitudes(wa::extractTable(readOff, kTable, below));
            const auto offHi = wa::harmonicAmplitudes(wa::extractTable(readOff, kTable, above));
            double ampMax = 0.0, stepOn = 0.0, stepOff = 0.0;
            for (size_t h = 1; h < onLo.size(); ++h)
            {
                ampMax = std::max({ampMax, offLo[h], offHi[h]});
                stepOn = std::max(stepOn, std::fabs(onHi[h] - onLo[h]));
                stepOff = std::max(stepOff, std::fabs(offHi[h] - offLo[h]));
            }
            constexpr double u = 5.96e-8; // 2⁻²⁴
            const double bound = 4.0 * (eps + 2.0 * u) * ampMax + 25.2 * u;
            INFO("shape " << shape << " edge " << edge << " stepOn " << stepOn << " stepOff " << stepOff
                          << " bound " << bound);
            REQUIRE(stepOn <= bound);
            REQUIRE(stepOff > 10.0 * bound); // the switch's step is resolvable here
        }
    }
}

TEST_CASE("MultiShapeWavetable: process() with the crossfade off computes what it computed before readAt existed", "[multiwt][readat]")
{
    // Reference model: the process() body as it stood before readAt and the
    // crossfade were added (float phase, float index, level from the set
    // frequency, two lerps and a morph), running on the library's own
    // tables.  The tables are read back through readAt at sample points
    // (fraction 0) and integer shapes (morph weight 0), which return the
    // stored value exactly (x + 0·(y − x) = x), so the model is independent
    // of how the tables were built (libm) and the comparison is bit-exact.
    constexpr int N = MultiShapeWavetable::kTableSize;
    constexpr int S = MultiShapeWavetable::shapeCount();
    constexpr int L = MultiShapeWavetable::kMipmapLevels;
    for (float sr : {44100.0f, 48000.0f, 96000.0f})
    {
        MultiShapeWavetable probe;
        probe.prepare(sr);
        // Level k serves (16·2^k, 32·2^k] Hz: 0.75 × its band limit picks it.
        std::vector<float> tables(static_cast<size_t>(S) * L * N);
        auto at = [&](int s, int l, int i) -> float& {
            return tables[(static_cast<size_t>(s) * L + static_cast<size_t>(l)) * N + static_cast<size_t>(i)];
        };
        for (int l = 0; l < L; ++l)
        {
            const float inc = 0.75f * 32.0f * std::ldexp(1.0f, l) / sr;
            REQUIRE(MultiShapeWavetable::mipmapLevelFor(inc * sr) == l);
            for (int s = 0; s < S; ++s)
                for (int i = 0; i < N; ++i)
                    at(s, l, i) = probe.readAt(static_cast<double>(i) / N, inc, static_cast<float>(s));
        }

        // Frequencies: every band edge 32·2^k Hz and its float neighbours
        // (where the level switches), plus a spread across the range.
        std::vector<float> freqs;
        for (int k = 0; k < L; ++k)
        {
            const float edge = 32.0f * std::ldexp(1.0f, k);
            freqs.push_back(edge);
            freqs.push_back(std::nextafter(edge, 0.0f));
            freqs.push_back(std::nextafter(edge, 1e9f));
            // At these rates no frequency within 64 ulps of an edge has an
            // increment (f/sr)·sr that rounds across it (the round trip is
            // off by ≤ 1–2 ulps), so the level from the frequency (process)
            // and from the increment (readAt) agree at every frequency.
            float lo = edge, hi = edge;
            for (int u = 0; u < 64; ++u)
            {
                lo = std::nextafter(lo, 0.0f);
                hi = std::nextafter(hi, 1e9f);
                for (float f : {lo, hi})
                    REQUIRE(MultiShapeWavetable::mipmapLevelFor(f) == MultiShapeWavetable::mipmapLevelFor((f / sr) * sr));
            }
        }
        for (float f = 7.3f; f < sr * 0.5f; f *= 1.37f)
            freqs.push_back(f);

        for (float shapePos : {0.0f, 2.0f, 2.5f, 6.37f, 9.0f})
        {
            MultiShapeWavetable wt;
            wt.prepare(sr);
            wt.setShapePosition(shapePos);
            float phase = 0.0f; // the model's own state, as process() kept it
            for (float f : freqs)
            {
                wt.setFrequency(f);
                const float freqHz = wt.getFrequency();
                const float phaseInc = freqHz / sr;
                const int level = MultiShapeWavetable::mipmapLevelFor(freqHz);
                const float pos01 = wt.getShapePosition();
                const int idxA = static_cast<int>(pos01);
                const int idxB = std::min(idxA + 1, S - 1);
                const float frac = pos01 - static_cast<float>(idxA);
                for (int n = 0; n < 300; ++n)
                {
                    phase += phaseInc;
                    phase -= std::floor(phase);
                    const float pos = phase * static_cast<float>(N);
                    int i0 = static_cast<int>(pos);
                    if (i0 >= N) i0 = N - 1;
                    const int i1 = (i0 + 1) % N;
                    const float sf = pos - static_cast<float>(i0);
                    const float a = at(idxA, level, i0) + sf * (at(idxA, level, i1) - at(idxA, level, i0));
                    const float b = at(idxB, level, i0) + sf * (at(idxB, level, i1) - at(idxB, level, i0));
                    const float expected = a + frac * (b - a);
                    const float got = wt.process();
                    INFO("sr " << sr << " freq " << f << " shape " << shapePos << " n " << n);
                    REQUIRE(got == expected);
                }
            }
        }
    }
}

TEST_CASE("MultiShapeWavetable: frequency survives prepare() at a new rate", "[multiwt]")
{
    // prepare() resets the phase, so an instance set at 44.1 kHz and moved to
    // `rate` must run bit for bit like one set at `rate`: the increment is
    // the same float expression f / rate in both.  30 kHz is clamped at
    // 44.1 kHz but not at 96 kHz: the setting itself is kept, not its clamped
    // value, so it plays at 96 kHz as set there.
    for (float freq : {440.0f, 30000.0f})
        for (float rate : {96000.0f, 22050.0f})
        {
            MultiShapeWavetable moved;
            moved.prepare(44100.0f);
            moved.setFrequency(freq);
            MultiShapeWavetable fresh;
            fresh.prepare(rate);
            fresh.setFrequency(freq);
            moved.setShape(MultiShapeWavetable::Shape::Saw);
            fresh.setShape(MultiShapeWavetable::Shape::Saw);
            moved.prepare(rate);
            for (int i = 0; i < 2000; ++i)
            {
                INFO("freq " << freq << " rate " << rate << " sample " << i);
                REQUIRE(moved.process() == fresh.process());
                REQUIRE(moved.getPhase() == fresh.getPhase());
                if (i == 0)
                    REQUIRE(moved.getPhase() > 0.0f); // not vacuous: it runs
            }
            REQUIRE(moved.getFrequency() == fresh.getFrequency());
        }
}

TEST_CASE("MultiShapeWavetable: every shape sounds at every playback frequency", "[multiwt]")
{
    // Every table is peak-normalised to 1.  An N-sample table is a sum of at
    // most N/2 + 1 sinusoids (DC and Nyquist included), so by Cauchy-Schwarz
    // peak ≤ Σ|a_j| ≤ √(N/2 + 1)·√(Σ a_j²), and RMS² ≥ Σ a_j²/2 gives
    // RMS ≥ 1/√(N + 2) = 0.0221 for N = 2048, whatever the shape.  A shape
    // whose level holds no harmonic is 0 instead.
    const double floorRms = 1.0 / std::sqrt(kTable + 2.0);
    for (float sr : {8000.0f, 44100.0f, 48000.0f, 96000.0f})
    {
        MultiShapeWavetable wt;
        wt.prepare(sr);
        for (bool xf : {false, true})
        {
            wt.setMipmapCrossfade(xf);
            // Band edges 32·2^k Hz, 10 Hz and Nyquist.  The bound is for one
            // table; with the crossfade on, one level alone plays at an edge,
            // at 10 Hz (≤ 16) and above 8192 Hz, so Nyquist is left out where
            // it lies lower (8 kHz) and two levels are blended.
            std::vector<float> freqs{10.0f};
            if (!xf || 0.5f * sr > 8192.0f)
                freqs.push_back(0.5f * sr);
            for (float f = 32.0f; f < 0.5f * sr; f *= 2.0f)
                freqs.push_back(f);
            for (float f : freqs)
                for (int s = 0; s < MultiShapeWavetable::shapeCount(); ++s)
                {
                    const auto table = wa::extractTable(
                        [&](double p, float i) { return wt.readAt(p, i, static_cast<float>(s)); }, kTable, f / sr);
                    double sum = 0.0;
                    for (float v : table)
                        sum += static_cast<double>(v) * v;
                    INFO("sr " << sr << " xf " << xf << " freq " << f << " shape " << s);
                    REQUIRE(std::sqrt(sum / kTable) >= floorRms);
                }
        }
    }
}

TEST_CASE("MultiShapeWavetable: formant shapes are their fundamental above the formants", "[multiwt]")
{
    // The formants end at 2440 Hz (A) and 2410 Hz (O).  At the 2048 Hz level
    // only harmonic 1 lies near one (harmonic 2 is 1656 Hz = 13.8 standard
    // deviations up), so the shape is already a sine there; above, it stays
    // that sine instead of going silent.  Table error per sample: float
    // rounding of the sine and of its angle (≤ 2π·2⁻²⁴ = 3.7e-7) and the
    // normalisation (2⁻²⁴ twice), under 1e-6.
    for (float sr : {44100.0f, 96000.0f})
        for (float freq : {2048.0f, 2049.0f, 4096.0f, 9000.0f, 20000.0f})
            for (float shape : {8.0f, 9.0f})
            {
                MultiShapeWavetable wt;
                wt.prepare(sr);
                for (int i = 0; i < kTable; ++i)
                {
                    const double phase = static_cast<double>(i) / kTable;
                    INFO("sr " << sr << " freq " << freq << " shape " << shape << " i " << i);
                    REQUIRE_THAT(wt.readAt(phase, freq / sr, shape), WithinAbs(std::sin(2.0 * M_PI * phase), 1e-6));
                }
            }
}
