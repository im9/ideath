#include <ideath/Oscillator.h>
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

// PolyBLEP correction for band-limiting discontinuities.
// t = current phase [0,1), dt = phase increment per sample.
static float polyblep(float t, float dt)
{
    if (t < dt)
    {
        t /= dt;
        return t + t - t * t - 1.0f;
    }
    if (t > 1.0f - dt)
    {
        t = (t - 1.0f) / dt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}

void Oscillator::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    updateIncrement();
    reset();
}

void Oscillator::reset()
{
    phase_ = 0.0f;
}

void Oscillator::setFrequency(float freqHz)
{
    if (std::isnan(freqHz)) return;
    freqHz_ = freqHz;
    updateIncrement();
}

void Oscillator::updateIncrement()
{
    phaseInc_ = std::clamp(freqHz_, 0.0f, sampleRate_ * 0.5f) / sampleRate_;
}

void Oscillator::nudgePhase(float delta)
{
    // inf − floor(inf) is NaN, which the phase would keep.
    if (!std::isfinite(delta)) return;
    phase_ += delta;
    phase_ -= std::floor(phase_);
}

float Oscillator::process(float waveform)
{
    phase_ += phaseInc_;
    phase_ -= std::floor(phase_);

    const float dt = phaseInc_;

    // Saw: 2*phase - 1, corrected at phase reset (0/1 boundary)
    float saw = 2.0f * phase_ - 1.0f;
    saw -= polyblep(phase_, dt);

    // Square: +1/-1, corrected at both transition points (0 and 0.5)
    float square = phase_ < 0.5f ? 1.0f : -1.0f;
    square += polyblep(phase_, dt);
    float phase05 = phase_ + 0.5f;
    phase05 -= std::floor(phase05);
    square -= polyblep(phase05, dt);

    // Morph: 0.0 = square, 1.0 = saw
    return square * (1.0f - waveform) + saw * waveform;
}

} // namespace ideath
