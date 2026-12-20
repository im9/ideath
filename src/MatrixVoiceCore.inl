// Definitions of detail::MatrixVoiceCore, included by the .cpp of each
// voice built on it (MatrixFM.cpp, MatrixSynth.cpp), which then
// instantiates it for its own operator counts.  Not a public header.
#include <ideath/MatrixVoiceCore.h>
#include "NonFinite.h"

#include <algorithm>
#include <cmath>

// Forces the per-sample operator hook into the core's render loop: without
// it clang -O3 keeps the 4-operator loop out of line and the 2× render
// (two calls per output sample) loses ≈ 30 % to the call and the stack
// round trip of y[].  The voice headers put it on their declarations (and
// undefine it); this definition is for the definitions in each .cpp.
#if defined(_MSC_VER)
#define IDEATH_MATRIX_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define IDEATH_MATRIX_INLINE inline __attribute__((always_inline))
#else
#define IDEATH_MATRIX_INLINE inline
#endif

namespace ideath {
namespace detail {

namespace matrix_voice {

constexpr float kPi = 3.14159265358979323846f;

} // namespace matrix_voice

template <int N, class D>
MatrixVoiceCore<N, D>::MatrixVoiceCore()
{
    out_[0].set(1.0f);
    for (auto& l : level_) l.set(1.0f);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::prepare(float sampleRate)
{
    sampleRate_ = sanitizeSampleRate(sampleRate, sampleRate_);
    baseFreq_ = std::clamp(baseFreq_, 0.0f, 0.45f * sampleRate_);
    factor_ = wantOversampling_ ? 2 : 1;
    applyRate();
    reset();
}

template <int N, class D>
void MatrixVoiceCore<N, D>::applyRate()
{
    rate_ = sampleRate_ * static_cast<float>(factor_);
    glideSamples_ = std::max(1, static_cast<int>(std::lround(glideSeconds_ * rate_)));
    freqGlideSamples_ = freqGlideSeconds_ > 0.0f
                            ? std::max(1, static_cast<int>(std::lround(freqGlideSeconds_ * rate_)))
                            : 0;
    chokeSamples_ = std::max(1, static_cast<int>(std::lround(kChokeSeconds * rate_)));
    for (auto& op : ops_)
    {
        // AdsrEnvelope turns seconds into per-sample rates when they are set,
        // so a new rate needs them set again (prepare also resets it).
        op.env.prepare(rate_);
        op.env.setAttack(op.attack);
        op.env.setDecay(op.decay);
        op.env.setSustain(op.sustain);
        op.env.setRelease(op.release);
    }
    updatePhaseIncrements();
    decimator_.reset();
    flush_ = 0;
    derived().onRate();
}

template <int N, class D>
void MatrixVoiceCore<N, D>::reset()
{
    for (auto& op : ops_)
    {
        op.phase = 0.0;
        op.y1 = 0.0f;
        op.y2 = 0.0f;
        op.env.reset();
    }
    for (auto& row : mod_)
        for (auto& g : row) g.snap();
    for (auto& g : out_) g.snap();
    for (auto& g : level_) g.snap();
    derived().snapGlides();
    snapPitch();
    glideTicks_ = 0;
    landRouting();
    chokePos_ = -1;
    gateStart_ = 0;
    pendingGate_ = -1;
    offCountdown_ = -1;
    sounding_ = false;
    flush_ = 0;
    decimator_.reset();
    derived().onReset();
}

// --- Pitch ---------------------------------------------------------------

template <int N, class D>
void MatrixVoiceCore<N, D>::setFrequency(float hz)
{
    if (std::isnan(hz)) return;
    const float f = std::clamp(hz, 0.0f, 0.45f * sampleRate_);
    if (freqGlideSamples_ == 0)
    {
        // At once (the default): one multiply per operator.
        baseFreq_ = f;
        freqLog_.remaining = 0;
        baseInc_ = static_cast<double>(baseFreq_) / rate_;
        refreshIncrements();
        return;
    }
    if (f == baseFreq_) return; // already there or on the way
    // The frequency in effect: a glide's current value, else the last
    // target (landed).
    const bool moving = freqLog_.remaining > 0;
    const double from = moving ? std::exp2(freqLog_.pos) : static_cast<double>(baseFreq_);
    baseFreq_ = f;
    if (from <= 0.0 || f <= 0.0f)
    {
        // No octave path from or to 0 Hz: at once.
        freqLog_.remaining = 0;
        baseInc_ = static_cast<double>(baseFreq_) / rate_;
        refreshIncrements();
        return;
    }
    // On an idle voice the glide is not rendered and the next note start
    // snaps it, so the change applies at once there.
    if (!moving) freqLog_.pos = std::log2(from);
    freqLog_.start(std::log2(f), freqGlideSamples_);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setFrequencyGlideTime(float seconds)
{
    if (std::isnan(seconds)) return;
    freqGlideSeconds_ = std::clamp(seconds, 0.0f, kMaxGlideSeconds);
    freqGlideSamples_ = freqGlideSeconds_ > 0.0f
                            ? std::max(1, static_cast<int>(std::lround(freqGlideSeconds_ * rate_)))
                            : 0;
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setGlideTime(float seconds)
{
    if (std::isnan(seconds)) return;
    glideSeconds_ = std::clamp(seconds, 0.0f, kMaxGlideSeconds);
    glideSamples_ = std::max(1, static_cast<int>(std::lround(glideSeconds_ * rate_)));
}

template <int N, class D>
void MatrixVoiceCore<N, D>::refreshIncrements()
{
    for (auto& op : ops_) op.phaseInc = baseInc_ * op.freqFactor;
}

template <int N, class D>
void MatrixVoiceCore<N, D>::updatePhaseIncrements()
{
    for (auto& op : ops_)
        op.freqFactor = op.ratio * std::pow(2.0, op.detuneCents / 1200.0);
    // Called with the voice silent (a rate change): pitch glides land.
    pitchBits_ = 0;
    freqLog_.remaining = 0;
    baseInc_ = static_cast<double>(baseFreq_) / rate_;
    refreshIncrements();
}

template <int N, class D>
void MatrixVoiceCore<N, D>::retune(int i)
{
    Operator& op = ops_[i];
    const unsigned bit = 1u << i;
    if (!ratioGlide_)
    {
        // At once: the same factor and increment updatePhaseIncrements
        // computes, for this operator only (the others are unchanged).
        pitchBits_ &= ~bit;
        op.freqFactor = op.ratio * std::pow(2.0, op.detuneCents / 1200.0);
        op.phaseInc = baseInc_ * op.freqFactor;
        return;
    }
    if (!(pitchBits_ & bit)) op.pitch.pos = std::log2(op.freqFactor);
    op.pitch.start(std::log2(op.ratio) + op.detuneCents / 1200.0f, glideSamples_);
    pitchBits_ |= bit;
    glideTicks_ = std::max(glideTicks_, glideSamples_);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::tickPitch()
{
    for (int i = 0; i < kNumOperators; ++i)
    {
        if (!(pitchBits_ & (1u << i))) continue;
        Operator& op = ops_[i];
        op.pitch.tick();
        if (op.pitch.remaining == 0)
        {
            // Landed: exactly the factor of a change made at once.
            pitchBits_ &= ~(1u << i);
            op.freqFactor = op.ratio * std::pow(2.0, op.detuneCents / 1200.0);
        }
        else
        {
            op.freqFactor = std::exp2(op.pitch.pos);
        }
        op.phaseInc = baseInc_ * op.freqFactor;
    }
}

template <int N, class D>
void MatrixVoiceCore<N, D>::snapPitch()
{
    if (pitchBits_ == 0 && freqLog_.remaining == 0) return;
    for (int i = 0; i < kNumOperators; ++i)
        if (pitchBits_ & (1u << i))
            ops_[i].freqFactor = ops_[i].ratio * std::pow(2.0, ops_[i].detuneCents / 1200.0);
    pitchBits_ = 0;
    freqLog_.remaining = 0;
    baseInc_ = static_cast<double>(baseFreq_) / rate_;
    refreshIncrements();
}

// --- Notes ---------------------------------------------------------------

template <int N, class D>
bool MatrixVoiceCore<N, D>::isActive() const
{
    return sounding_ || flush_ > 0;
}

template <int N, class D>
bool MatrixVoiceCore<N, D>::heard() const
{
    if (chokePos_ >= 0) return true;
    unsigned live = 0;
    for (int i = 0; i < kNumOperators; ++i)
    {
        // An envelope held at sustain 0 is silent for good (a percussive
        // operator after its decay): it does not keep the voice active.
        const auto& env = ops_[i].env;
        const auto stage = env.getStage();
        if (stage != AdsrEnvelope::Stage::Idle
            && !(stage == AdsrEnvelope::Stage::Sustain && env.getValue() == 0.0f))
            live |= 1u << i;
    }
    // A live carrier at level > 0 (header: isActive).  A modulator is heard
    // only through a heard operator, and that chain ends at such a carrier,
    // so the carriers alone decide.
    return (live & levelBits_ & outBits_) != 0;
}

template <int N, class D>
void MatrixVoiceCore<N, D>::noteOn(float velocity)
{
    if (std::isnan(velocity)) return;
    pendingVelocity_ = std::clamp(velocity, 0.0f, 1.0f);
    pendingGate_ = -1;
    offCountdown_ = -1;
    if (chokePos_ >= 0)
    {
        // Already fading out: restart picks the new velocity, and a gate
        // counts from this noteOn.
        gateStart_ = chokePos_;
        return;
    }
    if (sounding_)
    {
        chokePos_ = 0;
        gateStart_ = 0;
        return;
    }
    // From silence: take a pending oversampling switch unless the 2×
    // decimator is still ringing out (the switch would cut it; it waits for
    // the next silence).  A decimator that has rung out holds only zeros,
    // so every hit from full silence starts from the same state; a hit
    // during the ring-out adds onto the tail.
    if (flush_ == 0) takeOversampling();
    restart();
}

template <int N, class D>
void MatrixVoiceCore<N, D>::noteOff()
{
    if (chokePos_ >= 0)
    {
        // The note has not started yet: keep the gate it was given (samples
        // since its noteOn) and release that long after it starts.  A later
        // noteOff would land in that release and change nothing.
        if (pendingGate_ < 0) pendingGate_ = chokePos_ - gateStart_;
        return;
    }
    offCountdown_ = -1;
    for (auto& op : ops_) op.env.noteOff();
}

template <int N, class D>
void MatrixVoiceCore<N, D>::restart()
{
    derived().beginNote();
    sounding_ = true;
    chokePos_ = -1;
    velocity_ = pendingVelocity_;
    updateVelocityFactors();
    // The output is silent here (fade finished, or the voice was idle), so
    // glides can jump to their targets without a step.
    for (auto& row : mod_)
        for (auto& g : row) g.snap();
    for (auto& g : out_) g.snap();
    for (auto& g : level_) g.snap();
    derived().snapGlides();
    snapPitch();
    glideTicks_ = 0;
    landRouting();
    for (auto& op : ops_)
    {
        if (phaseReset_)
        {
            op.phase = 0.0;
            op.y1 = 0.0f;
            op.y2 = 0.0f;
        }
        // Start every envelope from 0 together (AdsrEnvelope's own retrigger
        // fade would start each operator's attack at a different time).
        op.env.reset();
        op.env.noteOn();
    }
    derived().onRestart();
    offCountdown_ = pendingGate_;
    pendingGate_ = -1;
}

template <int N, class D>
void MatrixVoiceCore<N, D>::updateVelocityFactors()
{
    for (auto& op : ops_) op.velFactor = 1.0f + op.velSens * (velocity_ - 1.0f);
}

// --- Routing -------------------------------------------------------------

template <int N, class D>
void MatrixVoiceCore<N, D>::setGlide(Glide& g, float target)
{
    // On an idle voice the glide is not rendered and the next note start
    // (restart) snaps it to the target, so the change applies at once.
    if (target == g.target) return;
    g.start(target, glideSamples_);
    // A glide already moving may end later (the glide time was longer).
    glideTicks_ = std::max(glideTicks_, glideSamples_);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::updateRouting()
{
    outTargetBits_ = 0;
    levelTargetBits_ = 0;
    for (int i = 0; i < kNumOperators; ++i)
    {
        if (out_[i].target > 0.0f) outTargetBits_ |= 1u << i;
        if (level_[i].target > 0.0f) levelTargetBits_ |= 1u << i;
    }
    // Until the glide lands the old value still sounds.
    outBits_ |= outTargetBits_;
    levelBits_ |= levelTargetBits_;
}

template <int N, class D>
void MatrixVoiceCore<N, D>::landRouting()
{
    outBits_ = outTargetBits_;
    levelBits_ = levelTargetBits_;
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setModulationTarget(int src, int dst, float value)
{
    if (!valid(src) || !valid(dst) || std::isnan(value)) return;
    setGlide(mod_[src][dst], value);
}

template <int N, class D>
float MatrixVoiceCore<N, D>::getModulationTarget(int src, int dst) const
{
    return valid(src) && valid(dst) ? mod_[src][dst].target : 0.0f;
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setOutput(int op, float amount)
{
    if (!valid(op) || std::isnan(amount)) return;
    setGlide(out_[op], std::clamp(amount, 0.0f, 1.0f));
    updateRouting();
}

template <int N, class D>
float MatrixVoiceCore<N, D>::getOutput(int op) const
{
    return valid(op) ? out_[op].target : 0.0f;
}

// --- Per-operator parameters -------------------------------------------

template <int N, class D>
void MatrixVoiceCore<N, D>::setRatio(int op, float ratio)
{
    if (!valid(op) || std::isnan(ratio)) return;
    const float r = std::clamp(ratio, kMinRatio, kMaxRatio);
    if (r == ops_[op].ratio) return;
    ops_[op].ratio = r;
    retune(op);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setDetune(int op, float cents)
{
    if (!valid(op) || std::isnan(cents)) return;
    const float c = std::clamp(cents, -kMaxDetuneCents, kMaxDetuneCents);
    if (c == ops_[op].detuneCents) return;
    ops_[op].detuneCents = c;
    retune(op);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setLevel(int op, float level)
{
    if (!valid(op) || std::isnan(level)) return;
    setGlide(level_[op], std::clamp(level, 0.0f, 1.0f));
    updateRouting();
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setAttack(int op, float seconds)
{
    if (!valid(op) || std::isnan(seconds)) return;
    ops_[op].attack = std::clamp(seconds, 0.0f, kMaxEnvelopeSeconds);
    ops_[op].env.setAttack(ops_[op].attack);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setDecay(int op, float seconds)
{
    if (!valid(op) || std::isnan(seconds)) return;
    ops_[op].decay = std::clamp(seconds, 0.0f, kMaxEnvelopeSeconds);
    ops_[op].env.setDecay(ops_[op].decay);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setSustain(int op, float level)
{
    if (!valid(op) || std::isnan(level)) return;
    ops_[op].sustain = std::clamp(level, 0.0f, 1.0f);
    ops_[op].env.setSustain(ops_[op].sustain);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setRelease(int op, float seconds)
{
    if (!valid(op) || std::isnan(seconds)) return;
    ops_[op].release = std::clamp(seconds, 0.0f, kMaxEnvelopeSeconds);
    ops_[op].env.setRelease(ops_[op].release);
}

template <int N, class D>
void MatrixVoiceCore<N, D>::setVelocitySensitivity(int op, float sens)
{
    if (!valid(op) || std::isnan(sens)) return;
    ops_[op].velSens = std::clamp(sens, 0.0f, 1.0f);
    // Takes effect at the next note start (a jump mid-note would step).
    if (!isActive()) updateVelocityFactors();
}

// --- Anti-aliasing -----------------------------------------------------

template <int N, class D>
void MatrixVoiceCore<N, D>::setOversampling(bool on)
{
    wantOversampling_ = on;
    if (!isActive()) takeOversampling();
}

template <int N, class D>
void MatrixVoiceCore<N, D>::takeOversampling()
{
    const int factor = wantOversampling_ ? 2 : 1;
    if (factor == factor_) return;
    factor_ = factor;
    applyRate();
}

// --- Render --------------------------------------------------------------

template <int N, class D>
float MatrixVoiceCore<N, D>::process()
{
    if (!sounding_)
    {
        if (flush_ > 0)
        {
            // 2×: let the decimator ring out what it still holds.
            --flush_;
            return decimator_.downsample(0.0f, 0.0f);
        }
        takeOversampling();
        return 0.0f;
    }
    float out;
    if (factor_ == 1)
    {
        out = renderSample();
    }
    else
    {
        const float even = renderSample();
        const float odd = renderSample();
        out = decimator_.downsample(even, odd);
        flush_ = kDecimatorFlush;
    }
    if (!heard()) endNote();
    return out;
}

template <int N, class D>
void MatrixVoiceCore<N, D>::endNote()
{
    // Nothing heard is left: the note is over.  Held operators end too, so
    // an idle voice stays silent until the next note whatever is changed
    // meanwhile (routing, sustain, oversampling), and a deferred noteOff
    // has nothing left to release.
    sounding_ = false;
    offCountdown_ = -1;
    for (auto& op : ops_) op.env.reset();
}

template <int N, class D>
float MatrixVoiceCore<N, D>::renderSample()
{
    if (glideTicks_ > 0)
    {
        --glideTicks_;
        for (auto& row : mod_)
            for (auto& g : row) g.tick();
        for (auto& g : out_) g.tick();
        for (auto& g : level_) g.tick();
        derived().tickGlides();
        if (pitchBits_ != 0) tickPitch();
        if (glideTicks_ == 0) landRouting();
    }
    if (freqLog_.remaining > 0)
    {
        freqLog_.tick();
        baseInc_ = freqLog_.remaining == 0 ? static_cast<double>(baseFreq_) / rate_
                                           : std::exp2(freqLog_.pos) / rate_;
        refreshIncrements();
    }

    if (offCountdown_ == 0)
    {
        // A noteOff that arrived during the retrigger fade, gate samples
        // into the new note.
        offCountdown_ = -1;
        for (auto& op : ops_) op.env.noteOff();
    }
    else if (offCountdown_ > 0)
    {
        --offCountdown_;
    }

    float y[kNumOperators];
    derived().renderOperators(y);

    float sum = 0.0f;
    float weights = 0.0f;
    for (int i = 0; i < kNumOperators; ++i)
    {
        Operator& op = ops_[i];
        op.y2 = op.y1;
        // Every operator reads every y, so a non-finite one would spread to
        // all of them and feed itself (0 · NaN is NaN even on a zero edge).
        op.y1 = finiteOrZero(y[i]);
        sum += out_[i].value * y[i];
        weights += out_[i].value;
    }
    float out = sum / std::max(1.0f, weights);

    if (chokePos_ >= 0)
    {
        // Half-cosine fade to exactly 0 on the last sample, then restart.
        const int p = ++chokePos_;
        out *= p >= chokeSamples_
                   ? 0.0f
                   : 0.5f * (1.0f + std::cos(matrix_voice::kPi * static_cast<float>(p) / static_cast<float>(chokeSamples_)));
        if (p >= chokeSamples_) restart();
    }
    return out;
}

} // namespace detail
} // namespace ideath
