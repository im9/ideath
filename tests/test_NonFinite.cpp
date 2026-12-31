// Non-finite arguments and samples: the library-wide contract.
//
// Callers are not expected to pass NaN or ±inf, and the output while they do
// is unspecified.  What every primitive guarantees (src/NonFinite.h):
//  1. A setter given NaN keeps its previous value: the instance stays
//     bit-identical to a twin that never saw the call.
//  2. After a non-finite value (NaN, +inf or −inf) to a setter, a valid
//     value brings the output back to finite: nothing non-finite is left in
//     the state.
//  3. prepare(NaN) keeps the previous rate (bit-identical to a twin prepared
//     again at that rate).  prepare() at 0, at a negative rate, at ±inf or
//     outside [8 kHz, 1536 kHz] runs at the rate clamped into that span with
//     finite output, and so does a later valid prepare().
//  4. A non-finite input sample acts as silence: bit-identical to a twin fed
//     0 there.  The primitives without feedback state, and the dry part of
//     the effects with a mix, pass it to the output instead and must match
//     the twin again `settle` samples after it.
// Output computed while a value is non-finite may sit in an output FIR (the
// 2× halfband) or a delay for `settle` samples; (2) is checked after them.
//
// Every comparison here is exact (bit equality, or finiteness), so no
// tolerance is involved.  Built with -fsanitize=undefined,float-cast-overflow
// these tests also check that no non-finite value reaches a float→int
// conversion on any of these paths.

#include <catch2/catch_test_macros.hpp>

#include <ideath/AllpassFilter.h>
#include <ideath/BandlimitedNoise.h>
#include <ideath/Biquad.h>
#include <ideath/BitCrusher.h>
#include <ideath/BowedString.h>
#include <ideath/Chorus.h>
#include <ideath/CombFilter.h>
#include <ideath/Compressor.h>
#include <ideath/Crossover.h>
#include <ideath/DXFMSynth.h>
#include <ideath/DelayLine.h>
#include <ideath/Distortion.h>
#include <ideath/Envelope.h>
#include <ideath/FMSynth.h>
#include <ideath/FeedbackBuffer.h>
#include <ideath/FormantFilter.h>
#include <ideath/FunctionGenerator.h>
#include <ideath/GranularProcessor.h>
#include <ideath/HallReverb.h>
#include <ideath/HarmonicOscillator.h>
#include <ideath/HarmonicWavetable.h>
#include <ideath/KarplusStrong.h>
#include <ideath/LFO.h>
#include <ideath/LowPassGate.h>
#include <ideath/LowPassGateVoice.h>
#include <ideath/MatrixFM.h>
#include <ideath/MatrixSynth.h>
#include <ideath/ModalResonator.h>
#include <ideath/MultiShapeWavetable.h>
#include <ideath/MultibandDynamics.h>
#include <ideath/Oscillator.h>
#include <ideath/PeakLimiter.h>
#include <ideath/Phaser.h>
#include <ideath/Polyphony.h>
#include <ideath/Portamento.h>
#include <ideath/Reverb.h>
#include <ideath/ReverbTank.h>
#include <ideath/SVFilter.h>
#include <ideath/Saturation.h>
#include <ideath/ShimmerReverb.h>
#include <ideath/SpringReverb.h>
#include <ideath/TapeDelay.h>
#include <ideath/UnisonOscillator.h>
#include <ideath/Voice.h>
#include <ideath/Wavefolder.h>
#include <ideath/Waveshaper.h>
#include <ideath/Wavetable.h>
#include <ideath/WavetableBank.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace ideath;

namespace {

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
constexpr float kInf = std::numeric_limits<float>::infinity();
constexpr float kSr = 44100.0f;

// Samples run before the value under test, so every state (envelopes,
// delay lines, reverb tails, glides) holds signal; and samples compared
// after it — 4096 at 44.1 kHz is 93 ms, longer than any delay, glide or
// grain the rigs below configure, so a value that leaked into a state is
// read back inside the window.
constexpr int kWarm = 512;
constexpr int kRun = 4096;

// Input signal: a 220 Hz sine at −6 dBFS, inside every primitive's input range.
float signal(int i)
{
    return 0.5f * std::sin(6.2831853f * 220.0f * static_cast<float>(i) / kSr);
}

using Out = std::array<float, 3>;

template <class P>
struct Setter
{
    std::string name;
    std::function<void(P&, float)> set;
    float valid;
};

template <class P>
struct Rig
{
    std::string name;
    std::function<void(P&, float)> prepare;  // empty: the primitive has none
    std::function<void(P&)> configure;       // parameters, after prepare
    std::function<void(P&)> start;           // notes / transport, after configure and after every prepare
    std::function<Out(P&, float)> step;      // one sample; sources ignore the input
    std::vector<Setter<P>> setters;
    bool hasInput = false;
    int settle = -1;                         // -1: input acts as silence at once
    std::function<void(P&)> afterSet;        // e.g. a note start that applies staged values
};

template <class P>
std::unique_ptr<P> make(const Rig<P>& r, float rate = kSr)
{
    auto p = std::make_unique<P>();
    if (r.prepare) r.prepare(*p, rate);
    if (r.configure) r.configure(*p);
    if (r.start) r.start(*p);
    return p;
}

template <class P>
void run(const Rig<P>& r, P& p, int from, int n)
{
    for (int i = 0; i < n; ++i)
        r.step(p, signal(from + i));
}

// The first sample (from `from`) where a and b differ, or -1.
template <class P>
int firstDifference(const Rig<P>& r, P& a, P& b, int from, int n)
{
    int first = -1;
    for (int i = 0; i < n; ++i)
    {
        const Out oa = r.step(a, signal(from + i));
        const Out ob = r.step(b, signal(from + i));
        for (int k = 0; k < 3; ++k)
            if (first < 0 && !(oa[k] == ob[k])) // NaN never compares equal
                first = i;
    }
    return first;
}

template <class P>
int firstNonFinite(const Rig<P>& r, P& p, int from, int n)
{
    int first = -1;
    for (int i = 0; i < n; ++i)
    {
        const Out o = r.step(p, signal(from + i));
        for (float v : o)
            if (first < 0 && !std::isfinite(v))
                first = i;
    }
    return first;
}

template <class P>
void checkSettersKeepTheirValueOnNaN(const Rig<P>& r)
{
    for (const auto& s : r.setters)
    {
        INFO(r.name << "." << s.name << "(NaN)");
        auto a = make(r), b = make(r);
        run(r, *a, 0, kWarm);
        run(r, *b, 0, kWarm);
        s.set(*a, s.valid);
        s.set(*b, s.valid);
        s.set(*a, kNaN);
        if (r.afterSet) { r.afterSet(*a); r.afterSet(*b); }
        REQUIRE(firstDifference(r, *a, *b, kWarm, kRun) == -1);
    }
}

template <class P>
void checkSettersRecoverFromNonFinite(const Rig<P>& r)
{
    for (const auto& s : r.setters)
        for (float bad : { kNaN, kInf, -kInf })
        {
            INFO(r.name << "." << s.name << "(" << bad << ") then (" << s.valid << ")");
            auto a = make(r);
            run(r, *a, 0, kWarm);
            s.set(*a, bad);
            if (r.afterSet) r.afterSet(*a);
            run(r, *a, kWarm, 256); // anything goes while the value is set
            s.set(*a, s.valid);
            if (r.afterSet) r.afterSet(*a);
            const int settle = std::max(r.settle, 0);
            run(r, *a, kWarm + 256, settle);
            REQUIRE(firstNonFinite(r, *a, kWarm + 256 + settle, kRun) == -1);
        }
}

template <class P>
void checkPrepare(const Rig<P>& r)
{
    if (!r.prepare)
        return;
    {
        INFO(r.name << ".prepare(NaN) keeps the rate");
        auto a = make(r), b = make(r);
        run(r, *a, 0, kWarm);
        run(r, *b, 0, kWarm);
        r.prepare(*a, kNaN);
        r.prepare(*b, kSr);
        if (r.start) { r.start(*a); r.start(*b); }
        REQUIRE(firstDifference(r, *a, *b, kWarm, kRun) == -1);
    }
    // 1 Hz and 1e30 are finite rates outside the span.
    for (float rate : { 0.0f, -kSr, kInf, -kInf, 1.0f, 1e30f })
    {
        INFO(r.name << ".prepare(" << rate << ")");
        auto a = make(r);
        run(r, *a, 0, kWarm);
        r.prepare(*a, rate);
        if (r.start) r.start(*a);
        REQUIRE(firstNonFinite(r, *a, kWarm, kRun) == -1);
        r.prepare(*a, kSr);
        if (r.start) r.start(*a);
        REQUIRE(firstNonFinite(r, *a, 0, kRun) == -1);
    }
}

template <class P>
void checkInput(const Rig<P>& r)
{
    if (!r.hasInput)
        return;
    for (float bad : { kNaN, kInf, -kInf })
    {
        INFO(r.name << ": input " << bad);
        auto a = make(r), b = make(r);
        run(r, *a, 0, kWarm);
        run(r, *b, 0, kWarm);
        const Out oa = r.step(*a, bad);
        const Out ob = r.step(*b, 0.0f);
        int from = kWarm + 1;
        if (r.settle < 0)
        {
            REQUIRE(oa == ob);
        }
        else
        {
            run(r, *a, from, r.settle);
            run(r, *b, from, r.settle);
            from += r.settle;
        }
        REQUIRE(firstDifference(r, *a, *b, from, kRun) == -1);
    }
}

template <class P>
void checkAll(const Rig<P>& r)
{
    checkSettersKeepTheirValueOnNaN(r);
    checkSettersRecoverFromNonFinite(r);
    checkPrepare(r);
    checkInput(r);
}

Out mono(float y) { return { y, 0.0f, 0.0f }; }
Out stereo(std::pair<float, float> y) { return { y.first, y.second, 0.0f }; }

template <class P>
std::function<void(P&, float)> prepareRate()
{
    return [](P& p, float rate) { p.prepare(rate); };
}

// S(expr, valid): a setter that evaluates `expr` with the value as `v`.
#define S(expr, valid) { #expr, [](auto& p, float v) { p.expr; }, valid }

} // namespace

// --- Filters, envelopes, voice -------------------------------------------

TEST_CASE("NonFinite: Biquad", "[nonfinite]")
{
    Rig<Biquad> r;
    r.name = "Biquad";
    r.configure = [](Biquad& p) { p.setLowpass(1000.0f, 2.0f, kSr); };
    r.step = [](Biquad& p, float x) { return mono(p.process(x)); };
    r.setters = {
        S(setLowpass(v, 2.0f, kSr), 800.0f),
        S(setLowpass(800.0f, v, kSr), 3.0f),
        S(setLowpass(800.0f, 2.0f, v), 48000.0f),
        S(setHighpass(v, 2.0f, kSr), 200.0f),
        S(setBandpass(v, 2.0f, kSr), 600.0f),
        S(retuneBandpass(v, 2.0f, kSr, 1.0f), 600.0f),
        S(retuneBandpass(600.0f, v, kSr, 1.0f), 3.0f),
        S(retuneBandpass(600.0f, 2.0f, v, 1.0f), 48000.0f),
        S(retuneBandpass(600.0f, 2.0f, kSr, v), 0.5f),
        S(setCoefficients(v, 0.2f, 0.1f, -0.5f, 0.1f), 0.3f),
        S(setCoefficients(0.3f, 0.2f, 0.1f, -0.5f, v), 0.1f),
    };
    r.hasInput = true;
    checkAll(r);
}

TEST_CASE("NonFinite: SVFilter", "[nonfinite]")
{
    Rig<SVFilter> r;
    r.name = "SVFilter";
    r.prepare = prepareRate<SVFilter>();
    r.configure = [](SVFilter& p) { p.setCutoff(1000.0f); p.setResonance(0.8f); };
    r.step = [](SVFilter& p, float x) { return mono(p.process(x)); };
    r.setters = { S(setCutoff(v), 800.0f), S(setResonance(v), 0.6f) };
    r.hasInput = true;
    checkAll(r);

    SECTION("a cutoff set at a higher rate is re-clamped by prepare()")
    {
        // 15 kHz is above 0.45 · 22050 = 9.9 kHz and 0.45 · 8 kHz = 3.6 kHz
        // (where prepare(0) lands): unclamped, tan(π·fc/sr) is negative there.
        for (float rate : { 22050.0f, 0.0f })
        {
            SVFilter f;
            f.prepare(kSr);
            f.setCutoff(15000.0f);
            f.setResonance(0.8f);
            f.prepare(rate);
            REQUIRE(firstNonFinite(r, f, 0, kRun) == -1);
        }
    }
}

TEST_CASE("NonFinite: FormantFilter", "[nonfinite]")
{
    Rig<FormantFilter> r;
    r.name = "FormantFilter";
    r.prepare = prepareRate<FormantFilter>();
    r.configure = [](FormantFilter& p) { p.setMorph(1.5f); p.setResonance(0.7f); p.setMix(0.8f); };
    r.step = [](FormantFilter& p, float x) { return mono(p.process(x)); };
    r.setters = { S(setMorph(v), 2.5f), S(setShift(v), 3.0f), S(setResonance(v), 0.6f), S(setMix(v), 0.9f) };
    r.hasInput = true;
    r.settle = 0; // the dry part passes the sample itself
    checkAll(r);
}

TEST_CASE("NonFinite: BitCrusher", "[nonfinite]")
{
    Rig<BitCrusher> r;
    r.name = "BitCrusher";
    r.prepare = prepareRate<BitCrusher>();
    r.configure = [](BitCrusher& p) { p.setBitDepth(6); p.setDownsampleRate(11025.0f); };
    r.step = [](BitCrusher& p, float x) { return mono(p.process(x)); };
    r.setters = { S(setDownsampleRate(v), 8000.0f) };
    r.hasInput = true;
    r.settle = 8; // ±inf is held as an end level for sr / 11025 = 4 samples; 8 covers a hold in progress (a NaN is held as 0)
    checkAll(r);
}

TEST_CASE("NonFinite: DecayEnvelope", "[nonfinite]")
{
    Rig<DecayEnvelope> r;
    r.name = "DecayEnvelope";
    r.prepare = prepareRate<DecayEnvelope>();
    r.configure = [](DecayEnvelope& p) { p.setDecay(0.5f); };
    r.start = [](DecayEnvelope& p) { p.trigger(1.0f); };
    r.step = [](DecayEnvelope& p, float) { return mono(p.process()); };
    r.setters = { S(setDecay(v), 0.3f), S(trigger(v), 0.8f) };
    checkAll(r);
}

TEST_CASE("NonFinite: AdsrEnvelope", "[nonfinite]")
{
    Rig<AdsrEnvelope> r;
    r.name = "AdsrEnvelope";
    r.prepare = prepareRate<AdsrEnvelope>();
    // 1 ms attack: the setters land in the decay stage after kWarm samples.
    r.configure = [](AdsrEnvelope& p) {
        p.setAttack(0.001f); p.setDecay(0.2f); p.setSustain(0.4f); p.setRelease(0.1f);
    };
    r.start = [](AdsrEnvelope& p) { p.noteOn(); };
    r.step = [](AdsrEnvelope& p, float) { return mono(p.process()); };
    r.setters = {
        S(setAttack(v), 0.002f), S(setDecay(v), 0.1f), S(setSustain(v), 0.5f),
        S(setRelease(v), 0.05f), S(setCurve(v), 0.3f),
    };
    checkAll(r);

    SECTION("NaN sustain during the release does not hold the envelope open")
    {
        AdsrEnvelope e;
        e.prepare(kSr);
        e.setAttack(0.001f);
        e.setRelease(0.01f);
        e.noteOn();
        for (int i = 0; i < 200; ++i) e.process();
        e.noteOff();
        e.setSustain(kNaN);
        // −60 dB in 10 ms, flushed below 1e−5 (−100 dB) after ≈ 17 ms = 735
        // samples; 1 s is far past it.
        for (int i = 0; i < 44100; ++i) e.process();
        REQUIRE_FALSE(e.isActive());
    }
}

TEST_CASE("NonFinite: AREnvelope", "[nonfinite]")
{
    Rig<AREnvelope> r;
    r.name = "AREnvelope";
    r.prepare = prepareRate<AREnvelope>();
    r.configure = [](AREnvelope& p) { p.setAttack(0.005f); p.setRelease(0.1f); };
    r.start = [](AREnvelope& p) { p.noteOn(); };
    r.step = [](AREnvelope& p, float) { return mono(p.process()); };
    r.setters = { S(setAttack(v), 0.002f), S(setRelease(v), 0.05f) };
    checkAll(r);
}

TEST_CASE("NonFinite: Portamento", "[nonfinite]")
{
    Rig<Portamento> r;
    r.name = "Portamento";
    r.prepare = prepareRate<Portamento>();
    r.configure = [](Portamento& p) { p.setTime(0.05f); };
    r.start = [](Portamento& p) { p.setValue(100.0f); p.setTarget(400.0f); };
    r.step = [](Portamento& p, float) { return mono(p.process()); };
    r.setters = { S(setTime(v), 0.02f), S(setTarget(v), 300.0f), S(setValue(v), 200.0f) };
    checkAll(r);
}

TEST_CASE("NonFinite: Voice", "[nonfinite]")
{
    for (Voice::Source source : { Voice::Source::Oscillator, Voice::Source::Wavetable })
    {
        Rig<Voice> r;
        r.name = source == Voice::Source::Oscillator ? "Voice(osc)" : "Voice(wavetable)";
        r.prepare = prepareRate<Voice>();
        r.configure = [source](Voice& p) {
            p.setSource(source);
            p.setAttack(0.001f); p.setDecay(0.2f); p.setSustain(0.6f); p.setRelease(0.1f);
            p.setFilter(Voice::FilterType::Lowpass, 1500.0f, 2.0f);
            p.setLfoRate(5.0f);
            p.setLfoPitchDepth(1.0f);
            p.setPortamento(0.02f);
            p.setBitDepth(8);
        };
        r.start = [](Voice& p) { p.noteOn(220.0f, 0.8f); };
        r.step = [](Voice& p, float) { return mono(p.process()); };
        r.setters = {
            S(setOscWaveform(v), 0.5f), S(setAttack(v), 0.002f), S(setDecay(v), 0.1f),
            S(setSustain(v), 0.5f), S(setRelease(v), 0.05f),
            S(setFilter(Voice::FilterType::Lowpass, v, 2.0f), 1200.0f),
            S(setFilter(Voice::FilterType::Lowpass, 1200.0f, v), 3.0f),
            S(setLfoRate(v), 4.0f), S(setLfoPitchDepth(v), 0.5f), S(setPortamento(v), 0.01f),
            S(setDownsampleRate(v), 11025.0f),
            S(noteOn(v, 0.8f), 330.0f), S(noteOn(330.0f, v), 0.6f),
            S(glideFrom(v), 200.0f),
        };
        checkAll(r);
    }
}

TEST_CASE("NonFinite: Polyphony", "[nonfinite]")
{
    Rig<Polyphony> r;
    r.name = "Polyphony";
    r.prepare = [](Polyphony& p, float rate) { p.prepare(rate, 4); };
    r.configure = [](Polyphony& p) {
        p.setAttack(0.001f); p.setDecay(0.2f); p.setSustain(0.6f); p.setRelease(0.1f);
        p.setFilter(Voice::FilterType::Lowpass, 2000.0f, 1.5f);
    };
    r.start = [](Polyphony& p) { p.noteOn(220.0f, 0.8f); p.noteOn(330.0f, 0.6f); };
    r.step = [](Polyphony& p, float) { return mono(p.process()); };
    r.setters = {
        S(setOscWaveform(v), 0.5f), S(setSustain(v), 0.5f), S(setRelease(v), 0.05f),
        S(setFilter(Voice::FilterType::Lowpass, v, 1.5f), 1200.0f),
        S(setLfoRate(v), 4.0f), S(setLfoPitchDepth(v), 0.5f), S(setPortamento(v), 0.01f),
        S(setDownsampleRate(v), 11025.0f),
        S(noteOn(v, 0.8f), 440.0f), S(noteOn(440.0f, v), 0.6f),
    };
    checkAll(r);
}

// --- Oscillators, noise, modulation -----------------------------------------

TEST_CASE("NonFinite: Oscillator", "[nonfinite]")
{
    Rig<Oscillator> r;
    r.name = "Oscillator";
    r.prepare = prepareRate<Oscillator>();
    r.configure = [](Oscillator& p) { p.setFrequency(440.0f); };
    r.step = [](Oscillator& p, float) { return mono(p.process(0.5f)); };
    r.setters = { S(setFrequency(v), 330.0f), S(nudgePhase(v), 0.1f) };
    checkAll(r);
}

TEST_CASE("NonFinite: Wavetable", "[nonfinite]")
{
    Rig<Wavetable> r;
    r.name = "Wavetable";
    r.prepare = prepareRate<Wavetable>();
    r.configure = [](Wavetable& p) { p = Wavetable::sawTable(); p.setFrequency(440.0f); };
    r.step = [](Wavetable& p, float) { return mono(p.process()); };
    r.setters = { S(setFrequency(v), 330.0f) };
    checkAll(r);
}

TEST_CASE("NonFinite: LFO", "[nonfinite]")
{
    Rig<LFO> r;
    r.name = "LFO";
    r.prepare = prepareRate<LFO>();
    r.configure = [](LFO& p) { p.setRate(3.0f); p.setShape(0.3f); p.setCurve(0.4f); p.setQuantize(0.2f); };
    r.step = [](LFO& p, float) { return mono(p.process()); };
    r.setters = { S(setRate(v), 5.0f), S(setShape(v), 0.6f), S(setCurve(v), 0.2f), S(setQuantize(v), 0.5f) };
    checkAll(r);
}

TEST_CASE("NonFinite: BandlimitedNoise", "[nonfinite]")
{
    Rig<BandlimitedNoise> r;
    r.name = "BandlimitedNoise";
    r.prepare = prepareRate<BandlimitedNoise>();
    r.configure = [](BandlimitedNoise& p) { p.setBandwidth(0.4f); };
    r.step = [](BandlimitedNoise& p, float) { return mono(p.process()); };
    r.setters = { S(setBandwidth(v), 0.6f) };
    checkAll(r);
}

TEST_CASE("NonFinite: HarmonicWavetable", "[nonfinite]")
{
    Rig<HarmonicWavetable> r;
    r.name = "HarmonicWavetable";
    r.prepare = prepareRate<HarmonicWavetable>();
    r.configure = [](HarmonicWavetable& p) { p.setFrequency(220.0f); p.setMorphPosition(0.3f); };
    r.step = [](HarmonicWavetable& p, float) { return mono(p.process()); };
    r.setters = { S(setFrequency(v), 330.0f), S(setMorphPosition(v), 0.6f) };
    checkAll(r);
}

TEST_CASE("NonFinite: MultiShapeWavetable", "[nonfinite]")
{
    Rig<MultiShapeWavetable> r;
    r.name = "MultiShapeWavetable";
    r.prepare = prepareRate<MultiShapeWavetable>();
    r.configure = [](MultiShapeWavetable& p) { p.setFrequency(220.0f); p.setShapePosition(2.5f); };
    r.step = [](MultiShapeWavetable& p, float) { return mono(p.process()); };
    r.setters = { S(setFrequency(v), 330.0f), S(setShapePosition(v), 4.2f) };
    checkAll(r);
}

TEST_CASE("NonFinite: HarmonicOscillator", "[nonfinite]")
{
    Rig<HarmonicOscillator> r;
    r.name = "HarmonicOscillator";
    r.prepare = prepareRate<HarmonicOscillator>();
    r.configure = [](HarmonicOscillator& p) { p.setFrequency(220.0f); p.setPartialCount(16); };
    r.step = [](HarmonicOscillator& p, float) { return mono(p.process()); };
    r.setters = {
        S(setFrequency(v), 330.0f), S(setPartialAmplitude(3, v), 0.5f),
        S(setBands(v, 0.5f, 0.5f, 0.5f), 0.7f), S(setBands(0.5f, 0.5f, 0.5f, v), 0.3f),
    };
    checkAll(r);
}

TEST_CASE("NonFinite: UnisonOscillator", "[nonfinite]")
{
    Rig<UnisonOscillator> r;
    r.name = "UnisonOscillator";
    r.prepare = prepareRate<UnisonOscillator>();
    r.configure = [](UnisonOscillator& p) {
        p.setVoiceCount(5); p.setFrequency(220.0f); p.setDetune(15.0f);
        p.setDriftAmount(5.0f); p.setDriftRate(0.5f);
    };
    r.step = [](UnisonOscillator& p, float) { return mono(p.process(0.7f)); };
    r.setters = {
        S(setFrequency(v), 330.0f), S(setDetune(v), 25.0f), S(setDriftAmount(v), 3.0f),
        S(setDriftRate(v), 0.8f), S(nudgeFundamentalPhase(v), 0.1f),
    };
    checkAll(r);
}

TEST_CASE("NonFinite: FunctionGenerator", "[nonfinite]")
{
    Rig<FunctionGenerator> r;
    r.name = "FunctionGenerator";
    r.prepare = prepareRate<FunctionGenerator>();
    r.configure = [](FunctionGenerator& p) { p.setRise(0.002f); p.setFall(0.004f); p.setCurve(0.5f); };
    r.start = [](FunctionGenerator& p) { p.setCycle(true); };
    // A retrigger every 100 samples lands in the fall (rise 88 + fall 176
    // samples per cycle), where the phase is recomputed from the curve.
    r.step = [](FunctionGenerator& p, float x) {
        if (std::fabs(x) < 1e-3f) p.trigger();
        return mono(p.process());
    };
    r.setters = { S(setRise(v), 0.003f), S(setFall(v), 0.005f), S(setCurve(v), -0.4f) };
    checkAll(r);
}

// --- Delays, reverbs, modulation effects -----------------------------------

TEST_CASE("NonFinite: DelayLine", "[nonfinite]")
{
    Rig<DelayLine> r;
    r.name = "DelayLine";
    r.prepare = [](DelayLine& p, float rate) { p.prepare(rate, 0.1f); };
    r.configure = [](DelayLine& p) { p.setDelay(0.01f); p.setFeedback(0.6f); p.setMix(0.5f); };
    r.step = [](DelayLine& p, float x) { return mono(p.process(x)); };
    r.setters = { S(setDelay(v), 0.02f), S(setFeedback(v), 0.4f), S(setMix(v), 0.7f) };
    r.hasInput = true;
    checkAll(r);

    SECTION("prepare() for a shorter buffer keeps the delay inside it")
    {
        DelayLine d;
        d.prepare(kSr, 1.0f);
        d.setDelay(0.9f);
        d.prepare(kSr, 0.01f);
        REQUIRE(d.getDelaySamples() <= 0.01f * kSr);
    }
}

TEST_CASE("NonFinite: CombFilter", "[nonfinite]")
{
    Rig<CombFilter> r;
    r.name = "CombFilter";
    r.prepare = [](CombFilter& p, float rate) { p.prepare(rate, 0.1f); };
    r.configure = [](CombFilter& p) { p.setDelay(0.005f); p.setFeedback(0.7f); p.setDamp(0.3f); p.setMix(0.5f); };
    r.step = [](CombFilter& p, float x) { return mono(p.process(x)); };
    r.setters = { S(setDelay(v), 0.008f), S(setFeedback(v), 0.5f), S(setDamp(v), 0.5f), S(setMix(v), 0.7f) };
    r.hasInput = true;
    checkAll(r);

    SECTION("prepare() for a shorter buffer keeps the delay inside it")
    {
        // Before the fix the stale 0.09 s delay read 3.9 k samples behind a
        // 443-sample buffer (out of bounds under ASan).
        CombFilter c;
        c.prepare(kSr, 0.1f);
        c.setDelay(0.09f);
        c.prepare(kSr, 0.01f);
        REQUIRE(firstNonFinite(r, c, 0, kRun) == -1);
    }
}

TEST_CASE("NonFinite: AllpassFilter", "[nonfinite]")
{
    Rig<AllpassFilter> r;
    r.name = "AllpassFilter";
    r.prepare = [](AllpassFilter& p, float rate) { p.prepare(rate, 0.1f); };
    r.configure = [](AllpassFilter& p) { p.setDelay(0.005f); p.setFeedback(0.6f); };
    r.step = [](AllpassFilter& p, float x) { return mono(p.process(x)); };
    r.setters = { S(setDelay(v), 0.008f), S(setFeedback(v), 0.4f) };
    r.hasInput = true;
    checkAll(r);
}

TEST_CASE("NonFinite: Chorus", "[nonfinite]")
{
    for (bool stereoOut : { false, true })
    {
        Rig<Chorus> r;
        r.name = stereoOut ? "Chorus(stereo)" : "Chorus(mono)";
        r.prepare = prepareRate<Chorus>();
        r.configure = [](Chorus& p) {
            p.setRate(1.0f); p.setDepth(4.0f); p.setSpread(0.5f); p.setFeedback(0.5f); p.setMix(0.5f);
        };
        r.step = [stereoOut](Chorus& p, float x) {
            if (!stereoOut) return mono(p.processMono(x));
            float l = 0.0f, rr = 0.0f;
            p.processStereo(x, l, rr);
            return Out{ l, rr, 0.0f };
        };
        r.setters = {
            S(setRate(v), 2.0f), S(setDepth(v), 6.0f), S(setSpread(v), 0.8f),
            S(setFeedback(v), 0.3f), S(setMix(v), 0.7f),
        };
        r.hasInput = true;
        checkAll(r);
    }

    SECTION("depth is kept across a change of rate")
    {
        // The same delay in time at 96 kHz as at 44.1 kHz: a fresh 96 kHz
        // instance with the same depth is the reference.
        Chorus a, b;
        a.prepare(44100.0f);
        a.setDepth(5.0f);
        a.prepare(96000.0f);
        b.prepare(96000.0f);
        b.setDepth(5.0f);
        for (int i = 0; i < kRun; ++i)
            REQUIRE(a.processMono(signal(i)) == b.processMono(signal(i)));
    }
}

TEST_CASE("NonFinite: Phaser", "[nonfinite]")
{
    Rig<Phaser> r;
    r.name = "Phaser";
    r.prepare = prepareRate<Phaser>();
    r.configure = [](Phaser& p) {
        p.setRate(0.5f); p.setDepth(0.7f); p.setCenterHz(800.0f); p.setFeedback(0.6f); p.setMix(0.5f);
    };
    r.step = [](Phaser& p, float x) { return mono(p.process(x)); };
    r.setters = {
        S(setRate(v), 1.0f), S(setDepth(v), 0.5f), S(setCenterHz(v), 1200.0f),
        S(setFeedback(v), 0.3f), S(setMix(v), 0.7f),
    };
    r.hasInput = true;
    checkAll(r);
}

TEST_CASE("NonFinite: TapeDelay", "[nonfinite]")
{
    Rig<TapeDelay> r;
    r.name = "TapeDelay";
    r.prepare = [](TapeDelay& p, float rate) { p.prepare(rate, 0.2f); };
    r.configure = [](TapeDelay& p) {
        p.setDelay(0.02f); p.setFeedback(0.6f); p.setMix(0.5f);
        p.setWowDepth(0.001f); p.setFlutterDepth(0.0003f);
        p.setLowpass(5000.0f); p.setHighpass(80.0f); p.setDrive(2.0f);
        p.setDiffusion(0.4f); p.setStereoOffset(0.005f);
    };
    r.step = [](TapeDelay& p, float x) { return stereo(p.processStereo(x)); };
    r.setters = {
        S(setDelay(v), 0.03f), S(setFeedback(v), 0.4f), S(setMix(v), 0.7f),
        S(setWowDepth(v), 0.002f), S(setWowRate(v), 1.0f), S(setFlutterDepth(v), 0.0005f),
        S(setFlutterRate(v), 6.0f), S(setLowpass(v), 4000.0f), S(setHighpass(v), 120.0f),
        S(setDrive(v), 3.0f), S(setDiffusion(v), 0.6f), S(setStereoOffset(v), 0.01f),
    };
    r.hasInput = true;
    checkAll(r);

    SECTION("a high-pass at the top of the range keeps the filter ranges ordered")
    {
        // Above 0.45·sr − 5 Hz the low-pass range [hp + 5, 0.45·sr] was empty
        // (std::clamp with lo > hi); 0.45 · 44100 = 19845 Hz.
        TapeDelay t;
        t.prepare(kSr, 0.2f);
        t.setHighpass(19845.0f);
        t.setFeedback(0.5f);
        REQUIRE(firstNonFinite(r, t, 0, kRun) == -1);
    }
}

TEST_CASE("NonFinite: Reverb", "[nonfinite]")
{
    Rig<Reverb> r;
    r.name = "Reverb";
    r.prepare = prepareRate<Reverb>();
    r.configure = [](Reverb& p) { p.setSize(0.7f); p.setDamp(0.4f); p.setMix(0.5f); };
    r.step = [](Reverb& p, float x) { return stereo(p.process(x)); };
    r.setters = { S(setSize(v), 0.5f), S(setDamp(v), 0.6f), S(setMix(v), 0.3f) };
    r.hasInput = true;
    r.settle = 0; // the dry part passes the sample itself
    checkAll(r);
}

TEST_CASE("NonFinite: ReverbTank", "[nonfinite]")
{
    Rig<ReverbTank> r;
    r.name = "ReverbTank";
    r.prepare = prepareRate<ReverbTank>();
    r.configure = [](ReverbTank& p) { p.setDecay(2.0f); p.setDamp(0.4f); p.setModDepth(0.5f); p.setModRate(1.0f); };
    r.step = [](ReverbTank& p, float x) { return stereo(p.process(x)); };
    r.setters = { S(setDecay(v), 1.5f), S(setDamp(v), 0.6f), S(setModDepth(v), 0.3f), S(setModRate(v), 2.0f) };
    r.hasInput = true;
    checkAll(r);
}

TEST_CASE("NonFinite: HallReverb", "[nonfinite]")
{
    Rig<HallReverb> r;
    r.name = "HallReverb";
    r.prepare = prepareRate<HallReverb>();
    r.configure = [](HallReverb& p) {
        p.setSize(0.6f); p.setDamp(0.4f); p.setPreDelay(0.01f); p.setModDepth(0.5f);
        p.setModRate(1.0f); p.setMix(0.5f);
    };
    r.step = [](HallReverb& p, float x) { return stereo(p.process(x)); };
    r.setters = {
        S(setSize(v), 0.4f), S(setDamp(v), 0.6f), S(setPreDelay(v), 0.02f),
        S(setModDepth(v), 0.3f), S(setModRate(v), 2.0f), S(setMix(v), 0.7f),
    };
    r.hasInput = true;
    r.settle = 0; // the dry part passes the sample itself
    checkAll(r);
}

TEST_CASE("NonFinite: SpringReverb", "[nonfinite]")
{
    Rig<SpringReverb> r;
    r.name = "SpringReverb";
    r.prepare = prepareRate<SpringReverb>();
    r.configure = [](SpringReverb& p) {
        p.setSize(0.6f); p.setDamp(0.4f); p.setPreDelay(0.01f); p.setModDepth(0.5f);
        p.setModRate(1.0f); p.setMix(0.5f);
    };
    r.step = [](SpringReverb& p, float x) { return stereo(p.process(x)); };
    r.setters = {
        S(setSize(v), 0.4f), S(setDamp(v), 0.6f), S(setPreDelay(v), 0.02f),
        S(setModDepth(v), 0.3f), S(setModRate(v), 2.0f), S(setMix(v), 0.7f),
    };
    r.hasInput = true;
    r.settle = 0; // the dry part passes the sample itself
    checkAll(r);
}

TEST_CASE("NonFinite: ShimmerReverb", "[nonfinite]")
{
    Rig<ShimmerReverb> r;
    r.name = "ShimmerReverb";
    r.prepare = prepareRate<ShimmerReverb>();
    r.configure = [](ShimmerReverb& p) {
        p.setSize(0.6f); p.setDamp(0.4f); p.setShimmer(0.5f); p.setMix(0.5f); p.setPreDelay(0.01f);
        p.setVoicePitch(0, 12.0f); p.setVoiceLevel(0, 0.8f); p.setVoicePitch(1, -12.0f);
    };
    r.step = [](ShimmerReverb& p, float x) { return stereo(p.process(x)); };
    r.setters = {
        S(setSize(v), 0.4f), S(setDamp(v), 0.6f), S(setShimmer(v), 0.3f), S(setMix(v), 0.7f),
        S(setPreDelay(v), 0.02f), S(setModDepth(v), 0.3f), S(setModRate(v), 2.0f),
        S(setVoicePitch(0, v), 7.0f), S(setVoiceLevel(0, v), 0.5f),
    };
    r.hasInput = true; // the input is zeroed before the dry part too
    checkAll(r);
}

// --- Physical models, granular, looper, gates -------------------------------

TEST_CASE("NonFinite: KarplusStrong", "[nonfinite]")
{
    Rig<KarplusStrong> r;
    r.name = "KarplusStrong";
    r.prepare = prepareRate<KarplusStrong>();
    r.configure = [](KarplusStrong& p) { p.setFrequency(220.0f); p.setDecay(2.0f); p.setDamping(0.3f); };
    r.start = [](KarplusStrong& p) { p.pluck(); };
    r.step = [](KarplusStrong& p, float) { return mono(p.process()); };
    r.setters = {
        S(setFrequency(v), 330.0f), S(setDecay(v), 1.0f), S(setDamping(v), 0.5f),
        S(setExciter(v), 0.7f), S(setExciterTone(v), 0.8f),
    };
    r.afterSet = [](KarplusStrong& p) { p.pluck(); }; // the exciter settings act at a pluck
    checkAll(r);
}

TEST_CASE("NonFinite: GranularProcessor", "[nonfinite]")
{
    Rig<GranularProcessor> r;
    r.name = "GranularProcessor";
    r.prepare = [](GranularProcessor& p, float rate) { p.prepare(rate, 44100); };
    r.configure = [](GranularProcessor& p) {
        p.setGrainRate(40.0f); p.setGrainSize(0.02f); p.setPitchSpread(2.0f);
        p.setPositionScatter(0.2f); p.setSos(0.3f);
    };
    r.step = [](GranularProcessor& p, float x) { p.writeSample(x); return mono(p.process()); };
    r.setters = {
        S(setGrainRate(v), 30.0f), S(setGrainRateKeepingPhase(v), 50.0f), S(setGrainSize(v), 0.03f),
        S(setPitchSpread(v), 3.0f), S(setPitchOffset(v), 2.0f), S(setPositionScatter(v), 0.3f),
        S(setReadWindow(v, 0.5f), 0.1f), S(setReadWindow(0.1f, v), 0.6f), S(setSos(v), 0.5f),
    };
    r.hasInput = true;
    checkAll(r);
}

TEST_CASE("NonFinite: BowedString", "[nonfinite]")
{
    Rig<BowedString> r;
    r.name = "BowedString";
    r.prepare = prepareRate<BowedString>();
    r.configure = [](BowedString& p) {
        p.setFrequency(220.0f); p.setBowVelocity(0.5f); p.setPressure(0.5f);
        p.setPosition(0.12f); p.setDamping(0.3f);
    };
    r.step = [](BowedString& p, float) { return mono(p.process()); };
    r.setters = {
        S(setFrequency(v), 330.0f), S(setBowVelocity(v), 0.4f), S(setPressure(v), 0.6f),
        S(setPosition(v), 0.2f), S(setDamping(v), 0.5f),
    };
    checkAll(r);

    SECTION("minimumPressure: NaN arguments give NaN, an infinite rate is clamped")
    {
        REQUIRE(std::isnan(BowedString::minimumPressure(kSr, kNaN, 0.1f, 0.3f)));
        REQUIRE(std::isnan(BowedString::minimumPressure(kSr, 220.0f, kNaN, 0.3f)));
        REQUIRE(std::isnan(BowedString::minimumPressure(kSr, 220.0f, 0.1f, kNaN)));
        REQUIRE(BowedString::minimumPressure(kInf, 220.0f, 0.1f, 0.3f)
                == BowedString::minimumPressure(1536000.0f, 220.0f, 0.1f, 0.3f));
    }
}

TEST_CASE("NonFinite: ModalResonator", "[nonfinite]")
{
    Rig<ModalResonator> r;
    r.name = "ModalResonator";
    r.prepare = prepareRate<ModalResonator>();
    r.configure = [](ModalResonator& p) { p.setFundamental(220.0f); p.setPartialCount(8); };
    r.start = [](ModalResonator& p) { p.strike(1.0f); };
    r.step = [](ModalResonator& p, float) { return mono(p.process()); };
    r.setters = {
        S(setFundamental(v), 330.0f), S(setPartialRatio(2, v), 3.1f), S(setPartialDecay(2, v), 1.0f),
        S(setPartialGain(2, v), 0.5f), S(setInharmonicity(v), 0.1f), S(strike(v), 0.8f),
    };
    checkAll(r);
}

TEST_CASE("NonFinite: FeedbackBuffer", "[nonfinite]")
{
    Rig<FeedbackBuffer> r;
    r.name = "FeedbackBuffer";
    r.prepare = [](FeedbackBuffer& p, float rate) { p.prepare(rate, 0.5f); };
    r.configure = [](FeedbackBuffer& p) { p.setFeedback(0.7f); p.setMix(0.5f); p.setSpeed(1.0f); };
    // Record 2000 samples (45 ms), then overdub: the loop is read and
    // written every sample.
    r.start = [](FeedbackBuffer& p) {
        p.record();
        for (int i = 0; i < 2000; ++i) p.process(signal(i));
        p.stop();
        p.overdub();
    };
    r.step = [](FeedbackBuffer& p, float x) { return mono(p.process(x)); };
    r.setters = {
        S(setFeedback(v), 0.5f), S(setMix(v), 0.7f), S(setSpeed(v), 0.5f), S(setCrossfade(v), 0.002f),
    };
    r.hasInput = true;
    checkAll(r);

    SECTION("a crossfade longer than half the loop is off, as before the cap")
    {
        // 0.5 s at 44.1 kHz is a 22051-sample buffer (odd); recording past its
        // end stops with the loop the whole buffer.  A 1 s crossfade is
        // longer than half of it, so the loop plays as with no crossfade.
        FeedbackBuffer a, b;
        for (FeedbackBuffer* p : { &a, &b })
        {
            p->prepare(kSr, 0.5f);
            p->setFeedback(0.7f);
            p->setMix(0.5f);
        }
        a.setCrossfade(1.0f);
        b.setCrossfade(0.0f);
        a.record();
        b.record();
        for (int i = 0; i < 22051 + 10; ++i)
        {
            a.process(signal(i));
            b.process(signal(i));
        }
        a.play();
        b.play();
        for (int i = 0; i < 2 * 22051; ++i)
            REQUIRE(a.process(0.0f) == b.process(0.0f));
    }
}

TEST_CASE("NonFinite: LowPassGate", "[nonfinite]")
{
    Rig<LowPassGate> r;
    r.name = "LowPassGate";
    r.prepare = prepareRate<LowPassGate>();
    r.configure = [](LowPassGate& p) { p.setDamping(0.6f); p.setBrightness(0.7f); };
    r.start = [](LowPassGate& p) { p.trigger(1.0f); };
    r.step = [](LowPassGate& p, float x) { return mono(p.process(x)); };
    r.setters = { S(setDamping(v), 0.4f), S(setBrightness(v), 0.5f), S(trigger(v), 0.8f) };
    r.hasInput = true;
    checkAll(r);
}

TEST_CASE("NonFinite: LowPassGateVoice", "[nonfinite]")
{
    Rig<LowPassGateVoice> r;
    r.name = "LowPassGateVoice";
    r.prepare = prepareRate<LowPassGateVoice>();
    r.configure = [](LowPassGateVoice& p) { p.setFrequency(220.0f); p.setTone(0.5f); p.setDamping(0.6f); };
    r.start = [](LowPassGateVoice& p) { p.ping(1.0f); };
    r.step = [](LowPassGateVoice& p, float) { return mono(p.process()); };
    r.setters = {
        S(setFrequency(v), 330.0f), S(setTone(v), 0.7f), S(setDamping(v), 0.4f),
        S(setBrightness(v), 0.5f), S(ping(v), 0.8f),
    };
    checkAll(r);
}

// --- Dynamics and shapers ---------------------------------------------------

TEST_CASE("NonFinite: Compressor", "[nonfinite]")
{
    Rig<Compressor> r;
    r.name = "Compressor";
    r.prepare = [](Compressor& p, float rate) { p.prepare(rate); };
    r.configure = [](Compressor& p) {
        p.setThreshold(-20.0f); p.setRatio(4.0f); p.setAttack(0.005f); p.setRelease(0.05f);
        p.setMakeup(3.0f); p.setKnee(6.0f);
    };
    r.step = [](Compressor& p, float x) { return mono(p.process(x)); };
    r.setters = {
        S(setThreshold(v), -15.0f), S(setRatio(v), 6.0f), S(setAttack(v), 0.01f),
        S(setRelease(v), 0.1f), S(setMakeup(v), 2.0f), S(setKnee(v), 3.0f),
    };
    r.hasInput = true;
    checkAll(r);
}

TEST_CASE("NonFinite: PeakLimiter", "[nonfinite]")
{
    Rig<PeakLimiter> r;
    r.name = "PeakLimiter";
    r.prepare = [](PeakLimiter& p, float rate) { p.prepare(rate); };
    r.configure = [](PeakLimiter& p) { p.setThreshold(-12.0f); p.setRelease(0.05f); p.setLookahead(0.003f); };
    r.step = [](PeakLimiter& p, float x) { return mono(p.process(x)); };
    r.setters = { S(setThreshold(v), -9.0f), S(setRelease(v), 0.1f), S(setLookahead(v), 0.002f) };
    r.hasInput = true;
    checkAll(r);

    SECTION("stereo: a non-finite sample on either side is silence")
    {
        for (float bad : { kNaN, kInf, -kInf })
        {
            PeakLimiter a, b;
            for (PeakLimiter* p : { &a, &b })
            {
                p->prepare(kSr);
                p->setThreshold(-12.0f);
            }
            for (int i = 0; i < kWarm; ++i)
            {
                a.processStereo(signal(i), -signal(i));
                b.processStereo(signal(i), -signal(i));
            }
            REQUIRE(a.processStereo(bad, 0.3f) == b.processStereo(0.0f, 0.3f));
            REQUIRE(a.processStereo(0.3f, bad) == b.processStereo(0.3f, 0.0f));
            for (int i = 0; i < kRun; ++i)
                REQUIRE(a.processStereo(signal(i), -signal(i)) == b.processStereo(signal(i), -signal(i)));
        }
    }
}

TEST_CASE("NonFinite: Crossover", "[nonfinite]")
{
    Rig<Crossover> r;
    r.name = "Crossover";
    r.prepare = prepareRate<Crossover>();
    r.configure = [](Crossover& p) { p.setBandCount(3); p.setFrequencies(250.0f, 2500.0f); };
    r.step = [](Crossover& p, float x) { const auto b = p.process(x); return Out{ b.low, b.mid, b.high }; };
    r.setters = {
        S(setFrequencies(v, 2500.0f), 300.0f), S(setFrequencies(250.0f, v), 3000.0f),
        S(setLowFrequency(v), 200.0f), S(setHighFrequency(v), 2000.0f),
    };
    r.hasInput = true;
    checkAll(r);
}

TEST_CASE("NonFinite: MultibandDynamics", "[nonfinite]")
{
    for (bool stereoIn : { false, true })
    {
        Rig<MultibandDynamics> r;
        r.name = stereoIn ? "MultibandDynamics(stereo)" : "MultibandDynamics(mono)";
        r.prepare = [](MultibandDynamics& p, float rate) { p.prepare(rate); };
        r.configure = [](MultibandDynamics& p) { p.setDepth(0.8f); };
        r.step = [stereoIn](MultibandDynamics& p, float x) {
            if (!stereoIn) return mono(p.process(x));
            float l = x, rr = 0.5f * x;
            p.process(l, rr);
            return Out{ l, rr, 0.0f };
        };
        r.setters = {
            S(setCrossoverFrequencies(v, 2500.0f), 300.0f), S(setUpperThreshold(1, v), -15.0f),
            S(setDownwardRatio(1, v), 3.0f), S(setLowerThreshold(1, v), -45.0f),
            S(setUpwardRatio(1, v), 2.0f), S(setBoostCap(1, v), 10.0f), S(setFloor(1, v), -80.0f),
            S(setAttack(1, v), 0.02f), S(setRelease(1, v), 0.2f), S(setOutputGain(1, v), 2.0f),
            S(setDepth(v), 0.6f), S(setTimeScale(v), 2.0f),
        };
        r.hasInput = true;
        checkAll(r);
    }

    SECTION("a huge finite sample leaves no NaN")
    {
        // 1e20 is finite, but its band squares to inf (> FLT_MAX = 3.4e38),
        // and an infinite mean square made the gain inf − inf = NaN.
        MultibandDynamics m;
        m.prepare(kSr);
        m.process(1e20f);
        for (int i = 0; i < kRun; ++i)
            REQUIRE(std::isfinite(m.process(signal(i))));
    }
}

TEST_CASE("NonFinite: Distortion", "[nonfinite]")
{
    for (Distortion::Mode mode : { Distortion::Mode::Overdrive, Distortion::Mode::Fuzz })
    {
        Rig<Distortion> r;
        r.name = mode == Distortion::Mode::Fuzz ? "Distortion(fuzz)" : "Distortion(overdrive)";
        r.prepare = prepareRate<Distortion>();
        r.configure = [mode](Distortion& p) {
            p.setMode(mode); p.setDrive(18.0f); p.setBias(0.2f); p.setTight(200.0f, 6.0f);
            p.setTone(6000.0f); p.setBloom(0.5f); p.setSag(3.0f); p.setStarve(0.1f);
            p.setAntialiasing(Antialiasing::Adaa);
        };
        r.step = [](Distortion& p, float x) { return mono(p.process(x)); };
        r.setters = {
            S(setDrive(v), 12.0f), S(setBias(v), -0.1f), S(setTight(v, 6.0f), 300.0f),
            S(setTight(200.0f, v), 9.0f), S(setTone(v), 4000.0f), S(setBloom(v), 0.3f),
            S(setBloomRecovery(v), 0.2f), S(setSag(v), 2.0f), S(setStarve(v), 0.2f),
            S(setLevel(v), -3.0f), S(setMix(v), 0.7f),
        };
        r.hasInput = true;
        checkAll(r);
    }
}

TEST_CASE("NonFinite: Waveshaper", "[nonfinite]")
{
    for (Antialiasing aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
    {
        Rig<Waveshaper> r;
        r.name = "Waveshaper";
        r.prepare = prepareRate<Waveshaper>();
        r.configure = [aa](Waveshaper& p) {
            p.setMode(Waveshaper::Mode::Asymmetric); p.setDrive(8.0f); p.setBias(0.3f);
            p.setDeadZone(0.05f); p.setAntialiasing(aa);
        };
        r.step = [](Waveshaper& p, float x) { return mono(p.process(x)); };
        r.setters = { S(setDrive(v), 12.0f), S(setBias(v), -0.2f), S(setDeadZone(v), 0.1f) };
        r.hasInput = true;
        checkAll(r);
    }
}

TEST_CASE("NonFinite: AntialiasedTanh and Wavefolder", "[nonfinite]")
{
    // Neither keeps feedback state: a non-finite sample comes out, then the
    // ADAA memory (one sample) and the 2× halfband pair (47 taps each side,
    // 23-sample delay per filter) hold it — 64 samples clear both.
    for (Antialiasing aa : { Antialiasing::Off, Antialiasing::Adaa, Antialiasing::Adaa2x })
    {
        Rig<Saturation::AntialiasedTanh> t;
        t.name = "AntialiasedTanh";
        t.prepare = prepareRate<Saturation::AntialiasedTanh>();
        t.configure = [aa](Saturation::AntialiasedTanh& p) { p.setDrive(4.0f); p.setAntialiasing(aa); };
        t.step = [](Saturation::AntialiasedTanh& p, float x) { return mono(p.process(x)); };
        t.setters = { S(setDrive(v), 6.0f) };
        t.hasInput = true;
        t.settle = 64;
        checkAll(t);

        Rig<Wavefolder> w;
        w.name = "Wavefolder";
        w.prepare = prepareRate<Wavefolder>();
        w.configure = [aa](Wavefolder& p) { p.setDrive(4.0f); p.setMix(0.8f); p.setAntialiasing(aa); };
        w.step = [](Wavefolder& p, float x) { return mono(p.process(x)); };
        w.setters = { S(setDrive(v), 6.0f), S(setMix(v), 0.6f) };
        w.hasInput = true;
        w.settle = 64;
        checkAll(w);
    }
}

// --- FM and matrix voices ---------------------------------------------------

TEST_CASE("NonFinite: FMSynth", "[nonfinite]")
{
    Rig<FMSynth> r;
    r.name = "FMSynth";
    r.prepare = prepareRate<FMSynth>();
    r.configure = [](FMSynth& p) {
        p.setAlgorithm(0);
        for (int op = 0; op < 4; ++op) { p.setAttack(op, 0.001f); p.setSustain(op, 0.6f); }
        p.setFeedback(0, 0.5f);
    };
    r.start = [](FMSynth& p) { p.noteOn(220.0f, 0.8f); };
    r.step = [](FMSynth& p, float) { return mono(p.process()); };
    r.setters = {
        S(setRatio(1, v), 2.0f), S(setLevel(1, v), 0.7f), S(setFeedback(0, v), 0.3f),
        S(setAttack(1, v), 0.002f), S(setDecay(1, v), 0.1f), S(setSustain(1, v), 0.5f),
        S(setRelease(1, v), 0.1f), S(noteOn(v, 0.8f), 330.0f), S(noteOn(330.0f, v), 0.6f),
        S(setFrequency(v), 330.0f),
    };
    checkAll(r);
}

TEST_CASE("NonFinite: DXFMSynth", "[nonfinite]")
{
    Rig<DXFMSynth> r;
    r.name = "DXFMSynth";
    r.prepare = prepareRate<DXFMSynth>();
    r.configure = [](DXFMSynth& p) {
        p.setAlgorithm(4);
        for (int op = 0; op < 6; ++op) { p.setAttack(op, 0.001f); p.setSustain(op, 0.6f); p.setPMSensitivity(op, 0.3f); }
        p.setFeedback(0, 0.5f);
        p.setLFORate(5.0f);
        p.setLFODepth(0.2f);
    };
    r.start = [](DXFMSynth& p) { p.noteOn(220.0f, 0.8f); };
    r.step = [](DXFMSynth& p, float) { return mono(p.process()); };
    r.setters = {
        S(setRatio(0, v), 2.0f), S(setDetune(0, v), 5.0f), S(setLevel(0, v), 0.7f),
        S(setFeedback(0, v), 0.3f), S(setAttack(0, v), 0.002f), S(setDecay(0, v), 0.1f),
        S(setSustain(0, v), 0.5f), S(setRelease(0, v), 0.1f), S(setVelocitySensitivity(0, v), 0.5f),
        S(setPMSensitivity(0, v), 0.5f), S(setAMSensitivity(0, v), 0.5f), S(setLFORate(v), 3.0f),
        S(setLFODepth(v), 0.4f), S(noteOn(v, 0.8f), 330.0f), S(noteOn(330.0f, v), 0.6f),
        S(setFrequency(v), 330.0f),
    };
    checkAll(r);
}

TEST_CASE("NonFinite: MatrixFM", "[nonfinite]")
{
    Rig<MatrixFM> r;
    r.name = "MatrixFM";
    r.prepare = prepareRate<MatrixFM>();
    r.configure = [](MatrixFM& p) {
        p.setFrequency(220.0f);
        p.setModulation(1, 0, 2.0f);
        p.setModulation(0, 0, 0.5f);
        p.setOutput(0, 1.0f);
        for (int op = 0; op < 4; ++op) { p.setAttack(op, 0.001f); p.setSustain(op, 0.6f); }
    };
    r.start = [](MatrixFM& p) { p.noteOn(0.8f); };
    r.step = [](MatrixFM& p, float) { return mono(p.process()); };
    r.setters = {
        S(setFrequency(v), 330.0f), S(setFrequencyGlideTime(v), 0.01f), S(setGlideTime(v), 0.02f),
        S(setModulation(1, 0, v), 3.0f), S(setOutput(1, v), 0.5f), S(setRatio(1, v), 2.0f),
        S(setDetune(1, v), 5.0f), S(setLevel(1, v), 0.7f), S(setAttack(1, v), 0.002f),
        S(setDecay(1, v), 0.1f), S(setSustain(1, v), 0.5f), S(setRelease(1, v), 0.1f),
        S(setVelocitySensitivity(1, v), 0.5f), S(noteOn(v), 0.7f),
    };
    checkAll(r);
}

TEST_CASE("NonFinite: MatrixSynth", "[nonfinite]")
{
    Rig<MatrixSynth> r;
    r.name = "MatrixSynth";
    r.prepare = prepareRate<MatrixSynth>();
    r.configure = [](MatrixSynth& p) {
        using K = MatrixSynth::Kind;
        p.setKind(0, K::Tone); p.setKind(1, K::Fold); p.setKind(2, K::Filter); p.setKind(3, K::Noise);
        p.setFrequency(220.0f);
        p.setShape(0, 0.4f);
        p.setModulation(1, 0, 0.3f); p.setModulation(3, 2, 0.5f); p.setModulation(2, 0, 0.2f);
        p.setOutput(0, 1.0f);
        for (int op = 0; op < 4; ++op) { p.setAttack(op, 0.001f); p.setSustain(op, 0.6f); }
    };
    r.start = [](MatrixSynth& p) { p.noteOn(0.8f); };
    r.step = [](MatrixSynth& p, float) { return mono(p.process()); };
    r.setters = {
        S(setShape(0, v), 0.7f), S(setNoiseWidth(3, v), 0.3f), S(setFoldGain(1, v), 2.0f),
        S(setFoldBias(1, v), 0.2f), S(setFilterResonance(2, v), 0.6f), S(setPitchStart(0, v), 2.0f),
        S(setPitchFall(0, v), 0.1f), S(setModulation(1, 0, v), 0.5f), S(setRatio(1, v), 2.0f),
        S(next().setShape(0, v), 0.7f), S(next().setFrequency(v), 330.0f),
        S(next().setModulation(1, 0, v), 0.5f),
    };
    // Staged values (next()) apply at a note start.
    r.afterSet = [](MatrixSynth& p) { p.noteOn(0.8f); };
    checkAll(r);
}

// --- Banks ------------------------------------------------------------------

TEST_CASE("NonFinite: WavetableBank swap time keeps its value on NaN", "[nonfinite]")
{
    // Swap length in samples is observable through the crossfade: two banks
    // with the same swap time fade identically.
    auto build = [](WavetableBank& b, float swap, bool nanAfter) {
        b.prepare(kSr);
        b.setSwapTime(swap);
        if (nanAfter) b.setSwapTime(kNaN);
        const float saw[4] = { 0.0f, 0.5f, -0.5f, 0.25f };
        b.beginBuild(1);
        b.setFrameSamples(0, saw, 4);
        while (!b.buildStep(1 << 20)) {}
    };
    auto a = std::make_unique<WavetableBank>(), c = std::make_unique<WavetableBank>();
    build(*a, 0.05f, true);
    build(*c, 0.05f, false);
    for (int i = 0; i < kRun; ++i)
    {
        REQUIRE(a->readAt(0.01 * i, 0.01f, 0.0f) == c->readAt(0.01 * i, 0.01f, 0.0f));
        a->advance();
        c->advance();
    }
}
