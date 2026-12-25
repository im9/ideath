#include <ideath/Reverb.h>
#include "DspCommon.h"
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

using detail::kAntiDenormal;

// Freeverb comb filter delay lengths (at 44100 Hz)
static constexpr int kCombTunings[8] = {
    1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617
};

// Freeverb allpass filter delay lengths (at 44100 Hz)
static constexpr int kAllpassTunings[4] = {
    556, 441, 341, 225
};

// Scale delay lengths for different sample rates
static int scaleTuning(int baseTuning, float sampleRate)
{
    return static_cast<int>(baseTuning * sampleRate / 44100.0f);
}

// --- CombFilter ---

void Reverb::CombFilter::setSize(int size)
{
    bufSize = size;
    buffer.resize(size, 0.0f);
    index = 0;
}

void Reverb::CombFilter::clear()
{
    std::fill(buffer.begin(), buffer.end(), 0.0f);
    filterStore = 0.0f;
    index = 0;
}

float Reverb::CombFilter::process(float input, float feedback, float damp1, float damp2)
{
    float output = buffer[index];

    // One-pole lowpass in the feedback path (damping)
    filterStore = output * damp2 + filterStore * damp1 + kAntiDenormal;

    buffer[index] = input + filterStore * feedback;

    if (++index >= bufSize)
        index = 0;

    return output;
}

// --- AllpassFilter ---

void Reverb::AllpassFilter::setSize(int size)
{
    bufSize = size;
    buffer.resize(size, 0.0f);
    index = 0;
}

void Reverb::AllpassFilter::clear()
{
    std::fill(buffer.begin(), buffer.end(), 0.0f);
    index = 0;
}

float Reverb::AllpassFilter::process(float input)
{
    float bufOut = buffer[index];
    float output = bufOut - input;

    buffer[index] = input + bufOut * kFeedback + kAntiDenormal;

    if (++index >= bufSize)
        index = 0;

    return output;
}

// --- Reverb ---

Reverb::Reverb()
{
    // Prepare with default sample rate so default-constructed reverb works
    prepare(44100.0f);
}

void Reverb::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);

    for (int i = 0; i < kNumCombs; ++i)
    {
        int len = scaleTuning(kCombTunings[i], sampleRate_);
        combL_[i].setSize(len);
        combR_[i].setSize(len + kStereoSpread);
    }

    for (int i = 0; i < kNumAllpasses; ++i)
    {
        int len = scaleTuning(kAllpassTunings[i], sampleRate_);
        allpassL_[i].setSize(len);
        allpassR_[i].setSize(len + kStereoSpread);
    }

    updateParams();
    reset();
}

void Reverb::reset()
{
    for (auto& c : combL_) c.clear();
    for (auto& c : combR_) c.clear();
    for (auto& a : allpassL_) a.clear();
    for (auto& a : allpassR_) a.clear();
}

void Reverb::setSize(float size)
{
    if (std::isnan(size)) return;
    size_ = std::clamp(size, 0.0f, 1.0f);
    updateParams();
}

void Reverb::setDamp(float damp)
{
    if (std::isnan(damp)) return;
    damp_ = std::clamp(damp, 0.0f, 1.0f);
    updateParams();
}

void Reverb::setMix(float mix)
{
    if (std::isnan(mix)) return;
    mix_ = std::clamp(mix, 0.0f, 1.0f);
}

void Reverb::setFreeze(bool freeze)
{
    freeze_ = freeze;
    updateParams();
}

void Reverb::updateParams()
{
    if (freeze_)
    {
        feedback_ = 1.0f;
        damp1_ = 0.0f;
        damp2_ = 1.0f;
    }
    else
    {
        // Map size 0–1 to feedback 0.7–0.98 (canonical Freeverb:
        //   roomsize = size * scaleroom + offsetroom, with
        //   scaleroom = 0.28 and offsetroom = 0.7).
        feedback_ = 0.7f + size_ * 0.28f;
        // Damp: damp1 is the LP coefficient, damp2 = 1 - damp1
        damp1_ = damp_ * 0.4f;
        damp2_ = 1.0f - damp1_;
    }
}

std::pair<float, float> Reverb::process(float input)
{
    // Canonical Freeverb mutes the comb input while frozen: the combs run
    // at fb = 1, so anything added would recirculate forever and grow.
    // A non-finite sample is silence: it would otherwise stay in the combs.
    float in = freeze_ ? 0.0f : detail::finiteOrZero(input) * kInputGain;

    // Parallel comb filters
    float outL = 0.0f;
    float outR = 0.0f;

    for (int i = 0; i < kNumCombs; ++i)
    {
        outL += combL_[i].process(in, feedback_, damp1_, damp2_);
        outR += combR_[i].process(in, feedback_, damp1_, damp2_);
    }

    // Series allpass filters (diffusion)
    for (int i = 0; i < kNumAllpasses; ++i)
    {
        outL = allpassL_[i].process(outL);
        outR = allpassR_[i].process(outR);
    }

    // Dry/wet mix.
    //
    // Canonical Freeverb multiplies the comb-bank output by `scalewet = 3`
    // before mixing it against the dry signal.  Without this scale the wet
    // bus is roughly a third of the level a Freeverb user expects, which
    // makes the effect feel dramatically weaker than it should at any given
    // mix value.  We were missing this — fixed by `kWetScale`.
    float dry = 1.0f - mix_;
    float wet = mix_ * kWetScale;

    float left  = input * dry + outL * wet;
    float right = input * dry + outR * wet;

    return { left, right };
}

} // namespace ideath
