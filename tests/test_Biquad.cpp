#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Biquad.h>
#include <algorithm>
#include <cmath>
#include <vector>

using Catch::Matchers::WithinAbs;

static constexpr float kSampleRate = 44100.0f;

// Helper: generate a sine wave buffer.
static std::vector<float> makeSine(float freqHz, float sampleRate, int numSamples, float amplitude = 1.0f)
{
    std::vector<float> buf(static_cast<size_t>(numSamples));
    const float inc = freqHz / sampleRate;
    float phase = 0.0f;
    for (int i = 0; i < numSamples; ++i)
    {
        buf[static_cast<size_t>(i)] = amplitude * std::sin(2.0f * static_cast<float>(M_PI) * phase);
        phase += inc;
        phase -= std::floor(phase);
    }
    return buf;
}

// Helper: RMS level of a buffer.
static float rms(const std::vector<float>& buf)
{
    double sum = 0.0;
    for (auto s : buf)
        sum += static_cast<double>(s) * static_cast<double>(s);
    return static_cast<float>(std::sqrt(sum / static_cast<double>(buf.size())));
}

// Helper: process a buffer through a Biquad and return output.
static std::vector<float> processBuffer(ideath::Biquad& bq, const std::vector<float>& input)
{
    std::vector<float> output(input.size());
    for (size_t i = 0; i < input.size(); ++i)
        output[i] = bq.process(input[i]);
    return output;
}

TEST_CASE("Biquad: default state is passthrough", "[biquad]")
{
    ideath::Biquad bq;
    // Default coefficients: b0=1, rest=0 → output == input.
    REQUIRE_THAT(bq.process(0.5f), WithinAbs(0.5f, 1e-6f));
    REQUIRE_THAT(bq.process(-0.3f), WithinAbs(-0.3f, 1e-6f));
    REQUIRE_THAT(bq.process(0.0f), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("Biquad: reset clears state", "[biquad]")
{
    ideath::Biquad bq;
    bq.setLowpass(1000.0f, 0.707f, kSampleRate);
    // Feed some signal.
    for (int i = 0; i < 100; ++i)
        bq.process(1.0f);
    bq.reset();
    // After reset, first sample should not carry history.
    // Process a 0 — should output 0 (no ringing from state).
    REQUIRE_THAT(bq.process(0.0f), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("Biquad lowpass: attenuates high frequencies", "[biquad]")
{
    ideath::Biquad bq;
    bq.setLowpass(500.0f, 0.707f, kSampleRate);

    constexpr int N = 4096;

    // 100 Hz sine — should pass through mostly intact.
    auto low = makeSine(100.0f, kSampleRate, N);
    auto lowOut = processBuffer(bq, low);
    float lowRms = rms(lowOut);

    bq.reset();

    // 5000 Hz sine — should be heavily attenuated.
    auto high = makeSine(5000.0f, kSampleRate, N);
    auto highOut = processBuffer(bq, high);
    float highRms = rms(highOut);

    // 2nd-order Butterworth LP (Q=0.707) at fc=500Hz:
    // |H(f)|² = 1 / ((1−(f/fc)²)² + (f/(fc·Q))²)
    // At 100Hz (f/fc=0.2): |H| ≈ 0.999 ≈ −0.009 dB (deep passband).
    // At 5000Hz (f/fc=10): |H| ≈ 0.01 ≈ −40 dB (12 dB/oct × 3.32 octaves).
    // Expected ratio ≈ 40 dB. Threshold 35 dB allows 5 dB margin for the
    // transient in the 4096-sample window (filter settles in ~20 samples).
    float ratioDb = 20.0f * std::log10(lowRms / std::max(highRms, 1e-10f));
    REQUIRE(ratioDb > 35.0f);
}

TEST_CASE("Biquad highpass: attenuates low frequencies", "[biquad]")
{
    ideath::Biquad bq;
    bq.setHighpass(2000.0f, 0.707f, kSampleRate);

    constexpr int N = 4096;

    // 5000 Hz — should pass.
    auto high = makeSine(5000.0f, kSampleRate, N);
    auto highOut = processBuffer(bq, high);
    float highRms = rms(highOut);

    bq.reset();

    // 100 Hz — should be attenuated.
    auto low = makeSine(100.0f, kSampleRate, N);
    auto lowOut = processBuffer(bq, low);
    float lowRms = rms(lowOut);

    // 2nd-order Butterworth HP (Q=0.707) at fc=2000Hz:
    // |H(f)|² = (f/fc)⁴ / ((1−(f/fc)²)² + (f/(fc·Q))²)
    // At 5000Hz (f/fc=2.5): |H| ≈ 0.987 ≈ −0.11 dB.
    // At 100Hz (f/fc=0.05): |H| ≈ 0.0025 ≈ −52 dB.
    // Expected ratio ≈ 52 dB. Threshold 45 dB allows 7 dB margin.
    float ratioDb = 20.0f * std::log10(highRms / std::max(lowRms, 1e-10f));
    REQUIRE(ratioDb > 45.0f);
}

TEST_CASE("Biquad bandpass: passes center, attenuates edges", "[biquad]")
{
    ideath::Biquad bq;
    bq.setBandpass(1000.0f, 2.0f, kSampleRate);

    constexpr int N = 4096;

    // 1000 Hz — center, should pass.
    auto center = makeSine(1000.0f, kSampleRate, N);
    auto centerOut = processBuffer(bq, center);
    float centerRms = rms(centerOut);

    bq.reset();

    // 100 Hz — far below, should be attenuated.
    auto low = makeSine(100.0f, kSampleRate, N);
    auto lowOut = processBuffer(bq, low);
    float lowRms = rms(lowOut);

    bq.reset();

    // 10000 Hz — far above, should be attenuated.
    auto high = makeSine(10000.0f, kSampleRate, N);
    auto highOut = processBuffer(bq, high);
    float highRms = rms(highOut);

    // 2nd-order BPF (constant-skirt, RBJ) at fc=1000Hz, Q=2:
    // Analog prototype: |H(jω)|² = ω² / ((1−ω²)² + (ω/Q)²), ω = f/fc.
    // At center (ω=1): |H| = Q = 2 (+6 dB peak gain).
    // At 100Hz (ω=0.1): |H| ≈ 0.101 (−20 dB).
    // At 10000Hz (ω=10): |H| ≈ 0.101 (−20 dB, symmetric).
    // Ratio = 2/0.101 ≈ 20 = 26 dB. Threshold 20 dB allows 6 dB margin.
    float lowDb = 20.0f * std::log10(centerRms / std::max(lowRms, 1e-10f));
    float highDb = 20.0f * std::log10(centerRms / std::max(highRms, 1e-10f));
    REQUIRE(lowDb > 20.0f);
    REQUIRE(highDb > 20.0f);
}

TEST_CASE("Biquad: setCoefficients works", "[biquad]")
{
    ideath::Biquad bq;
    bq.setCoefficients(0.5f, 0.0f, 0.0f, 0.0f, 0.0f);
    // Should scale input by 0.5.
    REQUIRE_THAT(bq.process(1.0f), WithinAbs(0.5f, 1e-6f));
}

// --- Long-run stability ---

TEST_CASE("Biquad: long-run stability (10 seconds)", "[biquad]")
{
    ideath::Biquad bq;
    bq.setLowpass(1000.0f, 5.0f, kSampleRate);

    // 10 seconds of saw-like input. Tests denormal protection (DC offset
    // 1e-25 in process()) and coefficient stability over 441k samples.
    constexpr int N = 441000;
    for (int i = 0; i < N; ++i)
    {
        float input = (i % 2 == 0) ? 0.5f : -0.5f; // alternating, stresses feedback
        float s = bq.process(input);
        REQUIRE(std::isfinite(s));
    }
}

// --- Parameter boundary behavior ---

TEST_CASE("Biquad: cutoff at minimum (10 Hz) near-silences signal", "[biquad]")
{
    ideath::Biquad bq;
    // setLowpass clamps freq to [10, sr*0.45]. At 10 Hz LP, a 440 Hz
    // sine is 44× above cutoff → heavily attenuated.
    bq.setLowpass(10.0f, 0.707f, kSampleRate);

    constexpr int N = 4096;
    auto sig = makeSine(440.0f, kSampleRate, N);
    auto out = processBuffer(bq, sig);
    float outRms = rms(out);

    // |H(440/10)| = |H(44)| ≈ 1/44² ≈ 0.0005 (−66 dB). Signal nearly silent.
    REQUIRE(outRms < 0.01f);
}

TEST_CASE("Biquad: cutoff at Nyquist limit is near-passthrough", "[biquad]")
{
    ideath::Biquad bq;
    // setLowpass clamps to sr*0.45 = 19845 Hz. LP at Nyquist: everything passes.
    bq.setLowpass(22050.0f, 0.707f, kSampleRate);

    constexpr int N = 4096;
    auto sig = makeSine(440.0f, kSampleRate, N);
    float inRms = rms(sig);
    auto out = processBuffer(bq, sig);
    float outRms = rms(out);

    // 440 Hz through LP at ~19845 Hz: deep passband, gain ≈ 1.0.
    // Allow 0.5 dB loss for the transient.
    REQUIRE(outRms > inRms * 0.94f);
}

TEST_CASE("Biquad: minimum Q produces flat response", "[biquad]")
{
    ideath::Biquad bq;
    // setLowpass clamps Q to ≥0.01. At very low Q the filter is overdamped.
    bq.setLowpass(1000.0f, 0.01f, kSampleRate);

    constexpr int N = 4096;
    auto sig = makeSine(500.0f, kSampleRate, N);
    auto out = processBuffer(bq, sig);

    // At Q=0.01, the filter is extremely overdamped — nearly no resonance.
    // 500 Hz through LP 1000 Hz: in passband, should still pass (attenuated
    // due to overdamping but not silenced). Output must be finite.
    for (auto s : out)
        REQUIRE(std::isfinite(s));
    REQUIRE(rms(out) > 0.01f);
}

// --- Extreme parameter combinations ---

TEST_CASE("Biquad: high Q + high cutoff stays finite", "[biquad]")
{
    ideath::Biquad bq;
    bq.setLowpass(18000.0f, 50.0f, kSampleRate);

    constexpr int N = 44100;
    for (int i = 0; i < N; ++i)
    {
        float input = std::sin(2.0f * static_cast<float>(M_PI) * 440.0f
                               * static_cast<float>(i) / kSampleRate);
        float s = bq.process(input);
        REQUIRE(std::isfinite(s));
    }
}

TEST_CASE("Biquad: high Q + low cutoff stays finite", "[biquad]")
{
    ideath::Biquad bq;
    bq.setLowpass(20.0f, 50.0f, kSampleRate);

    constexpr int N = 44100;
    for (int i = 0; i < N; ++i)
    {
        float input = std::sin(2.0f * static_cast<float>(M_PI) * 440.0f
                               * static_cast<float>(i) / kSampleRate);
        float s = bq.process(input);
        REQUIRE(std::isfinite(s));
    }
}

TEST_CASE("Biquad: rapid coefficient changes stay stable", "[biquad]")
{
    // Simulates per-sample modulation: cutoff sweeps every sample.
    // This stresses the filter state with constantly changing coefficients.
    ideath::Biquad bq;

    constexpr int N = 44100;
    for (int i = 0; i < N; ++i)
    {
        float sweep = 200.0f + 4000.0f * (0.5f + 0.5f * std::sin(
            2.0f * static_cast<float>(M_PI) * 5.0f
            * static_cast<float>(i) / kSampleRate));
        bq.setLowpass(sweep, 5.0f, kSampleRate);

        float input = std::sin(2.0f * static_cast<float>(M_PI) * 440.0f
                               * static_cast<float>(i) / kSampleRate);
        float s = bq.process(input);
        REQUIRE(std::isfinite(s));
    }
}

// --- retuneBandpass -------------------------------------------------------

TEST_CASE("Biquad: retuneBandpass continues the ring at the new pole", "[biquad]")
{
    // An impulse, then silence: the ring is A·r^k·cos(φ + k·w).  A and φ are
    // read from two output samples under the old pole, and after the retune
    // the output is compared with gain·A·R^k·cos(φ + k·W) under the new one,
    // computed in double from the coefficients in use.
    //
    // Tolerance, relative to A: rounding the state (≤ 4 roundings of values
    // ≤ 2A) is an error of 4.8e−7·A in y, read through 1/sin(w); the filter
    // itself then rounds the state twice a sample, an error of
    // 2·2⁻²⁴·2A·√k/sin(w) over k samples (random signs).  For the lowest
    // pitch here, 100 Hz (sin w = 0.0142), and k = 1000 that is
    // 3.4e−5 + 5.3e−4 → 2e−3 is about 3.5 times the sum.  The quadratures
    // the filter carries equal A and φ to sin(w)/8Q²: 2.6e−4·A at 15 kHz,
    // Q 20, the lowest Q here.
    struct Tuning { float hz, q; };
    const Tuning tunings[] = {
        { 100.0f, 50.0f }, { 440.0f, 300.0f }, { 5000.0f, 1000.0f }, { 15000.0f, 20.0f },
    };
    for (const Tuning& from : tunings)
        for (const Tuning& to : tunings)
            for (const float gain : { 0.25f, 1.0f })
            {
                INFO(from.hz << " Hz Q " << from.q << " -> " << to.hz << " Hz Q " << to.q
                     << " gain " << gain);
                ideath::Biquad bq;
                bq.setBandpass(from.hz, from.q, kSampleRate);
                bq.process(from.q); // ring of about 1 whatever the Q
                for (int i = 0; i < 7; ++i)
                    bq.process(0.0f);

                ideath::Biquad ahead = bq;
                const double y0 = ahead.process(0.0f);
                const double y1 = ahead.process(0.0f);
                const double r = std::sqrt(static_cast<double>(bq.getA2()));
                const double w = std::acos(-bq.getA1() / (2.0 * r));
                const double quad = (y0 * std::cos(w) - y1 / r) / std::sin(w);
                const double level = std::hypot(y0, quad);
                const double phi = std::atan2(quad, y0);

                ideath::Biquad plain;
                plain.setBandpass(to.hz, to.q, kSampleRate);
                bq.retuneBandpass(to.hz, to.q, kSampleRate, gain);
                REQUIRE(bq.getB0() == plain.getB0());
                REQUIRE(bq.getB1() == plain.getB1());
                REQUIRE(bq.getB2() == plain.getB2());
                REQUIRE(bq.getA1() == plain.getA1());
                REQUIRE(bq.getA2() == plain.getA2());

                const double R = std::sqrt(static_cast<double>(bq.getA2()));
                const double W = std::acos(-bq.getA1() / (2.0 * R));
                double worst = 0.0;
                for (int k = 0; k < 1000; ++k)
                {
                    const double want = gain * level * std::pow(R, k) * std::cos(phi + k * W);
                    worst = std::max(worst, std::fabs(bq.process(0.0f) - want));
                }
                REQUIRE(level > 0.0);
                REQUIRE(worst < 2e-3 * level);
            }
}

TEST_CASE("Biquad: retuneBandpass leaves the state alone when nothing changes", "[biquad]")
{
    ideath::Biquad a;
    a.setBandpass(440.0f, 100.0f, kSampleRate);
    for (int i = 0; i < 50; ++i)
        a.process(i == 0 ? 100.0f : 0.0f);
    ideath::Biquad same = a, nan = a, infGain = a;
    const float kNaN = std::nanf("");

    same.retuneBandpass(440.0f, 100.0f, kSampleRate);
    // NaN arguments and a non-finite gain keep coefficients and state, also
    // when the other arguments ask for a change.
    nan.retuneBandpass(kNaN, 5.0f, kSampleRate, 0.5f);
    nan.retuneBandpass(880.0f, kNaN, kSampleRate, 0.5f);
    nan.retuneBandpass(880.0f, 5.0f, kNaN, 0.5f);
    nan.retuneBandpass(880.0f, 5.0f, kSampleRate, kNaN);
    infGain.retuneBandpass(880.0f, 5.0f, kSampleRate, INFINITY);

    // From rest it is setBandpass().
    ideath::Biquad rest, plain;
    rest.setBandpass(100.0f, 3.0f, kSampleRate);
    rest.retuneBandpass(440.0f, 100.0f, kSampleRate, 0.03f);
    plain.setBandpass(440.0f, 100.0f, kSampleRate);

    for (int i = 0; i < 1000; ++i)
    {
        const float y = a.process(0.0f);
        REQUIRE(same.process(0.0f) == y);
        REQUIRE(nan.process(0.0f) == y);
        REQUIRE(infGain.process(0.0f) == y);
        const float x = i == 0 ? 100.0f : 0.0f;
        REQUIRE(rest.process(x) == plain.process(x));
    }
}

TEST_CASE("Biquad: retuneBandpass at low Q adds no level", "[biquad]")
{
    // The poles meet at Q ½.  Just above it the ring is nearly (a + b·k)·r^k,
    // whose amplitude read as a cosine is unbounded; what may be carried is
    // the level the quadratures u, v hold.  For an impulse x into a resting
    // band-pass (h1 = 2c·b0/a0, h2 = (4c²/a0² − 2/a0)·b0) that is
    //   u = 2c·b0·x/a0,   v = 2·(s + 1/2Q)·b0·x/a0     (c, s = cos, sin w0),
    // and it only falls from there.  At Q < ½ v is dropped: the new ring
    // starts from the present output, |y0| at most.
    // The new filter's output is ≤ √(u² + v²): y[k] is u·cos − v·sin of a
    // turning angle times a decay.  Tolerance 1e−4: at 10 Hz the state's
    // rounding (≈ 4·2⁻²⁴ on y) reads 1/sin(w0) = 700 times larger in v.
    constexpr float kFrom = 1000.0f;
    for (const float qFrom : { 0.01f, 0.3f, 0.5f, 0.501f, 0.6f, 1.0f })
        for (const float qTo : { 0.01f, 0.3f, 0.5f, 0.501f, 1.0f, 200.0f })
            for (const float hz : { 10.0f, 200.0f, 1000.0f, 5000.0f })
            {
                INFO("Q " << qFrom << " -> " << qTo << " at " << hz << " Hz");
                ideath::Biquad bq;
                bq.setBandpass(kFrom, qFrom, kSampleRate);
                bq.process(1.0f);
                bq.process(0.0f);
                ideath::Biquad ahead = bq;
                const double y0 = std::fabs(ahead.process(0.0f));
                REQUIRE(y0 > 0.0);

                const double w0 = 2.0 * M_PI * kFrom / kSampleRate;
                const double invA0 = 0.5 * (1.0 + bq.getA2());
                const double level = qFrom < 0.5f
                    ? y0
                    : 2.0 * bq.getB0() * invA0
                          * std::hypot(std::cos(w0), std::sin(w0) + 0.5 / qFrom);

                bq.retuneBandpass(hz, qTo, kSampleRate);
                double peak = 0.0;
                for (int i = 0; i < 44100; ++i)
                    peak = std::max(peak, std::fabs(static_cast<double>(bq.process(0.0f))));
                REQUIRE(peak <= level * (1.0 + 1e-4));
            }
}
