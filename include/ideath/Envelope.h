#pragma once

namespace ideath {

/// Simple decay envelope (trigger → exponential decay → off).
/// Good for drums and percussive sounds.
class DecayEnvelope
{
public:
    DecayEnvelope() = default;

    void prepare(float sampleRate);
    void reset();

    /// Set decay time in seconds.
    void setDecay(float seconds);

    void trigger(float level = 1.0f);

    /// Returns next envelope value.
    float process();

    bool isActive() const { return active_; }
    float getValue() const { return level_; }

private:
    float sampleRate_ = 44100.0f;
    float level_ = 0.0f;
    float decayCoef_ = 0.9995f;
    // Kept in seconds so prepare() re-derives the coefficient at its rate;
    // until set, the default coefficient stays.
    float decaySec_ = 0.0f;
    bool hasDecay_ = false;
    bool active_ = false;
    static constexpr float kSilenceThreshold = 1e-5f;
};

/// ADSR envelope for sustained sounds.
class AdsrEnvelope
{
public:
    enum class Stage { Idle, Retrigger, Attack, Decay, Sustain, Release };

    AdsrEnvelope() = default;

    void prepare(float sampleRate);
    void reset();

    void setAttack(float seconds);
    void setDecay(float seconds);
    void setSustain(float level);   // 0.0–1.0
    void setRelease(float seconds);

    /// Bend the attack and release segment shapes.  -1 = log (fast start,
    /// long tail), 0 = linear / current behaviour, +1 = exponential (slow
    /// start, fast end).  Decay and sustain are unaffected.  Default 0.
    /// The output is continuous wherever a segment is left; changing the curve
    /// during an attack, release or retrigger fade moves it at once.  A bent
    /// release or retrigger fade falls 2^curve times as fast in dB and ends
    /// once its output is under the threshold, so at −1 both last twice as
    /// long.
    void setCurve(float curve);

    /// Loop while the gate is held: instead of holding sustain, the decay
    /// runs until it is 60 dB of the way to sustain (level ≤ sustain +
    /// 0.001·(1 − sustain)) and the attack resumes from there, so the
    /// envelope cycles between ≈ sustain and 1 — an LFO whose floor is the
    /// sustain level and whose period is attack·(1 − that level) + decay.
    /// When 1 − sustain < 0.1 the decay's 1e-4 floor comes first and the
    /// turn is taken there (one sample later).  Sustain 1 holds 1.  At
    /// noteOff the loop stops and the release starts from the current
    /// level, as without the loop, so a looping envelope still goes idle
    /// after its gate.  Takes effect at the next decay end (or at once in
    /// sustain).  Default off; off is bit-identical with the plain ADSR.
    void setLoop(bool on) { loop_ = on; }
    bool getLoop() const { return loop_; }

    void noteOn();
    void noteOff();

    float process();

    bool isActive() const { return stage_ != Stage::Idle; }
    Stage getStage() const { return stage_; }
    float getValue() const { return level_; }

    /// Fraction of the attack-to-sustain distance left when a looped decay
    /// turns back: 0.001 = −60 dB, the point the decay time is defined at.
    static constexpr float kLoopDepth = 0.001f;

private:
    void loopToAttack();
    float shapedFall() const;
    float shapedOutput() const;
    void applyTimes();

    float sampleRate_ = 44100.0f;
    float level_ = 0.0f;
    float out_ = 0.0f; // last output: level_ after the curve
    float attackRate_ = 0.0f;
    float decayCoef_ = 0.0f;
    float sustainLevel_ = 0.5f;
    float releaseCoef_ = 0.0f;
    float retriggerCoef_ = 0.0f;
    // Times in seconds, so prepare() re-derives the coefficients at its
    // rate; one never set keeps its default coefficient.
    float attackSec_ = 0.0f, decaySec_ = 0.0f, releaseSec_ = 0.0f;
    bool hasAttack_ = false, hasDecay_ = false, hasRelease_ = false;
    Stage stage_ = Stage::Idle;

    // Curve shaping for attack & release segments.
    float curve_ = 0.0f;          // user-facing [-1, +1]
    float curveExponent_ = 1.0f;  // 2^curve_, used as pow() exponent
    float releaseStartLevel_ = 0.0f;
    float attackStartLevel_ = 0.0f; // > 0 only for an attack resumed by the loop
    bool loop_ = false;
};

/// Attack/Release envelope for slow fade in/out (per-layer swells, gates).
/// Sustains at 1.0 between noteOn and noteOff.
class AREnvelope
{
public:
    enum class Stage { Idle, Attack, Sustain, Release };

    AREnvelope() = default;

    void prepare(float sampleRate);
    void reset();

    void setAttack(float seconds);
    void setRelease(float seconds);

    void noteOn();
    void noteOff();

    float process();

    bool isActive() const { return stage_ != Stage::Idle; }
    Stage getStage() const { return stage_; }
    float getValue() const { return level_; }

private:
    float sampleRate_ = 44100.0f;
    float level_ = 0.0f;
    float attackRate_ = 0.0f;
    float releaseCoef_ = 0.0f;
    // Times in seconds, as AdsrEnvelope.
    float attackSec_ = 0.0f, releaseSec_ = 0.0f;
    bool hasAttack_ = false, hasRelease_ = false;
    Stage stage_ = Stage::Idle;

    void applyTimes();
};

} // namespace ideath
