#include <ideath/FMSynth.h>
#include "NonFinite.h"
#include <algorithm>

namespace ideath {

void FMSynth::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    for (auto& op : ops_)
        op.prepare(sampleRate_);
    fade_.prepare(sampleRate_);
    reset();
}

void FMSynth::reset()
{
    for (auto& op : ops_)
        op.reset();
    fade_.reset();
}

void FMSynth::noteOn(float freqHz, float velocity)
{
    // A note with a non-finite pitch or velocity is dropped.
    if (!std::isfinite(freqHz) || !std::isfinite(velocity)) return;
    // Capped at the sample rate, as DXFMSynth: above it every operator only
    // aliases, and a finite pitch near FLT_MAX times a ratio of 16 would
    // overflow the phase increment to inf (a NaN phase for the whole note).
    freqHz = std::clamp(freqHz, 0.0f, sampleRate_);
    velocity = std::clamp(velocity, 0.0f, 1.0f);
    if (isActive())
        fade_.begin(freqHz, velocity);
    else
        startNote(freqHz, velocity);
}

void FMSynth::startNote(float freqHz, float velocity)
{
    baseFreq_ = freqHz;
    velocity_ = velocity;
    updatePhaseIncrements();
    for (auto& op : ops_)
    {
        op.reset();
        op.env.noteOn();
    }
}

void FMSynth::noteOff()
{
    if (!fade_.holdNoteOff())
        releaseOperators();
}

void FMSynth::setFrequency(float freqHz)
{
    if (!std::isfinite(freqHz)) return;
    freqHz = std::clamp(freqHz, 0.0f, sampleRate_);
    if (fade_.isRunning())
    {
        fade_.setFrequency(freqHz);
        return;
    }
    if (freqHz == baseFreq_) return;
    baseFreq_ = freqHz;
    updatePhaseIncrements();
}

void FMSynth::releaseOperators()
{
    for (auto& op : ops_)
        op.env.noteOff();
}

bool FMSynth::isActive() const
{
    // Active if any carrier is active.
    // For simplicity, check all operators — a carrier with active envelope
    // means we should keep producing output.
    if (fade_.isRunning())
        return true;
    for (const auto& op : ops_)
    {
        if (op.env.isActive())
            return true;
    }
    return false;
}

void FMSynth::setAlgorithm(int algo)
{
    algorithm_ = std::max(0, std::min(algo, kNumAlgorithms - 1));
}

void FMSynth::setRatio(int op, float ratio)
{
    if (op < 0 || op >= kNumOperators || std::isnan(ratio)) return;
    ops_[op].ratio = std::max(0.5f, std::min(ratio, 16.0f));
    updatePhaseIncrements();
}

void FMSynth::setLevel(int op, float level)
{
    if (op < 0 || op >= kNumOperators || std::isnan(level)) return;
    ops_[op].level = std::max(0.0f, std::min(level, 1.0f));
}

void FMSynth::setFeedback(int op, float amount)
{
    if (op < 0 || op >= kNumOperators || std::isnan(amount)) return;
    ops_[op].feedback = std::max(0.0f, std::min(amount, 1.0f));
}

void FMSynth::setAttack(int op, float seconds)
{
    if (op < 0 || op >= kNumOperators || std::isnan(seconds)) return;
    ops_[op].env.setAttack(seconds);
}

void FMSynth::setDecay(int op, float seconds)
{
    if (op < 0 || op >= kNumOperators || std::isnan(seconds)) return;
    ops_[op].env.setDecay(seconds);
}

void FMSynth::setSustain(int op, float level)
{
    if (op < 0 || op >= kNumOperators || std::isnan(level)) return;
    ops_[op].env.setSustain(level);
}

void FMSynth::setRelease(int op, float seconds)
{
    if (op < 0 || op >= kNumOperators || std::isnan(seconds)) return;
    ops_[op].env.setRelease(seconds);
}

void FMSynth::updatePhaseIncrements()
{
    for (auto& op : ops_)
        op.phaseInc = baseFreq_ * op.ratio / sampleRate_;
}

float FMSynth::process()
{
    if (!isActive())
        return 0.0f;

    const auto step = fade_.advance();
    if (step.startNote)
        startNote(fade_.frequency(), fade_.velocity());
    if (step.release)
        releaseOperators();
    return renderOperators() * step.gain;
}

float FMSynth::renderOperators()
{
    // Tick all operators. Aliases for readability.
    auto& op1 = ops_[0];
    auto& op2 = ops_[1];
    auto& op3 = ops_[2];
    auto& op4 = ops_[3];

    float out = 0.0f;
    int carrierCount = 1;

    // Algorithms (YM2612-inspired):
    //   OP indices: op1=carrier/out, op2..op4=modulators depending on algo
    switch (algorithm_)
    {
        case 0:
        {
            // OP4→OP3→OP2→OP1→out (serial)
            float o4 = op4.tick(0.0f);
            float o3 = op3.tick(o4);
            float o2 = op2.tick(o3);
            out = op1.tick(o2);
            carrierCount = 1;
            break;
        }
        case 1:
        {
            // OP4→OP3→OP2→out, OP1→out
            float o4 = op4.tick(0.0f);
            float o3 = op3.tick(o4);
            float o2 = op2.tick(o3);
            float o1 = op1.tick(0.0f);
            out = o2 + o1;
            carrierCount = 2;
            break;
        }
        case 2:
        {
            // OP4→OP3→out, OP4→OP2→OP1→out
            float o4 = op4.tick(0.0f);
            float o3 = op3.tick(o4);
            float o2 = op2.tick(o4);
            float o1 = op1.tick(o2);
            out = o3 + o1;
            carrierCount = 2;
            break;
        }
        case 3:
        {
            // OP4→OP3→out, OP2→OP1→out
            float o4 = op4.tick(0.0f);
            float o3 = op3.tick(o4);
            float o2 = op2.tick(0.0f);
            float o1 = op1.tick(o2);
            out = o3 + o1;
            carrierCount = 2;
            break;
        }
        case 4:
        {
            // OP3→OP2→out, OP4→OP1→out
            float o4 = op4.tick(0.0f);
            float o3 = op3.tick(0.0f);
            float o2 = op2.tick(o3);
            float o1 = op1.tick(o4);
            out = o2 + o1;
            carrierCount = 2;
            break;
        }
        case 5:
        {
            // OP4→OP3→out, OP2→out, OP1→out
            float o4 = op4.tick(0.0f);
            float o3 = op3.tick(o4);
            float o2 = op2.tick(0.0f);
            float o1 = op1.tick(0.0f);
            out = o3 + o2 + o1;
            carrierCount = 3;
            break;
        }
        case 6:
        {
            // OP4 → (OP3, OP2, OP1) — single shared modulator drives three
            // carriers in parallel.  YM2612-style "1 modulator into 3
            // carriers" topology, musically distinct from algo 5 (which is
            // a 2-op stack plus two plain sines).
            //
            // Historical note: this slot used to contain an exact copy of
            // algo 5 with only a stale comment ("OP1 with feedback
            // emphasis") suggesting otherwise.  Users got 7 distinct FM
            // routings instead of the documented 8 until that was found.
            float o4 = op4.tick(0.0f);
            float o3 = op3.tick(o4);
            float o2 = op2.tick(o4);
            float o1 = op1.tick(o4);
            out = o3 + o2 + o1;
            carrierCount = 3;
            break;
        }
        case 7:
        {
            // OP4→out, OP3→out, OP2→out, OP1→out (full additive)
            float o4 = op4.tick(0.0f);
            float o3 = op3.tick(0.0f);
            float o2 = op2.tick(0.0f);
            float o1 = op1.tick(0.0f);
            out = o4 + o3 + o2 + o1;
            carrierCount = 4;
            break;
        }
        default:
            break;
    }

    out = out / static_cast<float>(carrierCount) * velocity_ * 0.85f;

    // Hard limit
    if (out > 1.0f) out = 1.0f;
    else if (out < -1.0f) out = -1.0f;

    return out;
}

} // namespace ideath
