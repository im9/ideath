#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include <ideath/Biquad.h>
#include <ideath/BitCrusher.h>
#include <ideath/Compressor.h>
#include <ideath/CombFilter.h>
#include <ideath/DelayLine.h>
#include <ideath/Envelope.h>
#include <ideath/FMSynth.h>
#include <ideath/DXFMSynth.h>
#include <ideath/MatrixFM.h>
#include <ideath/MatrixSynth.h>
#include <ideath/FeedbackBuffer.h>
#include <ideath/FunctionGenerator.h>
#include <ideath/GranularProcessor.h>
#include <ideath/HallReverb.h>
#include <ideath/HarmonicOscillator.h>
#include <ideath/BowedString.h>
#include <ideath/LowPassGate.h>
#include <ideath/LowPassGateVoice.h>
#include <ideath/KarplusStrong.h>
#include <ideath/LFO.h>
#include <ideath/ModalResonator.h>
#include <ideath/Noise.h>
#include <ideath/Oscillator.h>
#include <ideath/PeakLimiter.h>
#include <ideath/Portamento.h>
#include <ideath/Reverb.h>
#include <ideath/SVFilter.h>
#include <ideath/Saturation.h>
#include <ideath/ShimmerReverb.h>
#include <ideath/SpringReverb.h>
#include <ideath/TapeDelay.h>
#include <ideath/UnisonOscillator.h>
#include <ideath/Voice.h>
#include <ideath/Wavefolder.h>
#include <ideath/Wavetable.h>
#include <ideath/MultiShapeWavetable.h>
#include <ideath/WavetableBank.h>
#include <ideath/PolyBlep.h>
#include <ideath/Chorus.h>
#include <ideath/Phaser.h>
#include <ideath/Waveshaper.h>
#include <ideath/Crossover.h>
#include <ideath/MultibandDynamics.h>
#include <ideath/Distortion.h>

#include <cmath>
#include <string>

namespace {

constexpr float kSR = 48000.0f;
constexpr int kBlock = 512;
constexpr float kPi = 3.14159265358979323846f;

float sineAt(int i, float freq = 440.0f)
{
    return std::sin(2.0f * kPi * freq * static_cast<float>(i) / kSR);
}

} // namespace

TEST_CASE("Bench: Oscillator", "[bench]")
{
    ideath::Oscillator saw;
    saw.prepare(kSR);
    saw.setFrequency(440.0f);

    BENCHMARK("Oscillator::process (saw)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += saw.process(1.0f);
        return acc;
    };

    ideath::Oscillator square;
    square.prepare(kSR);
    square.setFrequency(440.0f);

    BENCHMARK("Oscillator::process (square)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += square.process(0.0f);
        return acc;
    };
}

TEST_CASE("Bench: SVFilter", "[bench]")
{
    ideath::SVFilter filter;
    filter.prepare(kSR);
    filter.setCutoff(1000.0f);
    filter.setResonance(0.7f);
    filter.setMode(ideath::SVFilter::Mode::Lowpass);

    BENCHMARK("SVFilter::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += filter.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: Biquad", "[bench]")
{
    ideath::Biquad filter;
    filter.setLowpass(1000.0f, 1.0f, kSR);

    BENCHMARK("Biquad::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += filter.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: ADSR Envelope", "[bench]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSR);
    env.setAttack(0.005f);
    env.setDecay(0.1f);
    env.setSustain(0.5f);
    env.setRelease(0.2f);
    env.noteOn();

    BENCHMARK("AdsrEnvelope::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += env.process();
        return acc;
    };
}

TEST_CASE("Bench: Decay Envelope", "[bench]")
{
    ideath::DecayEnvelope env;
    env.prepare(kSR);
    env.setDecay(0.1f);
    env.trigger();

    BENCHMARK("DecayEnvelope::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += env.process();
        return acc;
    };
}

TEST_CASE("Bench: FunctionGenerator", "[bench]")
{
    // Linear curve: hot path is one float add + branch, mirrors a typical
    // slow-modulator workload.
    ideath::FunctionGenerator linear;
    linear.prepare(kSR);
    linear.setRise(0.2f);
    linear.setFall(0.3f);
    linear.setCurve(0.0f);
    linear.setCycle(true);

    BENCHMARK("FunctionGenerator::process (linear, cycle)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += linear.process();
        return acc;
    };

    // Curved variant exercises the pow() shaper on every sample — the
    // realistic worst case for CPU cost.
    ideath::FunctionGenerator curved;
    curved.prepare(kSR);
    curved.setRise(0.2f);
    curved.setFall(0.3f);
    curved.setCurve(0.7f);
    curved.setCycle(true);

    BENCHMARK("FunctionGenerator::process (curve=0.7, cycle)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += curved.process();
        return acc;
    };
}

TEST_CASE("Bench: Wavetable", "[bench]")
{
    ideath::Wavetable wt = ideath::Wavetable::sawTable();
    wt.prepare(kSR);
    wt.setInterpolation(ideath::Wavetable::Interpolation::Linear);
    wt.setFrequency(440.0f);

    BENCHMARK("Wavetable::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += wt.process();
        return acc;
    };
}

TEST_CASE("Bench: MultiShapeWavetable", "[bench]")
{
    // Snap to a single shape (Saw) — measures the steady-state per-sample cost:
    // mipmap level lookup + bilinear table sample + (shape morph with frac=0
    // collapses to one table read).
    ideath::MultiShapeWavetable saw;
    saw.prepare(kSR);
    saw.setFrequency(440.0f);
    saw.setShape(ideath::MultiShapeWavetable::Shape::Saw);

    BENCHMARK("MultiShapeWavetable::process (Saw)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += saw.process();
        return acc;
    };

    // Morph position halfway between Saw and Triangle — the bilinear-crossfade
    // path (two table reads + lerp).  Measures upper-bound per-sample cost.
    ideath::MultiShapeWavetable morph;
    morph.prepare(kSR);
    morph.setFrequency(440.0f);
    morph.setShapePosition(2.5f);

    BENCHMARK("MultiShapeWavetable::process (morph)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += morph.process();
        return acc;
    };

    // Mipmap crossfade on: 440 Hz is in the level with band limit 512 Hz,
    // inside its blend octave (256, 512], so two levels are read and mixed
    // (the option's upper-bound cost; every frequency from 16 Hz to
    // 4096 Hz is inside some level's blend octave).
    ideath::MultiShapeWavetable xfade;
    xfade.prepare(kSR);
    xfade.setFrequency(440.0f);
    xfade.setShape(ideath::MultiShapeWavetable::Shape::Saw);
    xfade.setMipmapCrossfade(true);

    BENCHMARK("MultiShapeWavetable::process (Saw, crossfade)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += xfade.process();
        return acc;
    };

    // Stateless read on a caller-owned double phase.
    double phase = 0.0;
    const float inc = 440.0f / kSR;
    BENCHMARK("MultiShapeWavetable::readAt (Saw)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            acc += saw.readAt(phase, inc, 2.0f);
            phase += inc;
            phase -= std::floor(phase);
        }
        return acc;
    };
}

TEST_CASE("Bench: WavetableBank", "[bench]")
{
    // 16 harmonic frames (saw-like), read between frames 7 and 8 (two
    // frames × two levels: every read blends four table reads).
    static ideath::WavetableBank bank(16);
    bank.prepare(kSR);
    bank.setSwapTime(0.0f); // the build bench below swaps every iteration
    float amps[ideath::WavetableBank::kMaxHarmonics];
    for (int h = 1; h <= ideath::WavetableBank::kMaxHarmonics; ++h)
        amps[h - 1] = 0.5f / static_cast<float>(h);
    auto stage = [&] {
        bank.beginBuild(16);
        for (int f = 0; f < 16; ++f)
            bank.setFrameHarmonics(f, amps, nullptr, ideath::WavetableBank::kMaxHarmonics);
    };
    stage();
    bank.buildAll();

    double phase = 0.0;
    const float inc = 440.0f / kSR;
    BENCHMARK("WavetableBank::readAt (16 frames, pos 7.5)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            acc += bank.readAt(phase, inc, 7.5f);
            bank.advance();
            phase += inc;
            phase -= std::floor(phase);
        }
        return acc;
    };

    // Whole rebuild of the 16 frames (stage + every buildStep): 605 184
    // work units, so ns/unit = mean / 605 184.
    BENCHMARK("WavetableBank build (16 harmonic frames)")
    {
        stage();
        int steps = 0;
        while (!bank.buildStep())
            ++steps;
        return steps;
    };
}

TEST_CASE("Bench: PolyBlep", "[bench]")
{
    // A step and a ramp every 64 samples (a hard sync at 750 Hz) on top of
    // the per-sample pass-through.
    ideath::PolyBlep blep;
    blep.prepare(kSR);
    BENCHMARK("PolyBlep::process (event every 64 samples)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            if ((i & 63) == 0)
            {
                blep.addStep(0.3f, -1.0f);
                blep.addRamp(0.3f, 0.01f);
            }
            acc += blep.process(static_cast<float>(i & 63) * (1.0f / 64.0f));
        }
        return acc;
    };
}

TEST_CASE("Bench: LFO", "[bench]")
{
    ideath::LFO lfo;
    lfo.prepare(kSR);
    lfo.setRate(5.0f);
    lfo.setWaveform(ideath::LFO::Waveform::Sine);

    BENCHMARK("LFO::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += lfo.process();
        return acc;
    };
}

TEST_CASE("Bench: Noise", "[bench]")
{
    ideath::Noise noise;

    BENCHMARK("Noise::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += noise.process();
        return acc;
    };
}

TEST_CASE("Bench: Saturation", "[bench]")
{
    BENCHMARK("Saturation::tanhDrive")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += ideath::Saturation::tanhDrive(sineAt(i), 3.0f);
        return acc;
    };

    ideath::Saturation::AntialiasedTanh adaa;
    adaa.prepare(kSR);
    adaa.setDrive(3.0f);
    BENCHMARK("Saturation::AntialiasedTanh (Adaa)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += adaa.process(sineAt(i));
        return acc;
    };

    ideath::Saturation::AntialiasedTanh adaa2x;
    adaa2x.prepare(kSR);
    adaa2x.setDrive(3.0f);
    adaa2x.setAntialiasing(ideath::Antialiasing::Adaa2x);
    BENCHMARK("Saturation::AntialiasedTanh (Adaa2x)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += adaa2x.process(sineAt(i));
        return acc;
    };

    BENCHMARK("Saturation::softClip")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += ideath::Saturation::softClip(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: BitCrusher", "[bench]")
{
    ideath::BitCrusher crush;
    crush.prepare(kSR);
    crush.setBitDepth(8);
    crush.setDownsampleRate(kSR / 4.0f);

    BENCHMARK("BitCrusher::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += crush.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: DelayLine", "[bench]")
{
    ideath::DelayLine delay;
    delay.prepare(kSR, 1.0f);
    delay.setDelay(0.3f);
    delay.setFeedback(0.5f);
    delay.setMix(0.5f);

    BENCHMARK("DelayLine::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += delay.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: CombFilter", "[bench]")
{
    ideath::CombFilter comb;
    comb.prepare(kSR, 0.05f);
    comb.setDelay(0.01f);
    comb.setFeedback(0.9f);
    comb.setDamp(0.3f);
    comb.setMix(1.0f);

    BENCHMARK("CombFilter::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += comb.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: TapeDelay", "[bench]")
{
    ideath::TapeDelay delay;
    delay.prepare(kSR, 2.0f);
    delay.setDelay(0.3f);
    delay.setFeedback(0.7f);
    delay.setMix(0.5f);
    delay.setWowDepth(0.003f);
    delay.setWowRate(0.4f);
    delay.setFlutterDepth(0.0008f);
    delay.setFlutterRate(4.0f);
    delay.setLowpass(6000.0f);
    delay.setHighpass(80.0f);
    delay.setDrive(2.0f);

    BENCHMARK("TapeDelay::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += delay.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: TapeDelay stereo", "[bench]")
{
    // Heaviest stereo path: two cross-fed loops, both diffusers engaged.
    ideath::TapeDelay delay;
    delay.prepare(kSR, 2.0f);
    delay.setDelay(0.3f);
    delay.setFeedback(0.7f);
    delay.setMix(0.5f);
    delay.setWowDepth(0.003f);
    delay.setFlutterDepth(0.0008f);
    delay.setLowpass(6000.0f);
    delay.setHighpass(80.0f);
    delay.setDiffusion(0.6f);
    delay.setStereoMode(ideath::TapeDelay::StereoMode::PingPong);

    BENCHMARK("TapeDelay::processStereo (ping-pong, diffusion)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            auto [l, r] = delay.processStereo(sineAt(i));
            acc += l + r;
        }
        return acc;
    };
}

TEST_CASE("Bench: Portamento", "[bench]")
{
    ideath::Portamento porta;
    porta.prepare(kSR);
    porta.setTime(0.01f);
    porta.setValue(220.0f);
    porta.setTarget(880.0f);

    BENCHMARK("Portamento::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += porta.process();
        return acc;
    };
}

TEST_CASE("Bench: Wavefolder", "[bench]")
{
    ideath::Wavefolder folder;
    folder.prepare(kSR);
    folder.setDrive(3.0f);
    folder.setMix(1.0f);

    BENCHMARK("Wavefolder::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += folder.process(sineAt(i));
        return acc;
    };

    ideath::Wavefolder dry;
    dry.prepare(kSR);
    dry.setDrive(3.0f);
    dry.setMix(0.0f);
    BENCHMARK("Wavefolder::process (mix 0)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += dry.process(sineAt(i));
        return acc;
    };

    for (auto mode : { ideath::Antialiasing::Adaa, ideath::Antialiasing::Adaa2x })
    {
        ideath::Wavefolder aa;
        aa.prepare(kSR);
        aa.setDrive(3.0f);
        aa.setMix(1.0f);
        aa.setAntialiasing(mode);
        BENCHMARK(mode == ideath::Antialiasing::Adaa ? "Wavefolder::process (Adaa)"
                                                    : "Wavefolder::process (Adaa2x)")
        {
            float acc = 0.0f;
            for (int i = 0; i < kBlock; ++i)
                acc += aa.process(sineAt(i));
            return acc;
        };
    }
}

TEST_CASE("Bench: Waveshaper", "[bench]")
{
    using Mode = ideath::Waveshaper::Mode;
    static const char* kNames[2][3] = {
        { "Waveshaper::process (HardClip)", "Waveshaper::process (HardClip, Adaa)",
          "Waveshaper::process (HardClip, Adaa2x)" },
        { "Waveshaper::process (Asymmetric)", "Waveshaper::process (Asymmetric, Adaa)",
          "Waveshaper::process (Asymmetric, Adaa2x)" },
    };
    for (Mode mode : { Mode::HardClip, Mode::Asymmetric })
    {
        int k = 0;
        for (auto aa : { ideath::Antialiasing::Off, ideath::Antialiasing::Adaa,
                         ideath::Antialiasing::Adaa2x })
        {
            ideath::Waveshaper ws;
            ws.prepare(kSR);
            ws.setMode(mode);
            ws.setDrive(8.0f);
            ws.setBias(0.5f);
            ws.setAntialiasing(aa);
            BENCHMARK(kNames[mode == Mode::Asymmetric][k++])
            {
                float acc = 0.0f;
                for (int i = 0; i < kBlock; ++i)
                    acc += ws.process(sineAt(i));
                return acc;
            };
        }
    }
}

TEST_CASE("Bench: Distortion", "[bench]")
{
    using Mode = ideath::Distortion::Mode;
    // Defaults (the bare path), then each preset's voicing (every stage on).
    for (auto aa : { ideath::Antialiasing::Off, ideath::Antialiasing::Adaa, ideath::Antialiasing::Adaa2x })
    {
        static const char* kNames[3][3] = {
            { "Distortion::process (defaults)", "Distortion::process (defaults, Adaa)",
              "Distortion::process (defaults, Adaa2x)" },
            { "Distortion::process (od voicing)", "Distortion::process (od voicing, Adaa)",
              "Distortion::process (od voicing, Adaa2x)" },
            { "Distortion::process (fuzz voicing)", "Distortion::process (fuzz voicing, Adaa)",
              "Distortion::process (fuzz voicing, Adaa2x)" },
        };
        const int a = aa == ideath::Antialiasing::Off ? 0 : aa == ideath::Antialiasing::Adaa ? 1 : 2;
        for (int v = 0; v < 3; ++v)
        {
            ideath::Distortion d;
            d.prepare(kSR);
            d.setAntialiasing(aa);
            if (v == 1)
            {
                d.setDrive(18.0f);
                d.setBias(0.25f);
                d.setTight(200.0f, 12.0f);
                d.setTone(5000.0f);
                d.setBloom(0.5f);
                d.setSag(3.0f);
            }
            else if (v == 2)
            {
                d.setMode(Mode::Fuzz);
                d.setDrive(30.0f);
                d.setBias(0.5f);
                d.setTone(6000.0f);
                d.setBloom(0.3f);
                d.setStarve(0.2f);
            }
            BENCHMARK(kNames[v][a])
            {
                float acc = 0.0f;
                for (int i = 0; i < kBlock; ++i)
                    acc += d.process(sineAt(i));
                return acc;
            };
        }
    }
}

TEST_CASE("Bench: Crossover", "[bench]")
{
    for (int bands : { 2, 3 })
    {
        ideath::Crossover xo;
        xo.prepare(kSR);
        xo.setBandCount(bands);
        xo.setFrequencies(200.0f, 2000.0f);
        BENCHMARK(bands == 2 ? "Crossover::process (2 bands)" : "Crossover::process (3 bands)")
        {
            float acc = 0.0f;
            for (int i = 0; i < kBlock; ++i)
            {
                const auto b = xo.process(sineAt(i));
                acc += b.low + b.mid + b.high;
            }
            return acc;
        };
    }

    // Host moving both splits once per block (two tan() per block).
    ideath::Crossover mod;
    mod.prepare(kSR);
    int block = 0;
    BENCHMARK("Crossover::process (3 bands, splits moved per block)")
    {
        mod.setFrequencies(200.0f + static_cast<float>(block % 64), 2000.0f + static_cast<float>(block % 64));
        ++block;
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            const auto b = mod.process(sineAt(i));
            acc += b.low + b.mid + b.high;
        }
        return acc;
    };
}

TEST_CASE("Bench: MultibandDynamics", "[bench]")
{
    ideath::MultibandDynamics mono;
    mono.prepare(kSR);
    mono.setDepth(0.8f);
    BENCHMARK("MultibandDynamics::process (mono)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += mono.process(0.5f * sineAt(i));
        return acc;
    };

    ideath::MultibandDynamics st;
    st.prepare(kSR);
    st.setDepth(0.8f);
    BENCHMARK("MultibandDynamics::process (stereo linked)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            float l = 0.5f * sineAt(i), r = 0.3f * sineAt(i, 660.0f);
            st.process(l, r);
            acc += l + r;
        }
        return acc;
    };
}

TEST_CASE("Bench: Compressor", "[bench]")
{
    ideath::Compressor comp;
    comp.prepare(kSR);
    comp.setThreshold(-12.0f);
    comp.setRatio(4.0f);
    comp.setAttack(0.005f);
    comp.setRelease(0.05f);
    comp.setMakeup(0.0f);
    comp.setKnee(6.0f);

    BENCHMARK("Compressor::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += comp.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: PeakLimiter", "[bench]")
{
    ideath::PeakLimiter limiter;
    limiter.prepare(kSR);
    limiter.setThreshold(-1.0f);
    limiter.setRelease(0.005f);
    limiter.setLookahead(0.005f);

    BENCHMARK("PeakLimiter::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += limiter.process(sineAt(i) * 1.5f);
        return acc;
    };

    ideath::PeakLimiter stereo;
    stereo.prepare(kSR);
    stereo.setThreshold(-1.0f);
    stereo.setRelease(0.005f);
    stereo.setLookahead(0.005f);
    BENCHMARK("PeakLimiter::processStereo")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            const float x = sineAt(i) * 1.5f;
            const auto [l, r] = stereo.processStereo(x, 0.7f * x);
            acc += l + r;
        }
        return acc;
    };
}

TEST_CASE("Bench: Reverb", "[bench]")
{
    ideath::Reverb reverb;
    reverb.prepare(kSR);
    reverb.setSize(0.8f);
    reverb.setDamp(0.3f);
    reverb.setMix(0.5f);

    BENCHMARK("Reverb::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            auto [l, r] = reverb.process(sineAt(i));
            acc += l + r;
        }
        return acc;
    };
}

TEST_CASE("Bench: HallReverb", "[bench]")
{
    ideath::HallReverb reverb;
    reverb.prepare(kSR);
    reverb.setSize(0.8f);
    reverb.setDamp(0.3f);
    reverb.setPreDelay(0.02f);
    reverb.setModDepth(0.2f);
    reverb.setMix(0.5f);

    BENCHMARK("HallReverb::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            auto [l, r] = reverb.process(sineAt(i));
            acc += l + r;
        }
        return acc;
    };
}

TEST_CASE("Bench: SpringReverb", "[bench]")
{
    // HallReverb's settings, so the two rows compare directly.
    ideath::SpringReverb reverb;
    reverb.prepare(kSR);
    reverb.setSize(0.8f);
    reverb.setDamp(0.3f);
    reverb.setPreDelay(0.02f);
    reverb.setModDepth(0.2f);
    reverb.setMix(0.5f);

    BENCHMARK("SpringReverb::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            auto [l, r] = reverb.process(sineAt(i));
            acc += l + r;
        }
        return acc;
    };
}

TEST_CASE("Bench: ShimmerReverb", "[bench]")
{
    ideath::ShimmerReverb reverb;
    reverb.prepare(kSR);
    reverb.setSize(0.8f);
    reverb.setDamp(0.3f);
    reverb.setShimmer(0.5f);
    reverb.setMix(0.5f);

    BENCHMARK("ShimmerReverb::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            auto [l, r] = reverb.process(sineAt(i));
            acc += l + r;
        }
        return acc;
    };
}

TEST_CASE("Bench: ShimmerReverb two voices", "[bench]")
{
    // Both voices active (+24 / −24: the largest buffer reads).  Splice
    // cost does not depend on the interval — every grain restarts once per
    // 100 ms period and searches a fixed span.
    ideath::ShimmerReverb reverb;
    reverb.prepare(kSR);
    reverb.setSize(0.8f);
    reverb.setDamp(0.3f);
    reverb.setShimmer(0.8f);
    reverb.setVoicePitch(0, 24.0f);
    reverb.setVoicePitch(1, -24.0f);
    reverb.setVoiceLevel(1, 1.0f);
    reverb.setMix(0.5f);

    BENCHMARK("ShimmerReverb::process (two voices)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            auto [l, r] = reverb.process(sineAt(i));
            acc += l + r;
        }
        return acc;
    };
}

TEST_CASE("Bench: UnisonOscillator", "[bench]")
{
    ideath::UnisonOscillator osc;
    osc.prepare(kSR);
    osc.setVoiceCount(5);
    osc.setFrequency(440.0f);
    osc.setDetune(20.0f);

    BENCHMARK("UnisonOscillator::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += osc.process(1.0f);
        return acc;
    };

    // Host pattern: 7 voices, detune re-set every sample, drift on.
    ideath::UnisonOscillator drift;
    drift.prepare(kSR);
    drift.setVoiceCount(7);
    drift.setFrequency(440.0f);
    drift.setDetune(20.0f);
    drift.setDriftAmount(5.0f);
    BENCHMARK("UnisonOscillator::process (7 v, drift, setDetune/sample)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            drift.setDetune(20.0f);
            acc += drift.process(1.0f);
        }
        return acc;
    };

    // Host pattern: 7 voices, frequency pushed every sample, note held.
    ideath::UnisonOscillator held;
    held.prepare(kSR);
    held.setVoiceCount(7);
    held.setDetune(20.0f);
    BENCHMARK("UnisonOscillator::process (7 v, setFrequency/sample)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            held.setFrequency(440.0f);
            acc += held.process(1.0f);
        }
        return acc;
    };
}

TEST_CASE("Bench: FMSynth", "[bench]")
{
    ideath::FMSynth fm;
    fm.prepare(kSR);
    fm.setAlgorithm(0);
    for (int op = 0; op < ideath::FMSynth::kNumOperators; ++op)
    {
        fm.setRatio(op, 1.0f + 0.5f * static_cast<float>(op));
        fm.setLevel(op, op == 0 ? 1.0f : 0.5f);
        fm.setFeedback(op, op == 0 ? 0.2f : 0.0f);
        fm.setAttack(op, 0.005f);
        fm.setDecay(op, 0.1f);
        fm.setSustain(op, 0.5f);
        fm.setRelease(op, 0.2f);
    }
    fm.noteOn(440.0f);

    BENCHMARK("FMSynth::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += fm.process();
        return acc;
    };
}

TEST_CASE("Bench: DXFMSynth", "[bench]")
{
    // Algorithm 0 (DX7 algo 1) — two carriers, four modulators in two stacks.
    // Realistic "DX7 brass" config: all six ops contribute to the render.
    ideath::DXFMSynth fm;
    fm.prepare(kSR);
    fm.setAlgorithm(0);
    for (int op = 0; op < ideath::DXFMSynth::kNumOperators; ++op)
    {
        fm.setRatio(op, 1.0f + 0.5f * static_cast<float>(op));
        fm.setLevel(op, op >= 3 ? 1.0f : 0.6f);
        fm.setFeedback(op, op == 0 ? 0.5f : 0.0f);
        fm.setAttack(op, 0.005f);
        fm.setDecay(op, 0.1f);
        fm.setSustain(op, 0.5f);
        fm.setRelease(op, 0.2f);
    }
    fm.noteOn(440.0f);

    BENCHMARK("DXFMSynth::process (algo 1)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += fm.process();
        return acc;
    };

    // Algorithm 31 (DX7 algo 32) — all 6 carriers, additive.  Same operator
    // count to render but no inter-op modulation (modIn always 0).  Measures
    // upper bound on the carrier-summing path.
    ideath::DXFMSynth fmAdd;
    fmAdd.prepare(kSR);
    fmAdd.setAlgorithm(31);
    for (int op = 0; op < ideath::DXFMSynth::kNumOperators; ++op)
    {
        fmAdd.setRatio(op, 1.0f + 0.5f * static_cast<float>(op));
        fmAdd.setLevel(op, 0.7f);
        fmAdd.setAttack(op, 0.005f);
        fmAdd.setSustain(op, 1.0f);
    }
    fmAdd.noteOn(440.0f);

    BENCHMARK("DXFMSynth::process (algo 32, additive)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += fmAdd.process();
        return acc;
    };
}

namespace {

// Drum-style patch: carrier 0, modulators 1 and 2 into it, 3 → 1, feedback
// on 2, base pitch set every sample (a kick's per-sample pitch drop).  Every
// operator sounds (sustain > 0) so every sin() runs — on MatrixFM6 that
// includes operators 4 and 5, which the drum patch leaves unrouted.
// `full` sets every matrix entry non-zero (all N² paths, loops included).
template <class FM>
void configureMatrixFM(FM& fm, bool full)
{
    fm.prepare(kSR);
    for (int op = 0; op < FM::kNumOperators; ++op)
    {
        fm.setRatio(op, 1.0f + 0.73f * static_cast<float>(op));
        fm.setAttack(op, 0.001f);
        fm.setDecay(op, 0.1f);
        fm.setSustain(op, 0.5f);
        fm.setRelease(op, 0.2f);
        if (full)
            for (int dst = 0; dst < FM::kNumOperators; ++dst)
                fm.setModulation(op, dst, 1.0f + 0.25f * static_cast<float>(dst));
    }
    fm.setModulation(1, 0, 3.0f);
    fm.setModulation(2, 0, 1.5f);
    fm.setModulation(3, 1, 2.0f);
    fm.setModulation(2, 2, 0.8f);
    fm.noteOn(1.0f);
}

template <class FM>
void benchMatrixFM(const std::string& name)
{
    FM drum;
    configureMatrixFM(drum, false);
    BENCHMARK(name + "::process (drum, setFrequency/sample)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            drum.setFrequency(60.0f + static_cast<float>(i));
            acc += drum.process();
        }
        return acc;
    };

    // Every matrix entry non-zero — the modulation sums are always
    // computed, so this bounds the routing cost.
    FM full;
    configureMatrixFM(full, true);
    BENCHMARK(name + "::process (full matrix)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += full.process();
        return acc;
    };

    // Same drum patch at 2× oversampling: two renders + halfband decimation.
    FM drum2x;
    drum2x.setOversampling(true);
    configureMatrixFM(drum2x, false);
    BENCHMARK(name + "::process (drum, 2x oversampling)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            drum2x.setFrequency(60.0f + static_cast<float>(i));
            acc += drum2x.process();
        }
        return acc;
    };

    // Live rewiring: a matrix entry changed every block keeps the glide loop
    // (N² + 2N glides ticked per sample) running for 480 of every 512
    // samples.
    FM rewire;
    configureMatrixFM(rewire, false);
    float index = 0.0f;
    BENCHMARK(name + "::process (gliding every block)")
    {
        index = index > 6.0f ? 0.0f : index + 0.5f;
        rewire.setModulation(1, 0, index);
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += rewire.process();
        return acc;
    };

    // Pitch glides always moving: ratio glides on and a 50 ms frequency
    // glide, both retargeted every block (≈ 11 ms), so every sample ticks
    // N ratio glides (an exp2 each) and the frequency glide (one more).
    FM pitch;
    pitch.setRatioGlide(true);
    pitch.setGlideTime(0.05f);
    pitch.setFrequencyGlideTime(0.05f);
    configureMatrixFM(pitch, false);
    int step = 0;
    BENCHMARK(name + "::process (pitch gliding every block)")
    {
        step = (step + 1) % 8;
        pitch.setFrequency(60.0f + 20.0f * static_cast<float>(step));
        for (int op = 0; op < FM::kNumOperators; ++op)
            pitch.setRatio(op, 1.0f + 0.73f * static_cast<float>(op) + 0.1f * static_cast<float>(step));
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += pitch.process();
        return acc;
    };
}

} // namespace

TEST_CASE("Bench: MatrixFM", "[bench]")
{
    benchMatrixFM<ideath::MatrixFM>("MatrixFM");
    benchMatrixFM<ideath::MatrixFM6>("MatrixFM6");
}

namespace {

// MatrixSynth6 with the MatrixFM drum patch, every operator a Tone at
// shape 0 (amounts = radians / kMaxModIndex): the same samples as
// MatrixFM6, so the difference is the cost of the extended operator.
void configureMatrixSynthSine(ideath::MatrixSynth6& s)
{
    s.prepare(kSR);
    const float k = ideath::MatrixSynth6::kMaxModIndex;
    for (int op = 0; op < 6; ++op)
    {
        s.setRatio(op, 1.0f + 0.73f * static_cast<float>(op));
        s.setAttack(op, 0.001f);
        s.setDecay(op, 0.1f);
        s.setSustain(op, 0.5f);
        s.setRelease(op, 0.2f);
    }
    s.setModulation(1, 0, 3.0f / k);
    s.setModulation(2, 0, 1.5f / k);
    s.setModulation(3, 1, 2.0f / k);
    s.setModulation(2, 2, 0.8f / k);
    s.noteOn(1.0f);
}

// One operator of every kind sounding: Tone (shape 0.5, between triangle
// and saw: two table reads at two levels) phase-modulated by a sine, Noise
// into a resonant Filter, Ring and Fold fed by the Tone; Tone, Fold and
// Filter heard.  Every operator sustains, so every path runs every sample.
// `variant` 1 moves every value slightly and makes operator 5 a Ring, so
// alternating variants changes every staged value (no setter returns early).
template <class T>
void mixedMatrixSynthPatch(T& t, int variant = 0)
{
    using K = ideath::MatrixKind;
    const float v = 0.01f * static_cast<float>(variant);
    const K kinds[6] = { K::Tone, K::Noise, K::Ring, K::Fold, K::Filter, variant ? K::Ring : K::Tone };
    for (int op = 0; op < 6; ++op)
    {
        t.setKind(op, kinds[op]);
        t.setRatio(op, 1.0f + 0.73f * static_cast<float>(op) + v);
        t.setAttack(op, 0.001f + v * 0.01f);
        t.setDecay(op, 0.1f + v);
        t.setSustain(op, 0.5f + v);
        t.setRelease(op, 0.2f + v);
        t.setOutput(op, op == 0 || op == 3 || op == 4 ? 1.0f - v : 0.0f);
    }
    t.setShape(0, 0.5f + v);
    t.setShape(2, 0.8f + v);
    t.setShape(3, v);
    t.setNoiseWidth(1, 0.2f + v);
    t.setFoldGain(3, 3.0f + v);
    t.setFoldBias(3, 0.2f + v);
    t.setFilterResonance(4, 0.6f + v);
    t.setModulation(5, 0, 0.2f + v);
    t.setModulation(1, 4, 1.0f - v);
    t.setModulation(0, 2, 0.8f + v);
    t.setModulation(2, 3, 0.5f + v);
}

} // namespace

TEST_CASE("Bench: MatrixSynth", "[bench]")
{
    ideath::MatrixSynth6 sine;
    configureMatrixSynthSine(sine);
    BENCHMARK("MatrixSynth6::process (all-sine drum, setFrequency/sample)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            sine.setFrequency(60.0f + static_cast<float>(i));
            acc += sine.process();
        }
        return acc;
    };

    ideath::MatrixSynth6 mixed;
    mixed.prepare(kSR);
    mixedMatrixSynthPatch(mixed);
    mixed.setFrequency(110.0f);
    mixed.noteOn(1.0f);
    BENCHMARK("MatrixSynth6::process (mixed kinds)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += mixed.process();
        return acc;
    };

    ideath::MatrixSynth6 mixed2x;
    mixed2x.setOversampling(true);
    mixed2x.prepare(kSR);
    mixedMatrixSynthPatch(mixed2x);
    mixed2x.setFrequency(110.0f);
    mixed2x.noteOn(1.0f);
    BENCHMARK("MatrixSynth6::process (mixed kinds, 2x oversampling)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += mixed2x.process();
        return acc;
    };

    // Restage every value of the mixed patch and retrigger once per block
    // (a per-step patch on every hit): staging writes, the apply pass at the
    // note start and the 1 ms retrigger fade, amortised over the block.
    // The two variants alternate, so every staged value differs from the
    // live one and every setter does its full work (kind change included).
    ideath::MatrixSynth6 restaged;
    restaged.prepare(kSR);
    mixedMatrixSynthPatch(restaged);
    restaged.setFrequency(110.0f);
    restaged.noteOn(1.0f);
    int variant = 0;
    BENCHMARK("MatrixSynth6::process (mixed, restage all + noteOn per block)")
    {
        variant ^= 1;
        mixedMatrixSynthPatch(restaged.next(), variant);
        restaged.next().setFrequency(110.0f + static_cast<float>(variant));
        restaged.noteOn(1.0f);
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += restaged.process();
        return acc;
    };
}

TEST_CASE("Bench: Voice", "[bench]")
{
    ideath::Voice voice;
    voice.prepare(kSR);
    voice.setSource(ideath::Voice::Source::Oscillator);
    voice.setAttack(0.005f);
    voice.setDecay(0.1f);
    voice.setSustain(0.5f);
    voice.setRelease(0.2f);
    voice.noteOn(440.0f);

    BENCHMARK("Voice::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += voice.process();
        return acc;
    };
}

TEST_CASE("Bench: Voice (LP filter, Q=4)", "[bench]")
{
    ideath::Voice voice;
    voice.prepare(kSR);
    voice.setSource(ideath::Voice::Source::Oscillator);
    voice.setAttack(0.005f);
    voice.setDecay(0.1f);
    voice.setSustain(0.5f);
    voice.setRelease(0.2f);
    voice.setFilter(ideath::Voice::FilterType::Lowpass, 1000.0f, 4.0f);
    voice.noteOn(440.0f);

    BENCHMARK("Voice::process (LP filter)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += voice.process();
        return acc;
    };
}

TEST_CASE("Bench: FeedbackBuffer", "[bench]")
{
    ideath::FeedbackBuffer buffer;
    buffer.prepare(kSR, 30.0f);
    buffer.setFeedback(0.7f);
    buffer.setMix(1.0f);
    buffer.record();
    for (int i = 0; i < kBlock; ++i)
        buffer.process(sineAt(i));
    buffer.stop();
    buffer.play();

    BENCHMARK("FeedbackBuffer::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += buffer.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: KarplusStrong", "[bench]")
{
    // Re-pluck every 2× block to keep the loop alive across the benchmark
    // window without dominating the hot path. The dominant cost is the
    // delay-line readDelay (linear interp) + one-pole LP + the loop-gain
    // multiply. Each pluck reads its ~1 ms burst ahead once (to cancel its
    // sum) and the exciter adds one constant per sample for one loop length
    // (≈ 217 of every 256 samples here — far denser than a played part).
    ideath::KarplusStrong ks;
    ks.prepare(kSR);
    ks.setFrequency(220.0f);
    ks.setDecay(1.0f);
    ks.setDamping(0.3f);
    ks.setExciter(1.0f);
    ks.pluck();

    BENCHMARK("KarplusStrong::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            if ((i % (kBlock / 2)) == 0) ks.pluck();
            acc += ks.process();
        }
        return acc;
    };

    // Exciter tone 0 (soft): the burst and its LP tail run through the tone
    // one-pole for the whole correction window, and each pluck's read-ahead
    // also runs the burst through it (plus one pow for the tail's sum).
    ideath::KarplusStrong soft;
    soft.prepare(kSR);
    soft.setFrequency(220.0f);
    soft.setDecay(1.0f);
    soft.setDamping(0.3f);
    soft.setExciter(1.0f);
    soft.setExciterTone(0.0f);
    soft.pluck();

    BENCHMARK("KarplusStrong::process (tone 0)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            if ((i % (kBlock / 2)) == 0) soft.pluck();
            acc += soft.process();
        }
        return acc;
    };
}

TEST_CASE("Bench: ModalResonator", "[bench]")
{
    // 8-partial bell, harmonic ratios, modest decay. Strike once before
    // the BENCHMARK block so every measured iteration runs the steady
    // partial-ring hot path (which is the realistic workload for a held
    // bell tail). At default 8 partials the inner loop runs 8 BPs per
    // sample (each multiplied by its cached Q).
    ideath::ModalResonator modal8;
    modal8.prepare(kSR);
    modal8.setPartialCount(8);
    modal8.setFundamental(220.0f);
    for (int i = 0; i < 8; ++i)
        modal8.setPartialDecay(i, 1.0f);
    modal8.strike(1.0f);

    BENCHMARK("ModalResonator::process (8 partials)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += modal8.process();
        return acc;
    };

    // 16-partial worst-case: every mode alive, max parallelism.
    ideath::ModalResonator modal16;
    modal16.prepare(kSR);
    modal16.setPartialCount(ideath::ModalResonator::kMaxPartials);
    modal16.setFundamental(110.0f);  // low fund keeps all 16 partials under Nyquist
    for (int i = 0; i < ideath::ModalResonator::kMaxPartials; ++i)
        modal16.setPartialDecay(i, 1.0f);
    modal16.strike(1.0f);

    BENCHMARK("ModalResonator::process (16 partials)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += modal16.process();
        return acc;
    };

    // The same bell gliding: every 32 samples the pitch moves and each of
    // the 16 ringing partials is redesigned and its ring carried over.
    float hz = 110.0f;
    BENCHMARK("ModalResonator::process (16 partials, retuned every 32)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            if (i % 32 == 0)
            {
                hz = hz > 220.0f ? 110.0f : hz * 1.001f;
                modal16.setFundamental(hz);
            }
            acc += modal16.process();
        }
        return acc;
    };
}

TEST_CASE("Bench: GranularProcessor", "[bench]")
{
    // Representative config: grainRate × grainSize = 200 · 0.04 = 8.0
    // expected overlap → keeps ~8 grains in flight at steady state, which
    // is the realistic worst case before the pool of 16 saturates. The
    // hot path then runs an 8-grain inner loop: a linear-interp buffer
    // read + a cos() Hann + a couple of float adds per grain, all behind
    // a deterministic xorshift32 RNG that only fires on spawn boundaries.
    ideath::GranularProcessor gp;
    gp.prepare(kSR, static_cast<int>(kSR));   // 1 s ring buffer
    gp.setGrainRate(200.0f);
    gp.setGrainSize(0.04f);
    gp.setPitchSpread(5.0f);
    gp.setPositionScatter(0.5f);

    // Warm: fill buffer and let ~8 grains spin up before the timed block.
    for (int i = 0; i < static_cast<int>(kSR); ++i)
    {
        gp.writeSample(sineAt(i));
        (void)gp.process();
    }

    BENCHMARK("GranularProcessor::process")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            gp.writeSample(sineAt(i));
            acc += gp.process();
        }
        return acc;
    };

    // Same cloud with the optional paths on: a read-modify-write per
    // writeSample and a seam-distance check per reverse grain.
    gp.setSos(0.5f);
    gp.setPlaybackDirection(true);
    for (int i = 0; i < static_cast<int>(kSR); ++i)
    {
        gp.writeSample(sineAt(i));
        (void)gp.process();
    }

    BENCHMARK("GranularProcessor::process reverse + SOS")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            gp.writeSample(sineAt(i));
            acc += gp.process();
        }
        return acc;
    };

    // A host that sets the rate every sample (a modulated rate), with the
    // rate moving so the keep-phase rescale runs on every call: 150-250 Hz
    // around the same 200 Hz cloud.  The setGrainRate row is the same loop
    // with the plain setter, so the difference is the rescale's cost.
    auto rateAt = [](int i) { return 200.0f + 50.0f * sineAt(i); };
    for (bool keep : {false, true})
    {
        ideath::GranularProcessor rp;
        rp.prepare(kSR, static_cast<int>(kSR));
        rp.setGrainRate(200.0f);
        rp.setGrainSize(0.04f);
        rp.setPitchSpread(5.0f);
        rp.setPositionScatter(0.5f);
        for (int i = 0; i < static_cast<int>(kSR); ++i)
        {
            rp.writeSample(sineAt(i));
            (void)rp.process();
        }

        BENCHMARK(keep ? "GranularProcessor::process + setGrainRateKeepingPhase/sample"
                       : "GranularProcessor::process + setGrainRate/sample")
        {
            float acc = 0.0f;
            for (int i = 0; i < kBlock; ++i)
            {
                if (keep) rp.setGrainRateKeepingPhase(rateAt(i));
                else      rp.setGrainRate(rateAt(i));
                rp.writeSample(sineAt(i));
                acc += rp.process();
            }
            return acc;
        };
    }
}

TEST_CASE("Bench: LowPassGate", "[bench]")
{
    // Realistic Ping config: trigger once, let the envelope settle into
    // Decay (where most of the LPG's runtime lives — the attack phase
    // is sub-millisecond).  Carrier is a 440 Hz sine; the LPG runs an
    // exp + Biquad coefficient recompute + Biquad process + multiply
    // per sample.
    ideath::LowPassGate lpg;
    lpg.prepare(kSR);
    lpg.setBrightness(0.7f);
    lpg.setDamping(1.0f);   // long fall — envelope stays > kSilenceThreshold for the whole bench
    lpg.trigger(1.0f);
    for (int i = 0; i < static_cast<int>(kSR * 0.01f); ++i)
        (void)lpg.process(sineAt(i));

    BENCHMARK("LowPassGate::process (Decay stage)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += lpg.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: LowPassGateVoice", "[bench]")
{
    // The bundled voice adds a saw↔square Oscillator (≈ 5.5 ns/sample
    // per Oscillator bench row) to the LPG cost.  Realistic Ping use
    // case is pinged-once + steady ring.
    ideath::LowPassGateVoice voice;
    voice.prepare(kSR);
    voice.setFrequency(440.0f);
    voice.setTone(1.0f);
    voice.setBrightness(0.7f);
    voice.setDamping(1.0f);
    voice.ping(1.0f);
    for (int i = 0; i < static_cast<int>(kSR * 0.01f); ++i)
        (void)voice.process();

    BENCHMARK("LowPassGateVoice::process (Decay stage)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += voice.process();
        return acc;
    };
}

TEST_CASE("Bench: BowedString", "[bench]")
{
    // Steady-state config: bow held on, moderate
    // pressure and damping.  The inner loop is two buffer reads (one
    // linearly interpolated), the bridge low-pass, the bow table (one
    // divide, no transcendental) and the bow-speed smoother.
    ideath::BowedString b;
    b.prepare(kSR);
    b.setFrequency(220.0f);
    b.setPressure(0.6f);
    b.setPosition(0.2f);
    b.setDamping(0.3f);
    b.setBowVelocity(0.3f);

    // Warm: 1 s of bowing so the loop is in steady state before timing.
    for (int i = 0; i < static_cast<int>(kSR); ++i)
        (void)b.process();

    BENCHMARK("BowedString::process (steady bow)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += b.process();
        return acc;
    };
}

TEST_CASE("Bench: HarmonicOscillator", "[bench]")
{
    // 8-partial config — representative LOW+MID-band usage, the common case
    // for a band-driven additive voice. Inner loop runs 8 sin() calls
    // per sample after the amp==0 skip filters out HIGH-band partials.
    ideath::HarmonicOscillator h8;
    h8.prepare(kSR);
    h8.setFrequency(220.0f);
    h8.setPartialCount(8);
    h8.setBands(1.0f, 1.0f, 0.0f, 0.0f);

    BENCHMARK("HarmonicOscillator::process (8 partials)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += h8.process();
        return acc;
    };

    // 32-partial worst case: low fundamental keeps every partial below
    // Nyquist guard, all amps non-zero so no skip. This is the bound the
    // iPhone-class CPU budget must absorb for a single additive voice.
    ideath::HarmonicOscillator h32;
    h32.prepare(kSR);
    h32.setFrequency(55.0f);   // 55 × 32 = 1760 Hz, all 32 alive
    h32.setPartialCount(ideath::HarmonicOscillator::kMaxPartials);
    h32.setBands(1.0f, 1.0f, 1.0f, 0.0f);

    BENCHMARK("HarmonicOscillator::process (32 partials)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += h32.process();
        return acc;
    };
}

TEST_CASE("Bench: Chorus", "[bench]")
{
    // Representative ambient-pad config: 3 voices, moderate depth, mid-Hz LFO.
    // Inner loop per sample: N × (fractional read + sin lookup for LFO
    // phase-offset) + write with feedback + mix.  Cost scales linearly with
    // voice count (dominated by the sin() call per voice inside voiceDelay()).
    ideath::Chorus ch3;
    ch3.prepare(kSR);
    ch3.setVoiceCount(3);
    ch3.setRate(0.5f);
    ch3.setDepth(3.0f);
    ch3.setSpread(0.5f);
    ch3.setFeedback(0.2f);
    ch3.setMix(0.5f);

    BENCHMARK("Chorus::process (3 voices)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += ch3.process(sineAt(i));
        return acc;
    };

    // 8-voice worst case: max parallelism the primitive supports.
    ideath::Chorus ch8;
    ch8.prepare(kSR);
    ch8.setVoiceCount(8);
    ch8.setRate(0.5f);
    ch8.setDepth(3.0f);
    ch8.setSpread(1.0f);
    ch8.setFeedback(0.2f);
    ch8.setMix(0.5f);

    BENCHMARK("Chorus::process (8 voices)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += ch8.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: Phaser", "[bench]")
{
    // 4-stage default: MXR-style classic phaser topology.  Inner loop per
    // sample: 1 × sin (LFO) + 1 × exp2 (log-freq map) + 1 × tan (allpass
    // coeff) + N × (multiply-add-store per stage) + 1 × tanh (feedback tap).
    // Cost is dominated by the transcendentals — the per-stage inner cost
    // is small.
    ideath::Phaser ph4;
    ph4.prepare(kSR);
    ph4.setStages(4);
    ph4.setRate(0.5f);
    ph4.setDepth(0.6f);
    ph4.setCenterHz(800.0f);
    ph4.setFeedback(0.5f);
    ph4.setMix(0.5f);

    BENCHMARK("Phaser::process (4 stages)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += ph4.process(sineAt(i));
        return acc;
    };

    // 8-stage worst case: deeper resonance, denser notch structure.
    ideath::Phaser ph8;
    ph8.prepare(kSR);
    ph8.setStages(8);
    ph8.setRate(0.5f);
    ph8.setDepth(0.6f);
    ph8.setCenterHz(800.0f);
    ph8.setFeedback(0.5f);
    ph8.setMix(0.5f);

    BENCHMARK("Phaser::process (8 stages)")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            acc += ph8.process(sineAt(i));
        return acc;
    };
}

TEST_CASE("Bench: Reference chain", "[bench]")
{
    ideath::Oscillator osc;
    osc.prepare(kSR);
    osc.setFrequency(440.0f);

    ideath::SVFilter filter;
    filter.prepare(kSR);
    filter.setCutoff(800.0f);
    filter.setResonance(0.6f);
    filter.setMode(ideath::SVFilter::Mode::Lowpass);

    ideath::AdsrEnvelope env;
    env.prepare(kSR);
    env.setAttack(0.005f);
    env.setDecay(0.1f);
    env.setSustain(0.5f);
    env.setRelease(0.2f);
    env.noteOn();

    ideath::Reverb reverb;
    reverb.prepare(kSR);
    reverb.setSize(0.8f);
    reverb.setDamp(0.3f);
    reverb.setMix(0.5f);

    BENCHMARK("Osc -> SVFilter -> ADSR -> Saturation -> Reverb")
    {
        float acc = 0.0f;
        for (int i = 0; i < kBlock; ++i)
        {
            float sample = osc.process(1.0f);
            sample = filter.process(sample);
            sample *= env.process();
            sample = ideath::Saturation::tanhDrive(sample, 2.0f);
            auto [l, r] = reverb.process(sample);
            acc += l + r;
        }
        return acc;
    };
}
