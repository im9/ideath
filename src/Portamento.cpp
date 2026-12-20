#include <ideath/Portamento.h>
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

void Portamento::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    updateCoef();
    reset();
}

// The glide time is a setting and survives reset(), like every other
// primitive's parameters (a voice reset per note must not lose it).
void Portamento::reset()
{
    current_ = 0.0;
    target_ = 0.0f;
}

void Portamento::setTime(float timeSec)
{
    if (std::isnan(timeSec)) return;
    timeSec_ = std::max(timeSec, 0.0f);
    updateCoef();
}

void Portamento::updateCoef()
{
    if (timeSec_ <= 0.0f)
    {
        coef_ = 1.0; // instant
        return;
    }

    // Exponential approach: reach ~99.3% of target in timeSec
    // coef = 1 - exp(-5 / (time * sampleRate)) per sample, through expm1 so
    // long times keep their precision.  An infinite time gives coef 0: the
    // value holds.
    const double samples = static_cast<double>(timeSec_) * sampleRate_;
    coef_ = -std::expm1(-5.0 / samples);
}

// A non-finite target or value is ignored: inf would turn into NaN on the
// next step (inf − inf), and NaN never settles.  The glide runs in double,
// where the difference of two finite floats cannot overflow.
void Portamento::setTarget(float target)
{
    if (!std::isfinite(target)) return;
    target_ = target;
}

void Portamento::setValue(float value)
{
    if (!std::isfinite(value)) return;
    current_ = value;
    target_ = value;
}

float Portamento::process()
{
    // The value glides in double: in float a step of coef · distance falls
    // below half the spacing of the value long before the target (a 10 ms
    // glide at 440 Hz stalls 1.3e−3 short; a 60 s one by much more).  It
    // snaps to the target once within 1e−5 (no denormals near 0) or once it
    // rounds to the target in float, so the output ends exactly on it.
    const double target = target_;
    if (std::fabs(target - current_) < 1e-5
        || static_cast<float>(current_) == target_)
        current_ = target;
    else
        current_ += coef_ * (target - current_);
    return static_cast<float>(current_);
}

} // namespace ideath
