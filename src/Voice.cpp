#include "ideath/Voice.h"
#include "ideath/Saturation.h"
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

void Voice::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    osc_.prepare(sampleRate_);
    wt_.prepare(sampleRate_);
    env_.prepare(sampleRate_);
    filter_.prepare(sampleRate_);
    lfo_.prepare(sampleRate_);
    porta_.prepare(sampleRate_);
    crush_.prepare(sampleRate_);
    reset();
}

void Voice::reset()
{
    osc_.reset();
    wt_.reset();
    noise_.reset();
    env_.reset();
    lfo_.reset();
    porta_.reset();
    hasPitch_ = false;
    hasGlideStart_ = false;
    crush_.reset();
    filter_.reset();
    velocity_ = 1.0f;
}

void Voice::noteOn(float freqHz, float velocity)
{
    // A note with a non-finite pitch or velocity is dropped.
    if (!std::isfinite(freqHz) || !std::isfinite(velocity)) return;
    noteFreq_ = freqHz;
    velocity_ = velocity;
    // A glideFrom() pitch replaces the previous note's.  With neither, the
    // note starts on its own: gliding from the reset value (0 Hz) would
    // sweep up from silence.
    if (hasGlideStart_)
    {
        porta_.setValue(glideStart_);
        hasGlideStart_ = false;
        hasPitch_ = true;
    }
    if (hasPitch_)
        porta_.setTarget(freqHz);
    else
        porta_.setValue(freqHz);
    hasPitch_ = true;
    env_.noteOn();
    lfo_.trigger();
}

void Voice::noteOff()
{
    env_.noteOff();
}

bool Voice::isActive() const
{
    return env_.isActive();
}

void Voice::setSource(Source src)
{
    source_ = src;
}

void Voice::setOscWaveform(float wf)
{
    if (std::isnan(wf)) return;
    // The morph is a linear mix of square and saw: outside [0, 1] it
    // extrapolates past both (±inf gives inf − inf).
    oscWaveform_ = std::clamp(wf, 0.0f, 1.0f);
}

void Voice::setWavetable(const float* data, int size)
{
    wt_.setTable(data, size);
}

void Voice::setWavetableNormalized(const float* data, int size)
{
    wt_.setTableNormalized(data, size);
}

void Voice::setAttack(float seconds)
{
    env_.setAttack(seconds);
}

void Voice::setDecay(float seconds)
{
    env_.setDecay(seconds);
}

void Voice::setSustain(float level)
{
    env_.setSustain(level);
}

void Voice::setRelease(float seconds)
{
    env_.setRelease(seconds);
}

void Voice::setFilter(FilterType type, float freqHz, float q)
{
    if (std::isnan(freqHz) || std::isnan(q)) return;
    filterType_ = type;
    filterFreq_ = freqHz;
    filterQ_ = q;

    if (type == FilterType::Off)
        return;

    filter_.setCutoff(freqHz);

    // Map Biquad-style Q to SVFilter resonance.  Reference: REPL
    // AudioEngine.cpp (filter block).  q = 0.707 → res = 0 (no
    // resonance), q → ∞ → res = 0.9 (cap to avoid ringing).
    const float res = (1.0f - (0.707f / std::max(q, 0.707f))) * 0.9f;
    filter_.setResonance(res);

    switch (type)
    {
        case FilterType::Off: break; // unreachable (early-out above)
        case FilterType::Lowpass:  filter_.setMode(SVFilter::Mode::Lowpass);  break;
        case FilterType::Highpass: filter_.setMode(SVFilter::Mode::Highpass); break;
        case FilterType::Bandpass: filter_.setMode(SVFilter::Mode::Bandpass); break;
    }
}

void Voice::setLfoRate(float rateHz)
{
    lfo_.setRate(rateHz);
}

void Voice::setLfoPitchDepth(float semitones)
{
    // No upper bound to clamp to, and inf times a zero LFO value is NaN.
    if (!std::isfinite(semitones)) return;
    lfoPitchDepth_ = semitones;
}

void Voice::setPortamento(float timeSec)
{
    porta_.setTime(timeSec);
}

void Voice::glideFrom(float freqHz)
{
    if (!std::isfinite(freqHz)) return;
    // Held until noteOn: setting the glide now would retune a sounding note.
    glideStart_ = freqHz;
    hasGlideStart_ = true;
}

void Voice::setBitDepth(int bits)
{
    crush_.setBitDepth(bits);
}

void Voice::setDownsampleRate(float rateHz)
{
    crush_.setDownsampleRate(rateHz);
}

float Voice::process()
{
    if (!env_.isActive())
        return 0.0f;

    // Portamento: smooth frequency transitions
    float freq = porta_.process();

    // LFO pitch modulation
    if (lfoPitchDepth_ > 0.0f)
    {
        float lfoVal = lfo_.process();
        float modSemitones = lfoVal * lfoPitchDepth_;
        freq *= std::pow(2.0f, modSemitones / 12.0f);
    }

    // Source
    float sample = 0.0f;
    switch (source_)
    {
        case Source::Oscillator:
            osc_.setFrequency(freq);
            sample = osc_.process(oscWaveform_);
            break;
        case Source::Wavetable:
            wt_.setFrequency(freq);
            sample = wt_.process();
            break;
        case Source::Noise:
            sample = noise_.process();
            break;
    }

    // Standard subtractive routing: Osc → Filter → Envelope (VCO → VCF → VCA).
    // The filter must run *before* the envelope so the AdsrEnvelope's
    // ~1ms retrigger fade can mask any filter state transients carrying over
    // from the previous note.  This was fixed in the REPL audio engine in
    // commit 3b939e7 ("eliminate sequencer retrigger clicks with resonant
    // filter + saturation") but Voice.cpp was missed at the time, so any
    // plugin building on Voice (rather than the REPL) was still hearing the
    // exact retrigger click that the commit claimed to fix.

    // Filter
    if (filterType_ != FilterType::Off)
        sample = filter_.process(sample);

    // Envelope (VCA stage)
    float envVal = env_.process();
    sample *= envVal * velocity_;

    // BitCrusher, heard only while engaged (bit depth < 32 or downsampling),
    // as the REPL runs it only while `crush` is on: at its defaults the
    // chain stays bit-exact and resonant peaks above ±1 are not clamped.
    // It processes either way, so engaging it mid-note holds the previous
    // sample (bypassed, its increment is 1 and it re-takes every sample).
    const float crushed = crush_.process(sample);
    if (crush_.isEngaged())
        sample = crushed;

    return sample;
}

} // namespace ideath
