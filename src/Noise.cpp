#include <ideath/Noise.h>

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
    // xorshift32
    state_ ^= state_ << 13;
    state_ ^= state_ >> 17;
    state_ ^= state_ << 5;

    // Convert to float in [-1, 1].
    // Map uint32 to [0, 1] then scale to [-1, 1].
    constexpr float kScale = 2.0f / 4294967295.0f; // 2 / (2^32 - 1)
    return static_cast<float>(state_) * kScale - 1.0f;
}

} // namespace ideath
