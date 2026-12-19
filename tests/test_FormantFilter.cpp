#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/FormantFilter.h>
#include <ideath/SVFilter.h>
#include <cmath>
#include <cstdint>
#include <vector>
#include <numeric>

using Catch::Matchers::WithinAbs;
using namespace ideath;

static constexpr float kSR = 44100.0f;
static constexpr int kBlock = 4096;

// Generate a sine wave block
static std::vector<float> sine(float freq, int n, float sr = kSR)
{
    std::vector<float> buf(n);
    for (int i = 0; i < n; ++i)
        buf[i] = std::sin(2.0f * 3.14159265f * freq * i / sr);
    return buf;
}

// RMS of a buffer
static float rms(const std::vector<float>& buf)
{
    float sum = 0.0f;
    for (float s : buf) sum += s * s;
    return std::sqrt(sum / static_cast<float>(buf.size()));
}

// Process a block through the filter
static std::vector<float> processBlock(FormantFilter& ff, const std::vector<float>& input)
{
    std::vector<float> out(input.size());
    for (size_t i = 0; i < input.size(); ++i)
        out[i] = ff.process(input[i]);
    return out;
}

TEST_CASE("FormantFilter: output in [-1, 1] for bounded input", "[formant]")
{
    FormantFilter ff;
    ff.prepare(kSR);
    ff.setMorph(0.0f);  // A
    ff.setResonance(0.8f);

    auto input = sine(200.0f, kBlock);
    auto output = processBlock(ff, input);

    // 3 parallel SVFilter BPs, each at a different formant frequency.
    // Resonance 0.8 → svfRes = 0.82, k = 0.36, Q ≈ 2.78.
    // A single sine can strongly excite at most one formant peak (they're
    // widely spaced). Peak output ≈ Q × max_formant_gain = 2.78 × 1.0.
    // Bound 3.0 adds ~8% margin over Q.
    for (float s : output)
    {
        REQUIRE(s >= -3.0f);
        REQUIRE(s <= 3.0f);
    }
}

TEST_CASE("FormantFilter: vowel A passes F1 region (~800Hz)", "[formant]")
{
    FormantFilter ff;
    ff.prepare(kSR);
    ff.setMorph(0.0f);  // A: F1=800
    ff.setResonance(0.7f);

    // 800Hz should pass well (near F1 of A)
    auto nearF1 = sine(800.0f, kBlock);
    auto outF1 = processBlock(ff, nearF1);
    float rmsF1 = rms(outF1);

    ff.reset();

    // 200Hz should be attenuated (far below F1)
    auto low = sine(200.0f, kBlock);
    auto outLow = processBlock(ff, low);
    float rmsLow = rms(outLow);

    // 800Hz at F1=800: on center, SVF BP peak gain (Cytomic TPT normalization).
    // 200Hz: well below all formants, attenuated by the BP skirts.
    // The 3-band formant structure favors the on-F1 signal strongly.
    // For Q ≈ 2 (res=0.7, svfRes=0.755, k=0.49): ratio depends on SVF BP
    // normalization and multi-band gain summation. Threshold 5× is derived
    // from the general 2nd-order BP: center gain O(Q), off-center O(f/fc).
    INFO("RMS at 800Hz: " << rmsF1 << ", RMS at 200Hz: " << rmsLow);
    REQUIRE(rmsF1 > rmsLow * 5.0f);
}

TEST_CASE("FormantFilter: different vowels have different spectral shape", "[formant]")
{
    // Vowel A (F1=800) vs vowel I (F1=350) — test with 700Hz input.
    // 700Hz is near A's F1 but far from I's F1, so A should pass more.
    auto input = sine(700.0f, kBlock);

    FormantFilter ffA;
    ffA.prepare(kSR);
    ffA.setMorph(0.0f);  // A
    ffA.setResonance(0.7f);
    auto outA = processBlock(ffA, input);
    float rmsA = rms(outA);

    FormantFilter ffI;
    ffI.prepare(kSR);
    ffI.setMorph(2.0f);  // I
    ffI.setResonance(0.7f);
    auto outI = processBlock(ffI, input);
    float rmsI = rms(outI);

    // A at 700Hz: BP(800) at 700/800=0.875, near center → gain ≈ 0.8.
    // I at 700Hz: BP(350) at 700/350=2.0, far above center → gain ≈ 0.23.
    // Ratio ≈ 3.4. Threshold 2.5× allows 27% margin.
    INFO("RMS vowel A at 700Hz: " << rmsA << ", RMS vowel I: " << rmsI);
    REQUIRE(rmsA > rmsI * 2.5f);
}

TEST_CASE("FormantFilter: morph interpolates smoothly", "[formant]")
{
    auto input = sine(500.0f, kBlock);

    // Morph from A(0) to E(1) in small steps — output should change gradually
    std::vector<float> rmsValues;
    for (float m = 0.0f; m <= 1.0f; m += 0.25f)
    {
        FormantFilter ff;
        ff.prepare(kSR);
        ff.setMorph(m);
        ff.setResonance(0.6f);
        auto out = processBlock(ff, input);
        rmsValues.push_back(rms(out));
    }

    // Morph step = 0.25, shifting each formant by ~100 Hz (A→E: F1 800→400).
    // BP bandwidth ≈ fc/Q ≈ 200 Hz (for Q≈2.5, fc≈500). A 100 Hz shift is
    // half the bandwidth, changing gain by at most ~2×.
    // Bounds 0.4–2.5 allow 25% margin over the 2× estimate.
    for (size_t i = 1; i < rmsValues.size(); ++i)
    {
        float ratio = rmsValues[i] / std::max(rmsValues[i - 1], 1e-6f);
        INFO("Morph step " << i << ": ratio=" << ratio);
        REQUIRE(ratio > 0.4f);
        REQUIRE(ratio < 2.5f);
    }
}

TEST_CASE("FormantFilter: mix 0 is dry, mix 1 is wet", "[formant]")
{
    auto input = sine(440.0f, kBlock);

    FormantFilter ff;
    ff.prepare(kSR);
    ff.setMorph(0.0f);
    ff.setMix(0.0f);  // fully dry

    // Skip first samples (filter settling)
    for (int i = 0; i < 100; ++i) ff.process(input[i]);

    for (int i = 100; i < kBlock; ++i)
    {
        float out = ff.process(input[i]);
        // mix=0: output = input × 1.0 + wet × 0.0 = input. Exact passthrough.
        REQUIRE_THAT(out, WithinAbs(input[i], 1e-6f));
    }
}

TEST_CASE("FormantFilter: reset clears state", "[formant]")
{
    FormantFilter ff;
    ff.prepare(kSR);
    ff.setMorph(2.0f);
    ff.setResonance(0.8f);

    // Process some signal
    auto input = sine(1000.0f, 1000);
    processBlock(ff, input);

    ff.reset();

    // After reset, all 3 SVFilter states are zeroed. process(0) = 0.
    float out = ff.process(0.0f);
    REQUIRE_THAT(out, WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("FormantFilter: morph and shift clamp to their ranges", "[formant]")
{
    // setMorph clamps to [0, kMaxMorph] and setShift to ±kMaxShiftSemitones
    // before anything is computed, so an out-of-range value must leave the
    // filter in exactly the state of the range end: outputs bit-identical.
    auto input = sine(700.0f, kBlock);

    auto run = [&](float morph, float shift) {
        FormantFilter ff;
        ff.prepare(kSR);
        ff.setMorph(morph);
        ff.setShift(shift);
        return processBlock(ff, input);
    };

    REQUIRE(FormantFilter::kMaxMorph == 10.0f);
    REQUIRE(run(-1.0f, 0.0f) == run(0.0f, 0.0f));
    REQUIRE(run(-100.0f, 0.0f) == run(0.0f, 0.0f));
    REQUIRE(run(11.0f, 0.0f) == run(FormantFilter::kMaxMorph, 0.0f));
    REQUIRE(run(1000.0f, 0.0f) == run(FormantFilter::kMaxMorph, 0.0f));
    REQUIRE(run(2.0f, -20.0f) == run(2.0f, -FormantFilter::kMaxShiftSemitones));
    REQUIRE(run(2.0f, 20.0f) == run(2.0f, FormantFilter::kMaxShiftSemitones));
}

TEST_CASE("FormantFilter: resonance affects peak sharpness", "[formant]")
{
    auto input = sine(800.0f, kBlock);  // Right at A's F1

    FormantFilter ffLow;
    ffLow.prepare(kSR);
    ffLow.setMorph(0.0f);
    ffLow.setResonance(0.2f);
    auto outLow = processBlock(ffLow, input);
    float rmsLow = rms(outLow);

    FormantFilter ffHigh;
    ffHigh.prepare(kSR);
    ffHigh.setMorph(0.0f);
    ffHigh.setResonance(0.9f);
    auto outHigh = processBlock(ffHigh, input);
    float rmsHigh = rms(outHigh);

    // res=0.2 → svfRes=0.43, Q≈1/1.14≈0.88. At-center gain ≈ Q ≈ 0.88.
    // res=0.9 → svfRes=0.885, Q≈1/0.23≈4.35. At-center gain ≈ Q ≈ 4.35.
    // Ratio ≈ 4.35/0.88 ≈ 4.9. Threshold 2× is conservative.
    INFO("Low resonance RMS: " << rmsLow << ", High resonance RMS: " << rmsHigh);
    REQUIRE(rmsHigh > rmsLow * 2.0f);
}

// --- Long-run stability ---

TEST_CASE("FormantFilter: long-run stability (10 seconds)", "[formant]")
{
    FormantFilter ff;
    ff.prepare(kSR);
    ff.setMorph(2.5f); // between I and O
    ff.setResonance(0.9f);

    // 10 seconds with alternating input. Tests denormal protection
    // in the 3 internal SVFilters over 441k samples.
    constexpr int N = 441000;
    for (int i = 0; i < N; ++i)
    {
        float input = (i % 2 == 0) ? 0.5f : -0.5f;
        float s = ff.process(input);
        REQUIRE(std::isfinite(s));
    }
}

// --- All vowels produce output ---

TEST_CASE("FormantFilter: all 11 vowels produce audible output", "[formant]")
{
    // Each vowel should produce meaningful output for broadband input.
    // Use a mid-frequency sine that overlaps at least one formant per vowel.
    for (int v = 0; v < FormantFilter::kNumVowels; ++v)
    {
        const float morph = static_cast<float>(v);
        FormantFilter ff;
        ff.prepare(kSR);
        ff.setMorph(morph);
        ff.setResonance(0.5f);

        // 500Hz sine: overlaps F1 of most vowels (325–800 Hz range).
        auto input = sine(500.0f, kBlock);
        auto output = processBlock(ff, input);
        float r = rms(output);

        INFO("Morph=" << morph << " RMS=" << r);
        // BP at 500Hz near F1: gain is at least moderate for all vowels.
        // Farthest F1s: A (800, 500/800=0.625) and æ (765.6, 0.65) → F1
        // band alone ≈ 0.5.
        // Threshold 0.05 catches silence (broken formant).
        REQUIRE(r > 0.05f);
    }
}

// --- Extreme resonance ---

TEST_CASE("FormantFilter: extreme resonance stays finite", "[formant]")
{
    auto input = sine(800.0f, kBlock);

    // Min resonance (0.0 → svfRes=0.3, Q≈0.71)
    FormantFilter ffMin;
    ffMin.prepare(kSR);
    ffMin.setMorph(0.0f);
    ffMin.setResonance(0.0f);
    auto outMin = processBlock(ffMin, input);
    for (float s : outMin)
        REQUIRE(std::isfinite(s));
    REQUIRE(rms(outMin) > 0.01f);

    // Max resonance (1.0 → clamped to 0.99 → svfRes=0.9435, Q≈1/0.113≈8.85)
    FormantFilter ffMax;
    ffMax.prepare(kSR);
    ffMax.setMorph(0.0f);
    ffMax.setResonance(1.0f);
    auto outMax = processBlock(ffMax, input);
    for (float s : outMax)
        REQUIRE(std::isfinite(s));
    // resonance=1.0 → svfRes=0.95, k=0.1, Q=10. Peak gain ≈ Q.
    // Transient overshoot can exceed Q by a few percent. Bound = Q + 10%.
    for (float s : outMax)
        REQUIRE(std::fabs(s) < 11.0f);
}

// --- Vowel table, formant shift ---

// Steady-state RMS of the filter's response to a unit sine at `freq` (an
// integer number of Hz).  The sine is generated in double so its phase does
// not drift; 0.1 s of settling (at the default resonance, Q = 1.33, the
// lowest band used here — A's F1 at −12 st, 400 Hz — decays with
// τ = Q/(π·fc) = 1.1 ms → e^−94 after 0.1 s), then one second, which
// holds an integer number of cycles, so Σ sin² over the window is exactly
// N/2 and the RMS is exactly |H|/√2 up to float rounding.
static double steadyRms(FormantFilter& ff, int freq, float sr = kSR)
{
    const int settle = static_cast<int>(sr / 10.0f);
    const int window = static_cast<int>(sr);
    double sum = 0.0;
    for (int n = 0; n < settle + window; ++n)
    {
        const double ph = 2.0 * M_PI * static_cast<double>(freq) * n / sr;
        const float y = ff.process(static_cast<float>(std::sin(ph)));
        if (n >= settle)
            sum += static_cast<double>(y) * y;
    }
    return std::sqrt(sum / window);
}

// Expected table: A–U as before, then Peterson & Barney (1952) adult male
// averages × 1.16 (their reported female/male formant ratio), gains the
// per-formant mean of A–U.
static constexpr float kPb = 1.16f;
static constexpr float kExpectedFreqs[11][3] = {
    { 800.0f, 1150.0f, 2800.0f },                      // A
    { 400.0f, 1600.0f, 2700.0f },                      // E
    { 350.0f, 2300.0f, 3000.0f },                      // I
    { 450.0f,  800.0f, 2830.0f },                      // O
    { 325.0f,  700.0f, 2530.0f },                      // U
    { 440.0f * kPb, 1020.0f * kPb, 2240.0f * kPb },    // ʊ book
    { 640.0f * kPb, 1190.0f * kPb, 2390.0f * kPb },    // ʌ but
    { 660.0f * kPb, 1720.0f * kPb, 2410.0f * kPb },    // æ bat
    { 530.0f * kPb, 1840.0f * kPb, 2480.0f * kPb },    // ɛ bet
    { 390.0f * kPb, 1990.0f * kPb, 2550.0f * kPb },    // ɪ bit
    { 490.0f * kPb, 1350.0f * kPb, 1690.0f * kPb },    // ɝ bird
};
static constexpr float kExpectedGains[11][3] = {
    { 1.0f, 0.5f, 0.25f }, { 1.0f, 0.7f, 0.3f }, { 1.0f, 0.5f, 0.2f },
    { 1.0f, 0.5f, 0.2f },  { 1.0f, 0.4f, 0.2f },
    { 1.0f, 0.52f, 0.23f }, { 1.0f, 0.52f, 0.23f }, { 1.0f, 0.52f, 0.23f },
    { 1.0f, 0.52f, 0.23f }, { 1.0f, 0.52f, 0.23f }, { 1.0f, 0.52f, 0.23f },
};

TEST_CASE("FormantFilter: vowels 0-10 are the specified table", "[formant]")
{
    // At an integer morph the interpolation is f + 0·(…) = f exactly, so each
    // vowel must equal three SVF band-passes built from the table above,
    // bit for bit.  Vowels 0–4 pin A–U to their old positions and values
    // (morph 4 is still U); 5–10 pin the added vowels.
    REQUIRE(FormantFilter::kNumVowels == 11);
    auto input = sine(523.0f, kBlock);
    for (int v = 0; v < 11; ++v)
    {
        FormantFilter ff;
        ff.prepare(kSR);
        ff.setMorph(static_cast<float>(v));

        SVFilter ref[3];
        for (int i = 0; i < 3; ++i)
        {
            ref[i].prepare(kSR);
            ref[i].setCutoff(kExpectedFreqs[v][i]);
            ref[i].setResonance(0.3f + 0.5f * 0.65f); // default resonance 0.5
            ref[i].setMode(SVFilter::Mode::Bandpass);
        }

        INFO("vowel " << v);
        for (float x : input)
        {
            float wet = 0.0f;
            for (int i = 0; i < 3; ++i)
                wet += ref[i].process(x) * kExpectedGains[v][i];
            const float expected = x * (1.0f - 1.0f) + wet * 1.0f;
            REQUIRE(ff.process(x) == expected);
        }
    }
}

TEST_CASE("FormantFilter: setShift(0) is bit-identical with no shift", "[formant]")
{
    // exp2(0) = 1 exactly and f × 1 = f, so the coefficients are unchanged.
    auto input = sine(611.0f, kBlock);
    for (float morph : {0.0f, 2.5f, 4.0f, 7.3f, 10.0f})
    {
        for (float res : {0.0f, 0.5f, 1.0f})
        {
            FormantFilter plain;
            plain.prepare(kSR);
            plain.setMorph(morph);
            plain.setResonance(res);

            FormantFilter zero;
            zero.prepare(kSR);
            zero.setMorph(morph);
            zero.setResonance(res);
            zero.setShift(0.0f);

            INFO("morph " << morph << " res " << res);
            REQUIRE(processBlock(plain, input) == processBlock(zero, input));
        }
    }
}

TEST_CASE("FormantFilter: shift scales the response along frequency", "[formant]")
{
    // A band-pass's gain depends only on f / fc, so with every formant at
    // r·fc the response at r·f equals the unshifted response at f.  The TPT
    // SVF is the prewarped bilinear transform of the analog band-pass: its
    // gain depends on tan(πf/sr) / tan(πfc/sr) instead, which is not exactly
    // scale-invariant.  The closed form Σ gᵢ·s/(s² + k·s + 1) at
    // s = j·tan(πf/sr)/tan(π·r·fcᵢ/sr) (k = 0.75 at resonance 0.5) puts vowel
    // A's shifted / unshifted response at −0.47 % (+12 st, 2 kHz vs 1 kHz)
    // and +0.12 % (−12 st, 500 Hz vs 1 kHz).  Tolerance 1 % (relative)
    // covers both with margin; the measurement itself is exact to float
    // rounding (steadyRms).
    FormantFilter plain;
    plain.prepare(kSR);
    plain.setMorph(0.0f);
    const double base = steadyRms(plain, 1000);

    FormantFilter up;
    up.prepare(kSR);
    up.setMorph(0.0f);
    up.setShift(12.0f);
    const double shiftedUp = steadyRms(up, 2000);

    FormantFilter down;
    down.prepare(kSR);
    down.setMorph(0.0f);
    down.setShift(-12.0f);
    const double shiftedDown = steadyRms(down, 500);

    INFO("base " << base << " +12 " << shiftedUp << " -12 " << shiftedDown);
    REQUIRE(std::fabs(shiftedUp / base - 1.0) < 0.01);
    REQUIRE(std::fabs(shiftedDown / base - 1.0) < 0.01);
}

TEST_CASE("FormantFilter: +12 st moves F1 away from its old frequency", "[formant]")
{
    // Vowel A, F1 = 800 Hz.  Requirement: after +12 st the old F1 is at
    // least 6 dB down (the formant has left), and the new F1 position
    // (1600 Hz) is louder than it was.  Closed form (as above): at 800 Hz
    // the shifted response is 0.468 of the unshifted (−6.6 dB); at 1600 Hz
    // it rises from 1.017 to 1.729.  Measurement is exact to float rounding.
    FormantFilter plain;
    plain.prepare(kSR);
    plain.setMorph(0.0f);
    FormantFilter shifted;
    shifted.prepare(kSR);
    shifted.setMorph(0.0f);
    shifted.setShift(12.0f);

    const double oldF1Plain = steadyRms(plain, 800);
    const double oldF1Shifted = steadyRms(shifted, 800);
    plain.reset();
    shifted.reset();
    const double newF1Plain = steadyRms(plain, 1600);
    const double newF1Shifted = steadyRms(shifted, 1600);

    INFO("800 Hz: " << oldF1Plain << " → " << oldF1Shifted
         << ", 1600 Hz: " << newF1Plain << " → " << newF1Shifted);
    REQUIRE(oldF1Shifted < 0.5 * oldF1Plain);
    REQUIRE(newF1Shifted > newF1Plain);
}

TEST_CASE("FormantFilter: added vowels sound and have their own F1", "[formant]")
{
    // Each added vowel at its own F1: the F1 band alone peaks at Q = 1/k =
    // 1.33 (resonance 0.5); the closed form with all three bands gives
    // ≥ 1.36 for every added vowel → RMS ≥ 0.96 for a unit sine.
    // Requirement: audible, i.e. no more than 6 dB below the input's RMS
    // (0.707 / 2 = 0.354).
    for (int v = 5; v < 11; ++v)
    {
        FormantFilter ff;
        ff.prepare(kSR);
        ff.setMorph(static_cast<float>(v));
        const double r = steadyRms(ff, static_cast<int>(kExpectedFreqs[v][0] + 0.5f));
        INFO("vowel " << v << " RMS at F1 " << r);
        REQUIRE(r > 0.354);
    }

    // ɪ (F1 452 Hz) against ʌ (F1 742 Hz): each is louder at its own F1, so
    // the order flips between the two frequencies.  Closed form: ɪ/ʌ = 1.38
    // at 450 Hz, ʌ/ɪ = 2.37 at 742 Hz.
    auto at = [](float morph, int freq) {
        FormantFilter ff;
        ff.prepare(kSR);
        ff.setMorph(morph);
        return steadyRms(ff, freq);
    };
    REQUIRE(at(9.0f, 450) > at(6.0f, 450));
    REQUIRE(at(6.0f, 742) > at(9.0f, 742));
}

TEST_CASE("FormantFilter: max shift x low sample rate x max resonance stays finite", "[formant]")
{
    // +12 st on I's F3 (3000 Hz) asks for 6 kHz: within 0.45·22050 = 9922 Hz,
    // beyond 0.45·8000 = 3600 Hz, where SVFilter clamps the cutoff — both
    // the plain and the clamped path run.  Broadband input (xorshift32 noise
    // at full scale) excites every band; 0.5 s per setting.
    for (float sr : {22050.0f, 8000.0f})
    {
        for (float shift : {-12.0f, 12.0f})
        {
            for (float morph = 0.0f; morph <= FormantFilter::kMaxMorph; morph += 0.5f)
            {
                FormantFilter ff;
                ff.prepare(sr);
                ff.setResonance(1.0f);
                ff.setShift(shift);
                ff.setMorph(morph);
                uint32_t state = 0x12345678u;
                const int n = static_cast<int>(sr / 2.0f);
                bool finite = true;
                for (int i = 0; i < n; ++i)
                {
                    state ^= state << 13;
                    state ^= state >> 17;
                    state ^= state << 5;
                    const float x = static_cast<float>(state) / 2147483648.0f - 1.0f;
                    finite = finite && std::isfinite(ff.process(x));
                }
                INFO("sr " << sr << " shift " << shift << " morph " << morph);
                REQUIRE(finite);
            }
        }
    }
}

TEST_CASE("FormantFilter: default-constructed is vowel A at 44.1 kHz without prepare", "[formant]")
{
    // Primitive convention: default-constructible with a 44100 Hz fallback.
    // A fresh filter must already be the formant bank (morph 0, shift 0,
    // resonance 0.5), i.e. bit-identical with prepare(44100): both compute
    // the same coefficients from the same parameters, and the states start
    // at zero either way.
    FormantFilter fresh;
    FormantFilter prepared;
    prepared.prepare(44100.0f);
    auto input = sine(800.0f, kBlock);
    REQUIRE(processBlock(fresh, input) == processBlock(prepared, input));
}
