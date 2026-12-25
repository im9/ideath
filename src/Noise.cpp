#include <ideath/Noise.h>
#include "DspCommon.h"

namespace ideath {

namespace {
// xorshift32 maps state 0 to 0 (a stuck output of −1), so seed 0 starts
// from this state instead: 2^32 · (golden ratio − 1), any non-zero state
// runs the full 2^32 − 1 cycle.
constexpr uint32_t kZeroSeedState = 0x9E3779B9u;
uint32_t startState(uint32_t seed) { return seed != 0u ? seed : kZeroSeedState; }
}

Noise::Noise(uint32_t seed)
    : state_(startState(seed))
{
}

void Noise::reset(uint32_t seed)
{
    state_ = startState(seed);
}

float Noise::process()
{
    return detail::nextBipolar(state_);
}

} // namespace ideath
