#pragma once

// Constants and small functions several primitives share (private to the
// library).

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ideath::detail {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kTwoPi = 6.28318530717958647692f;
inline constexpr double kPiD = 3.14159265358979323846;
inline constexpr double kTwoPiD = 6.28318530717958647692;

// Added to linear feedback state every sample, so a decaying tail settles on
// a tiny DC value instead of running into denormals (CLAUDE.md, Denormal
// protection).
inline constexpr float kAntiDenormal = 1e-25f;

// Smallest power of two ≥ n (1 for n ≤ 1): ring buffers of that size wrap
// with a mask.
inline int nextPow2(int n)
{
    int p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

// Per-sample factor of an exponential fall that reaches −60 dB (1/1000,
// ln 1000 ≈ 6.9078) in `seconds`, at least one sample.
inline float decayCoef60(float seconds, float sampleRate)
{
    const float samples = std::max(1.0f, seconds * sampleRate);
    return std::exp(-6.9078f / samples);
}

// Per-sample step of a linear 0 → 1 ramp lasting `seconds`, at least one
// sample.
inline float rampStep(float seconds, float sampleRate)
{
    const float samples = std::max(1.0f, seconds * sampleRate);
    return 1.0f / samples;
}

// log(cosh(u)), the antiderivative of tanh, without overflow:
// cosh u = e^|u|·(1 + e^(−2|u|))/2.
inline double logCosh(double u)
{
    const double a = std::fabs(u);
    return a + std::log1p(std::exp(-2.0 * a)) - 0.69314718055994530942;
}

// xorshift32: one step of the generator, returning the new state.  It runs
// through every non-zero state; 0 maps to 0.
inline uint32_t xorshift32(uint32_t& state)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

// Start state for a noise seed: the seed, or for 0, which xorshift32 cannot
// leave (a stuck output of −1), 2^32 · (golden ratio − 1).
inline uint32_t noiseStartState(uint32_t seed)
{
    return seed != 0u ? seed : 0x9E3779B9u;
}

// Next random value in [−1, 1] (white noise).
inline float nextBipolar(uint32_t& state)
{
    constexpr float kScale = 2.0f / 4294967295.0f; // 2 / (2^32 − 1)
    return static_cast<float>(xorshift32(state)) * kScale - 1.0f;
}

// Next random value in [0, 1].
inline float nextUnipolar(uint32_t& state)
{
    constexpr float kScale = 1.0f / 4294967296.0f; // 1 / 2^32
    return static_cast<float>(xorshift32(state)) * kScale;
}

// Rotate a unit phasor (re = cos, im = sin) by one step, then pull the
// magnitude back to 1 with one Newton step for 1/√(re² + im²) (error O(ε²)
// per call, so it cannot drift).  An LFO for one complex multiply a sample
// instead of a sin() and a cos().
template <class Phasor>
inline void rotatePhasor(Phasor& p, const Phasor& step)
{
    const float re = p.re * step.re - p.im * step.im;
    const float im = p.re * step.im + p.im * step.re;
    const float g = 1.5f - 0.5f * (re * re + im * im);
    p.re = re * g;
    p.im = im * g;
}

} // namespace ideath::detail
