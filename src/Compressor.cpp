#include <ideath/Compressor.h>
#include "NonFinite.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace ideath {

namespace {
// The level detector is two one-poles in series, each with time constant
// τ / k.  Their step response is 1 − e^−u·(1 + u) at u = k·t/τ; k solves
// e^−k·(1 + k) = e^−1, so a step reaches 63.2 % (1 − e^−1, the one-pole
// mark) exactly at the set time τ.
constexpr float kStageScale = 2.1461932f;
}

Compressor::Compressor()
{
    prepare(44100.0f);
}

void Compressor::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    // The settings are kept; only the time constants depend on the rate.
    updateTimeCoeffs();
    reset();
}

void Compressor::reset()
{
    envelope_ = 0.0f;
    level_ = 0.0f;
    gainDb_ = 0.0f;
}

void Compressor::setThreshold(float dB)
{
    if (std::isnan(dB)) return;
    // Clamp to [-120, 0] dB. Upper bound 0 dB: for |input| ≤ 1 (the library's
    // ±1 convention) envDb ≤ 0 always, so any positive threshold would leave
    // the compressor permanently inert — collapse to the effective ceiling.
    // Lower bound -120 dB matches the envDb floor used inside process().
    thresholdDb_ = std::clamp(dB, -120.0f, 0.0f);
}

void Compressor::setRatio(float ratio)
{
    if (std::isnan(ratio)) return;
    ratio_ = std::max(ratio, 1.0f);
}

void Compressor::setAttack(float seconds)
{
    if (std::isnan(seconds)) return;
    // Hosts may set the times every sample: an unchanged value costs
    // nothing, a new one one exp.
    const float clamped = std::max(seconds, 0.0001f);
    if (clamped == attackSec_) return;
    attackSec_ = clamped;
    attackCoeff_ = std::exp(-kStageScale / (attackSec_ * sampleRate_));
}

void Compressor::setRelease(float seconds)
{
    if (std::isnan(seconds)) return;
    const float clamped = std::max(seconds, 0.001f);
    if (clamped == releaseSec_) return;
    releaseSec_ = clamped;
    releaseCoeff_ = std::exp(-kStageScale / (releaseSec_ * sampleRate_));
}

void Compressor::updateTimeCoeffs()
{
    attackCoeff_ = std::exp(-kStageScale / (attackSec_ * sampleRate_));
    releaseCoeff_ = std::exp(-kStageScale / (releaseSec_ * sampleRate_));
}

void Compressor::setMakeup(float dB)
{
    if (std::isnan(dB)) return;
    // Clamp to ±40 dB (i.e. 0.01×…100× linear). 40 dB matches the widest
    // makeup ranges found on commercial compressors, and caps the linear
    // gain factor so the plugin layer's PeakLimiter downstream can still
    // hold the ±1 output convention without unbounded pre-amplification.
    const float clampedDb = std::clamp(dB, -40.0f, 40.0f);
    makeupLinear_ = std::pow(10.0f, clampedDb / 20.0f);
}

void Compressor::setKnee(float dB)
{
    // No upper bound to clamp to; an infinite knee makes the knee curve
    // 0 · inf = NaN.  −inf clamps to 0 like any negative knee.
    if (std::isnan(dB) || dB == std::numeric_limits<float>::infinity()) return;
    kneeDb_ = std::max(dB, 0.0f);
}

float Compressor::process(float input)
{
    // A non-finite sample is silence: it would otherwise stay in the
    // envelope.
    input = detail::finiteOrZero(input);

    // Level detector: a peak envelope follower, then a second one-pole on
    // it, each in attack while its input is above it and in release
    // otherwise.  The second stage smooths the envelope's sag between
    // waveform peaks, which the curve would otherwise turn into gain ripple
    // (a 50 Hz sine at −6 dBFS with the default settings: −59.6 dB THD with
    // it, −43 dB without).
    const float absIn = std::fabs(input);
    if (absIn > envelope_)
        envelope_ = absIn + attackCoeff_ * (envelope_ - absIn);
    else
        envelope_ = absIn + releaseCoeff_ * (envelope_ - absIn);
    if (envelope_ > level_)
        level_ = envelope_ + attackCoeff_ * (level_ - envelope_);
    else
        level_ = envelope_ + releaseCoeff_ * (level_ - envelope_);

    // Flush denormals
    if (envelope_ < 1e-8f) envelope_ = 0.0f;
    if (level_ < 1e-8f) level_ = 0.0f;

    // Convert the level to dB
    float envDb = (level_ > 1e-6f) ? 20.0f * std::log10(level_) : -120.0f;

    // Compute gain reduction
    float gr = 0.0f; // gain reduction in dB (negative)

    if (kneeDb_ > 0.0f && envDb > (thresholdDb_ - kneeDb_ * 0.5f)
                       && envDb < (thresholdDb_ + kneeDb_ * 0.5f))
    {
        // Soft knee region: quadratic interpolation
        float x = envDb - thresholdDb_ + kneeDb_ * 0.5f;
        float slope = (1.0f - 1.0f / ratio_) / kneeDb_;
        gr = -slope * x * x * 0.5f;
    }
    else if (envDb > thresholdDb_)
    {
        // Above threshold (or above soft knee)
        float over = envDb - thresholdDb_;
        gr = -(over - over / ratio_);
    }

    // The level detector carries all the ballistics; the gain is the static
    // curve of it.
    gainDb_ = gr;

    // Apply gain
    float gainLinear = std::pow(10.0f, gainDb_ / 20.0f);

    return input * gainLinear * makeupLinear_;
}

float Compressor::getGainReductionDb() const
{
    return gainDb_;
}

} // namespace ideath
