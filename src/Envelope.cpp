#include <ideath/Envelope.h>
#include "DspCommon.h"
#include "NonFinite.h"
#include <cmath>
#include <algorithm>

namespace ideath {

// ---- DecayEnvelope ----

void DecayEnvelope::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    if (hasDecay_) setDecay(decaySec_);
    reset();
}

void DecayEnvelope::reset()
{
    level_ = 0.0f;
    active_ = false;
}

void DecayEnvelope::setDecay(float seconds)
{
    if (std::isnan(seconds)) return;
    decaySec_ = seconds;
    hasDecay_ = true;
    decayCoef_ = detail::decayCoef60(seconds, sampleRate_);
}

void DecayEnvelope::trigger(float level)
{
    // A non-finite level would never fall below the silence threshold.
    if (!std::isfinite(level)) return;
    level_ = level;
    active_ = true;
}

float DecayEnvelope::process()
{
    if (!active_)
        return 0.0f;

    float out = level_;

    // Flush to zero before multiply to avoid denormals
    if (level_ < kSilenceThreshold)
    {
        level_ = 0.0f;
        active_ = false;
    }
    else
    {
        level_ *= decayCoef_;
    }

    return out;
}

// ---- AdsrEnvelope ----

namespace {
// −60 dB: a note-on fades from above this and starts its attack below it.
constexpr float kRetriggerFloor = 0.001f;
}

void AdsrEnvelope::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    // ~1ms retrigger fade: exponential decay reaching -60 dB in 1ms.
    retriggerCoef_ = detail::decayCoef60(0.001f, sampleRate_);
    applyTimes();
    reset();
}

// Re-derives the coefficients of the times that were set, through the
// setters themselves (bit-identical with setting them at this rate).
void AdsrEnvelope::applyTimes()
{
    if (hasAttack_) setAttack(attackSec_);
    if (hasDecay_) setDecay(decaySec_);
    if (hasRelease_) setRelease(releaseSec_);
}

void AdsrEnvelope::reset()
{
    level_ = 0.0f;
    out_ = 0.0f;
    stage_ = Stage::Idle;
    releaseStartLevel_ = 0.0f;
    attackStartLevel_ = 0.0f;
}

void AdsrEnvelope::setAttack(float seconds)
{
    if (std::isnan(seconds)) return;
    attackSec_ = seconds;
    hasAttack_ = true;
    attackRate_ = detail::rampStep(seconds, sampleRate_);
}

void AdsrEnvelope::setDecay(float seconds)
{
    if (std::isnan(seconds)) return;
    decaySec_ = seconds;
    hasDecay_ = true;
    decayCoef_ = detail::decayCoef60(seconds, sampleRate_);
}

void AdsrEnvelope::setSustain(float level)
{
    if (std::isnan(level)) return;
    sustainLevel_ = std::clamp(level, 0.0f, 1.0f);
}

void AdsrEnvelope::setRelease(float seconds)
{
    if (std::isnan(seconds)) return;
    releaseSec_ = seconds;
    hasRelease_ = true;
    releaseCoef_ = detail::decayCoef60(seconds, sampleRate_);
}

void AdsrEnvelope::setCurve(float curve)
{
    if (std::isnan(curve)) return;
    curve_ = std::clamp(curve, -1.0f, 1.0f);
    // Map -1 → 0.5, 0 → 1.0, +1 → 2.0 (exponential family).  Curve == 0
    // yields exponent 1.0 so pow(x, 1) is a no-op and the legacy linear
    // attack / exponential release shape is preserved bit-for-bit.
    curveExponent_ = std::pow(2.0f, curve_);
}

void AdsrEnvelope::noteOn()
{
    // If the envelope is still active with audible level, do a quick
    // retrigger fade (~1ms) before starting the new attack.  This prevents
    // clicks when the downstream signal chain (filter, saturation) carries
    // energy from the previous note.
    if (stage_ != Stage::Idle && std::max(level_, out_) > kRetriggerFloor)
    {
        // A fall already in progress keeps its reference level, so the
        // bent output stays continuous; any other segment is left at its
        // output, which a bent attack puts away from level_.
        if (stage_ != Stage::Release && stage_ != Stage::Retrigger)
            releaseStartLevel_ = level_ = out_;
        stage_ = Stage::Retrigger;
    }
    else
    {
        // At curve < 0 the attack is steep at 0: start it where its output
        // is the present one.
        if (curve_ < 0.0f)
            level_ = std::pow(out_, 1.0f / curveExponent_);
        stage_ = Stage::Attack;
    }
    attackStartLevel_ = 0.0f;
}

void AdsrEnvelope::loopToAttack()
{
    // Held loop: the attack resumes from where the decay got to, in this
    // same sample (no held sample at the turn), so one cycle is the attack
    // from that level plus the decay.
    attackStartLevel_ = level_;
    stage_ = Stage::Attack;
    level_ += attackRate_;
    if (level_ >= 1.0f)
    {
        level_ = 1.0f;
        stage_ = Stage::Decay;
    }
}

void AdsrEnvelope::noteOff()
{
    // A release in progress runs on.
    if (stage_ != Stage::Idle && stage_ != Stage::Release)
    {
        // Release from the present output, which a bent attack or fade puts
        // away from level_; the curve shaper normalises around it.
        releaseStartLevel_ = level_ = out_;
        stage_ = Stage::Release;
    }
}

float AdsrEnvelope::process()
{
    switch (stage_)
    {
        case Stage::Retrigger:
            level_ *= retriggerCoef_;
            // At curve < 0 the output lies above level_.
            if ((curve_ < 0.0f ? shapedFall() : level_) < kRetriggerFloor)
            {
                level_ = 0.0f;
                stage_ = Stage::Attack;
                attackStartLevel_ = 0.0f;
            }
            break;

        case Stage::Attack:
            level_ += attackRate_;
            if (level_ >= 1.0f)
            {
                level_ = 1.0f;
                stage_ = Stage::Decay;
            }
            break;

        case Stage::Decay:
        {
            // Exponential decay toward sustain level.
            float diff = level_ - sustainLevel_;
            if (loop_ && diff <= kLoopDepth * (1.0f - sustainLevel_))
            {
                loopToAttack();
            }
            else if (diff < 1e-4f)
            {
                level_ = sustainLevel_;
                stage_ = Stage::Sustain;
            }
            else
            {
                level_ = sustainLevel_ + diff * decayCoef_;
            }
            break;
        }

        case Stage::Sustain:
            // Looping: a decay that ended on the 1e-4 floor before its
            // −60 dB point (1 − sustain < 0.1), or a loop switched on while
            // holding sustain, turns back to the attack here.
            if (loop_)
                loopToAttack();
            else
                level_ = sustainLevel_;
            break;

        case Stage::Release:
            if ((curve_ < 0.0f ? out_ : level_) < 1e-5f)
            {
                level_ = 0.0f;
                stage_ = Stage::Idle;
            }
            else
            {
                level_ *= releaseCoef_;
            }
            break;

        case Stage::Idle:
        default:
            level_ = 0.0f;
            break;
    }

    out_ = curve_ == 0.0f ? level_ : shapedOutput();
    return out_;
}

// --- Curve shaping ---
//
// level_ keeps the linear attack ramp and the exponential falls, whatever
// the curve; the curve only bends the output of the attack, release and
// retrigger segments by a power law (the cheapest shaper that leaves the
// timing maths alone).

// Release / Retrigger, normalised around the level the fall started from: it
// starts at releaseStartLevel_ and reaches 0 with level_.  Exponent > 1 falls
// faster, < 1 leaves a longer tail.
float AdsrEnvelope::shapedFall() const
{
    if (releaseStartLevel_ <= 0.0f)
        return level_;
    const float ratio = level_ / releaseStartLevel_;
    return releaseStartLevel_ * std::pow(ratio, curveExponent_);
}

float AdsrEnvelope::shapedOutput() const
{
    if (stage_ == Stage::Attack)
    {
        // level_ rises 0 → 1 linearly, so pow(level_, exponent) gives the
        // standard upward-bent attack family.  A looped attack starts from
        // the level the decay reached, so the bend is normalised from there
        // (continuous at the turn; the 0 start keeps the plain formula).
        if (attackStartLevel_ == 0.0f)
            return std::pow(level_, curveExponent_);
        if (attackStartLevel_ >= 1.0f)
            return level_;
        const float span = 1.0f - attackStartLevel_;
        return attackStartLevel_ + span * std::pow((level_ - attackStartLevel_) / span, curveExponent_);
    }
    if (stage_ == Stage::Release || stage_ == Stage::Retrigger)
        return shapedFall();
    return level_;
}

// ---- AREnvelope ----

void AREnvelope::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    applyTimes();
    reset();
}

void AREnvelope::applyTimes()
{
    if (hasAttack_) setAttack(attackSec_);
    if (hasRelease_) setRelease(releaseSec_);
}

void AREnvelope::reset()
{
    level_ = 0.0f;
    stage_ = Stage::Idle;
}

void AREnvelope::setAttack(float seconds)
{
    if (std::isnan(seconds)) return;
    attackSec_ = seconds;
    hasAttack_ = true;
    attackRate_ = detail::rampStep(seconds, sampleRate_);
}

void AREnvelope::setRelease(float seconds)
{
    if (std::isnan(seconds)) return;
    releaseSec_ = seconds;
    hasRelease_ = true;
    releaseCoef_ = detail::decayCoef60(seconds, sampleRate_);
}

void AREnvelope::noteOn()
{
    stage_ = Stage::Attack;
}

void AREnvelope::noteOff()
{
    if (stage_ != Stage::Idle)
        stage_ = Stage::Release;
}

float AREnvelope::process()
{
    switch (stage_)
    {
        case Stage::Attack:
            level_ += attackRate_;
            if (level_ >= 1.0f)
            {
                level_ = 1.0f;
                stage_ = Stage::Sustain;
            }
            break;

        case Stage::Sustain:
            level_ = 1.0f;
            break;

        case Stage::Release:
            if (level_ < 1e-5f)
            {
                level_ = 0.0f;
                stage_ = Stage::Idle;
            }
            else
            {
                level_ *= releaseCoef_;
            }
            break;

        case Stage::Idle:
        default:
            level_ = 0.0f;
            break;
    }

    return level_;
}

} // namespace ideath
