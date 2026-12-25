#include <ideath/Noise.h>
#include "DspCommon.h"

namespace ideath {

Noise::Noise(uint32_t seed)
    : state_(detail::noiseStartState(seed))
{
}

void Noise::reset(uint32_t seed)
{
    state_ = detail::noiseStartState(seed);
}

float Noise::process()
{
    return detail::nextBipolar(state_);
}

} // namespace ideath
