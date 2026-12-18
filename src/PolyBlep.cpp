#include <ideath/PolyBlep.h>

#include <algorithm>
#include <cmath>

namespace ideath {

void PolyBlep::prepare(float /*sampleRate*/) { reset(); }

void PolyBlep::reset()
{
    held_ = 0.0f;
    heldCorr_ = 0.0f;
    nextCorr_ = 0.0f;
}

// Residuals relative to the event at t = 0, t in samples:
//   step (polyBLEP):  r(t) = (t + 1)²/2 for −1 ≤ t < 0,  −(1 − t)²/2 for 0 ≤ t < 1
//   ramp (polyBLAMP): R(t) = ∫₋₁ᵗ r = (1 − |t|)³/6
// The sample before the event sits at t = delay − 1, the one after at
// t = delay.

void PolyBlep::addStep(float delay, float height)
{
    if (!std::isfinite(delay) || !std::isfinite(height))
        return;
    const float d = std::clamp(delay, 0.0f, 1.0f);
    const float e = 1.0f - d;
    heldCorr_ += height * 0.5f * d * d;
    nextCorr_ -= height * 0.5f * e * e;
}

void PolyBlep::addRamp(float delay, float slopeChange)
{
    if (!std::isfinite(delay) || !std::isfinite(slopeChange))
        return;
    const float d = std::clamp(delay, 0.0f, 1.0f);
    const float e = 1.0f - d;
    constexpr float kSixth = 1.0f / 6.0f;
    heldCorr_ += slopeChange * kSixth * d * d * d;
    nextCorr_ += slopeChange * kSixth * e * e * e;
}

float PolyBlep::process(float x)
{
    const float out = held_ + heldCorr_;
    held_ = x;
    heldCorr_ = nextCorr_;
    nextCorr_ = 0.0f;
    return out;
}

} // namespace ideath
