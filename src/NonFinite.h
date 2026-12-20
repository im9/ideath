#pragma once

// Guards against NaN / ±inf arguments and samples (private to the library).
//
// Callers are not expected to pass non-finite values; while they do, the
// output may be anything.  What every primitive guarantees is that a
// non-finite value never reaches a float→int conversion, an index, a buffer
// size or a loop bound, and that the primitive is back to normal as soon as
// valid values return — no NaN is left behind in its state.
//
// The conventions:
//  - A setter given NaN keeps its previous value.  ±inf goes through the
//    setter's usual clamp, like any other out-of-range value.
//  - prepare() goes through sanitizeSampleRate().
//  - Samples entering a feedback state are passed through finiteOrZero(), so
//    a non-finite input sample acts as silence.
//
// None of this survives -ffast-math (which lets the compiler assume no NaN or
// inf exists); the library is not built with it.

#include <algorithm>
#include <cmath>

namespace ideath::detail {

// The sample rates prepare() accepts.  8 kHz is the lowest audio rate in use
// (telephony, G.711): the primitives are audio-rate only, and running one at
// a control rate (once per block) is not supported.  768 kHz (16 × 48 kHz) is
// the highest rate audio interfaces offer, and a primitive inside a voice
// oversampled 2× (MatrixFM's envelopes) runs at twice the voice's rate, so
// the span reaches 2 × 768 kHz.  Sizes, loop counts and coefficients derived
// from the rate stay bounded inside it: a +inf rate would size buffers at
// 2^31 samples, and a rate at or below 0 turns clamp ranges such as
// [20 Hz, 0.45·rate] inside out.
inline constexpr float kMinSampleRate = 8000.0f;
inline constexpr float kMaxSampleRate = 2.0f * 768000.0f;

// NaN keeps the previous rate (as a NaN setter argument keeps the previous
// value); any other rate, ±inf included, is clamped into the span.
inline float sanitizeSampleRate(float rate, float previous)
{
    return std::isnan(rate) ? previous : std::clamp(rate, kMinSampleRate, kMaxSampleRate);
}

// The longest buffer a length in seconds may ask for: 2^30 samples (6.8 h at
// 44.1 kHz).  An int index into it, plus the few samples of interpolation
// headroom and the wrap additions (index + size) the delays do, stays below
// INT_MAX.
inline constexpr float kMaxBufferSamples = 1073741824.0f;

// seconds × rate as a sample count for sizing a buffer: NaN or a negative
// length gives 0, +inf and anything longer kMaxBufferSamples.
inline float bufferSamples(float seconds, float sampleRate)
{
    const float samples = seconds * sampleRate;
    return samples >= 0.0f ? std::min(samples, kMaxBufferSamples) : 0.0f;
}

// Written as a branch, not a select: a select (`isfinite(x) ? x : 0`) puts
// the test on the sample's data path in every stage it guards, which made a
// ping-pong TapeDelay with diffusion (≈ 14 guarded stages per sample) 24 %
// slower; a branch that is never taken leaves the data path alone.  The
// empty asm keeps GCC / Clang from turning the branch back into a select.
inline float finiteOrZero(float x)
{
    if (!std::isfinite(x))
    {
#if defined(__GNUC__) || defined(__clang__)
        __asm__ volatile("");
#endif
        return 0.0f;
    }
    return x;
}

} // namespace ideath::detail
