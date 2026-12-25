#include <ideath/HallReverb.h>
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

// Size → T60 end points.  Exponential in between so equal steps of size
// multiply the decay by the same ratio (60^0.05 ≈ 1.23 per 0.05 step).
static constexpr float kSizeMinT60 = 0.5f;
static constexpr float kSizeMaxT60 = 30.0f;

float HallReverb::sizeToT60(float size)
{
    return kSizeMinT60 * std::pow(kSizeMaxT60 / kSizeMinT60, std::clamp(size, 0.0f, 1.0f));
}

HallReverb::HallReverb()
{
    prepare(44100.0f);
}

void HallReverb::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    sampleRate = sampleRate_;
    preDelay_.prepare(sampleRate, kMaxPreDelay);
    tank_.prepare(sampleRate);
    tank_.setDecay(sizeToT60(size_));
    reset();
}

void HallReverb::reset()
{
    preDelay_.reset();
    tank_.reset();
}

void HallReverb::setSize(float size)
{
    if (std::isnan(size)) return;
    // Hosts call setters every sample; skip the pow() when nothing moved.
    const float s = std::clamp(size, 0.0f, 1.0f);
    if (s == size_)
        return;
    size_ = s;
    tank_.setDecay(sizeToT60(size_));
}

void HallReverb::setDamp(float damp)
{
    tank_.setDamp(damp);
}

void HallReverb::setPreDelay(float seconds)
{
    preDelay_.setDelay(seconds);
}

void HallReverb::setModDepth(float depth)
{
    tank_.setModDepth(depth);
}

void HallReverb::setModRate(float rateHz)
{
    tank_.setModRate(rateHz);
}

void HallReverb::setMix(float mix)
{
    if (std::isnan(mix)) return;
    mix_ = std::clamp(mix, 0.0f, 1.0f);
}

void HallReverb::setFreeze(bool freeze)
{
    tank_.setFreeze(freeze);
}

std::pair<float, float> HallReverb::process(float input)
{
    // The dry path passes the sample itself; the pre-delay stores a
    // non-finite one as 0, so nothing non-finite stays in its buffer.
    const float delayed = preDelay_.process(detail::finiteOrZero(input));

    // The tank mutes its own input while frozen (ramped with the freeze,
    // ReverbTank::kFreezeRampSec): a lossless tank would keep anything fed
    // to it forever.
    auto [l, r] = tank_.process(delayed);

    const float dry = input * (1.0f - mix_);
    return { dry + l * mix_, dry + r * mix_ };
}

} // namespace ideath
