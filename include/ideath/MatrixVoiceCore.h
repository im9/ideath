#pragma once

#include "Antialiasing.h"
#include "Envelope.h"
#include <cmath>

// Forces the per-sample operator hook (and the small functions it is made of)
// into the core's render loop: without it clang -O3 keeps the 4-operator loop
// out of line and the 2× render (two calls per output sample) loses ≈ 30 % to
// the call and the stack round trip of y[].  The attribute has to be on the
// declarations for clang to honour it.
#if defined(_MSC_VER)
#define IDEATH_DETAIL_FORCE_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define IDEATH_DETAIL_FORCE_INLINE inline __attribute__((always_inline))
#else
#define IDEATH_DETAIL_FORCE_INLINE inline
#endif

namespace ideath {
namespace detail {

/// The voice machinery shared by the N-operator matrix voices (`MatrixFM` /
/// `MatrixFM6`, `MatrixSynth` / `MatrixSynth6`): the modulation matrix and
/// outputs with their glides (10 ms by default), opt-in pitch glides of
/// the ratios / detunes and the base frequency, per-operator ratio /
/// detune / level / ADSR / velocity sensitivity, note starts with the
/// 1 ms retrigger fade and phase reset, idle detection, and 2×
/// oversampling through the halfband decimator.  What an operator computes
/// from its inputs is the derived class's (CRTP): it renders all N
/// operators of one sample into y[] and keeps its own per-operator state.
/// The behaviour of everything here is documented on `BasicMatrixFM`
/// (MatrixFM.h); the derived classes add to it.
///
/// Hooks the derived class provides (private; it befriends this class):
///   void renderOperators(float* y);  // y[0..N−1] for this sample, force-inlined
///   void onRate();                   // after a sample-rate / 1×-2× change
///   void onReset();                  // after reset()
///   void beginNote();                // at a note start, before anything else
///   void onRestart();                // at a note start, after the envelopes start
///   void tickGlides();               // once per sample while any glide moves
///   void snapGlides();               // every glide of its own to its target
template <int N, class Derived>
class MatrixVoiceCore
{
public:
    static constexpr int kNumOperators = N;
    /// Largest mod[src][dst] in radians: two cycles of peak deviation.
    /// Carson's rule puts 98 % of the power within ±(I + 1)·fm of the
    /// carrier, so at 4π the spectrum spans ±13.6·fm: for any modulator above
    /// sr / 27 (1.8 kHz at 48 kHz) it already reaches Nyquist and a larger
    /// index would mostly add alias, while a low modulator already gets ≈ 14
    /// sidebands.  The same limit applies to feedback, mostly noise from β ≈ 4
    /// (see "Evaluation order and feedback" in MatrixFM.h); the range above
    /// is kept for noise timbres.
    static constexpr float kMaxModIndex = 4.0f * 3.14159265358979323846f;
    static constexpr float kMinRatio = 0.5f;
    static constexpr float kMaxRatio = 32.0f;
    static constexpr float kMaxDetuneCents = 100.0f;
    /// Default glide time of live changes (`setGlideTime`).
    static constexpr float kSmoothingSeconds = 0.010f;
    /// Longest glide time (`setGlideTime`, `setFrequencyGlideTime`).  A
    /// glide computes each value from its target and the samples it has
    /// left, a count that float holds exactly below 2^24: 30 s at 192 kHz
    /// (96 kHz × 2) is 5.76e6 samples.  Also keeps a huge time from
    /// overflowing the int sample count.
    static constexpr float kMaxGlideSeconds = 30.0f;
    /// Fade-out before a retrigger of a sounding voice.
    static constexpr float kChokeSeconds = 0.001f;
    /// Longest attack / decay / release.  AdsrEnvelope steps in float, so a
    /// long stage drifts from its set time; up to 30 s the drift stays
    /// within ±5 % at every internal rate up to 192 kHz (96 kHz × 2) —
    /// measured: attack worst (+4.2 % at 20 s), decay ≤ 1 % — while 60 s is
    /// off by 22 %.  The cap also keeps an infinite or huge time from
    /// freezing a stage (a rate that rounds to 0 or a coefficient to 1, a
    /// note that never ends).
    static constexpr float kMaxEnvelopeSeconds = 30.0f;

    void prepare(float sampleRate);
    /// Silence: envelopes idle, phases and feedback history 0, glides at
    /// their targets.  Parameters are kept.
    void reset();

    // --- Pitch ---
    /// Base frequency in Hz, clamped to [0, 0.45·sr].  Safe to call every
    /// sample; operator phases stay continuous.  With the frequency glide
    /// time at 0 (the default) it applies at once (one multiply per
    /// operator); above 0 a sounding voice glides to it (see
    /// `setFrequencyGlideTime`).
    void setFrequency(float hz);
    /// The frequency set (a glide's target while it moves).
    float getFrequency() const { return baseFreq_; }

    // --- Glides ---
    /// How long a live change on a sounding voice takes to reach its new
    /// value, in seconds, clamped to [0, kMaxGlideSeconds]; default
    /// kSmoothingSeconds (10 ms).  Applies to every value that glides:
    /// matrix entries, outputs, levels, the derived class's own (MatrixSynth:
    /// shape, fold gain / bias, resonance, filter mode), and ratios and
    /// detunes once `setRatioGlide(true)`.  At least one sample: 0 lands on
    /// the next sample.  Taken by changes made after the call; a glide
    /// already moving keeps its own end.
    void setGlideTime(float seconds);
    float getGlideTime() const { return glideSeconds_; }
    /// Ratio and detune changes on a sounding voice glide over the glide
    /// time, at a constant rate in octaves (ratio 1 → 4 passes 2 half-way).
    /// Default off: they apply at once.  Turning it off leaves a glide
    /// already moving to land; the next change of that operator applies at
    /// once.
    void setRatioGlide(bool on) { ratioGlide_ = on; }
    bool getRatioGlide() const { return ratioGlide_; }
    /// How long a base frequency change on a sounding voice takes, in
    /// seconds, clamped to [0, kMaxGlideSeconds], at a constant rate in
    /// octaves.  Default 0: `setFrequency` applies at once.  Separate from
    /// the glide time because the frequency is usually driven differently:
    /// often every sample by the caller (its own glide, vibrato, a pitch
    /// envelope), where a glide would lag it, while the timbre glides.  A
    /// change to or from 0 Hz has no octave path and applies at once.
    /// Taken by changes made after the call (at 0, the next `setFrequency`
    /// ends a glide still moving).
    void setFrequencyGlideTime(float seconds);
    float getFrequencyGlideTime() const { return freqGlideSeconds_; }

    // --- Notes ---
    void noteOn(float velocity = 1.0f);
    void noteOff();
    /// True while a note sounds: from a note start until no carrier still
    /// sounds (the retrigger fade counts as sounding).  A carrier sounds
    /// while it is live — not idle and not held at sustain 0 — with both
    /// level and output above 0; a value still gliding counts with either
    /// end of its glide.  A modulator is heard only through a sounding
    /// carrier, so it never holds the voice by itself.  So a percussive
    /// patch goes idle once its carriers have decayed, whatever unrouted
    /// operators or modulators of a silent carrier still hold — and muting
    /// every output ends the note once the glide lands.  The note then ends
    /// for every operator (held ones too), so nothing changed while idle
    /// sounds until the next note.  At 2× the voice stays active 23 more
    /// output samples while the decimator rings out its 47-tap window.
    bool isActive() const;
    /// True while the retrigger fade that a noteOn on a sounding voice
    /// started still runs, i.e. the new note has not started yet; false
    /// otherwise (a noteOn on a voice whose note has ended starts at once —
    /// also during the 2× ring-out, while isActive() is still true).  Live
    /// changes made while it is true are taken by the restart as the new
    /// note's start values, with no glide; a change that should glide from
    /// the note's start is set once it is false (see Notes in MatrixFM.h).
    bool isRestarting() const { return chokePos_ >= 0; }
    /// Reset all operator phases (and the feedback history) to 0 on every
    /// note start.  Default true.
    void setPhaseReset(bool on) { phaseReset_ = on; }

    // --- Routing ---
    // setModulation / getModulation belong to the derived class, which
    // owns the unit of an edge amount.
    /// How much of operator `op` is heard, clamped to [0, 1].  0 =
    /// modulator only.  Glides (glide time).
    void setOutput(int op, float amount);
    float getOutput(int op) const;

    // --- Per-operator parameters (op 0..N − 1; out-of-range op is ignored) ---
    /// Frequency ratio to the base frequency, clamped to [0.5, 32].  At
    /// once, or a glide in octaves with `setRatioGlide(true)`.
    void setRatio(int op, float ratio);
    /// Fine detune in cents, clamped to ±100.  As setRatio.
    void setDetune(int op, float cents);
    /// Output level, clamped to [0, 1].  Scales the operator both as a
    /// carrier and as a modulator.  Glides (glide time).
    void setLevel(int op, float level);
    /// Stage times in seconds, clamped to [0, kMaxEnvelopeSeconds]; decay
    /// and release reach −60 dB in that time.  Sustain clamped to [0, 1].
    void setAttack(int op, float seconds);
    void setDecay(int op, float seconds);
    void setSustain(int op, float level);
    void setRelease(int op, float seconds);
    /// 0 = ignore velocity, 1 = level follows velocity; clamped to [0, 1].
    /// Taken at the next note start (a mid-note jump would step).
    void setVelocitySensitivity(int op, float sens);

    // --- Anti-aliasing ---
    /// Run the operators at 2·sr and decimate through the 47-tap halfband
    /// of Antialiasing.h.  Costs ≈ 2× the CPU and adds
    /// `getLatencySamples()` = 11 samples.  Takes effect once the voice is
    /// silent (at once when it already is).  Default off.
    void setOversampling(bool on);
    /// The requested setting.
    bool getOversampling() const { return wantOversampling_; }
    /// Output delay of the mode in effect: 0 at 1×, 11 at 2×.
    int getLatencySamples() const { return factor_ == 2 ? kOversampledLatency : 0; }

    float process();

    /// Base-rate delay of the 2× decimator: the halfband's centre tap sits
    /// (kTaps − 1)/2 = 23 samples back at 2×, and the decimator keeps the
    /// odd sample, so output n is the 2× sample 2n + 1 − 23 = 2·(n − 11).
    static constexpr int kOversampledLatency = detail::Halfband2x::kCentreDelay;

protected:
    /// Ready to play once the derived constructor calls prepare(44100):
    /// 440 Hz, operator 0 the only carrier, every operator at ratio 1 /
    /// level 1 with attack 1 ms, decay 0.2 s, sustain 1, release 0.2 s,
    /// velocity sensitivity 1, no modulation.  (prepare runs the derived
    /// hooks, so it waits for the derived members.)
    MatrixVoiceCore();

    // Linear glide to a target over a number of samples.  The position is
    // kept in double and computed from the target and the samples left,
    // not accumulated; `value` is its float, what the render reads.  In
    // float a step below half an ulp of the value would round back to the
    // same value: a long glide would stall, and so would one restarted
    // every sample (a target set every sample moves the value by
    // (target − value)/N per sample, below float resolution once the
    // value is within N·ulp/2 of the target).  In double that band is
    // ≈ 1e-9 of the value even at 30 s.
    struct Glide
    {
        float value = 0.0f;  // position in effect (float), read per sample
        float target = 0.0f; // as set (getters)
        double pos = 0.0;    // position in effect
        double step = 0.0;
        int remaining = 0;

        /// Jump to `v` (no glide).
        void set(float v) { target = v; snap(); }
        void snap() { value = target; pos = target; remaining = 0; }
        /// Glide from the current position to `to` over `samples` (≥ 1).
        void start(float to, int samples)
        {
            target = to;
            step = (static_cast<double>(to) - pos) / samples;
            remaining = samples;
        }
        void tick()
        {
            if (remaining > 0 && --remaining == 0)
            {
                snap(); // land exactly
            }
            else if (remaining > 0)
            {
                pos = target - step * remaining;
                value = static_cast<float>(pos);
            }
        }
    };

    struct Operator
    {
        // Double-precision phase: operators at related ratios keep their
        // relative phase over long notes (float32 accumulators drift by
        // ≈ sr·2^-24 Hz each, enough to change a feedback/stacked timbre
        // audibly within 10 s).
        double phase = 0.0;
        double phaseInc = 0.0;
        float ratio = 1.0f;
        float detuneCents = 0.0f;
        double freqFactor = 1.0; // in effect: ratio · 2^(cents/1200) unless gliding
        Glide pitch;             // log2 of freqFactor (pos) while a ratio glide moves
        float velSens = 1.0f;
        float velFactor = 1.0f;
        float y1 = 0.0f; // output at n − 1
        float y2 = 0.0f; // output at n − 2
        float attack = 0.001f;
        float decay = 0.2f;
        float sustain = 1.0f;
        float release = 0.2f;
        AdsrEnvelope env;
    };

    static bool valid(int op) { return op >= 0 && op < kNumOperators; }
    /// mod_[src][dst] glides to `value` (the derived class has clamped it).
    void setModulationTarget(int src, int dst, float value);
    float getModulationTarget(int src, int dst) const;
    /// Start a glide to `target` over the glide time (a no-op at the
    /// current target).
    void setGlide(Glide& g, float target);

    // --- What a sample of an operator is made of (order: header, Routing) ---

    /// Self-feedback: the edge on the diagonal × the mean of the operator's
    /// last two outputs.
    IDEATH_DETAIL_FORCE_INLINE float selfFeedback(int op) const
    {
        return mod_[op][op].value * 0.5f * (ops_[op].y1 + ops_[op].y2);
    }

    /// `sum` + every other operator's output × its edge into `dst` (radians).
    /// Lower-numbered sources are this sample's `y`, higher-numbered ones the
    /// previous sample's.
    IDEATH_DETAIL_FORCE_INLINE float addInputs(float sum, const float* y, int dst) const
    {
        for (int src = 0; src < dst; ++src)
            sum += mod_[src][dst].value * y[src];
        for (int src = dst + 1; src < N; ++src)
            sum += mod_[src][dst].value * ops_[src].y1;
        return sum;
    }

    /// Advance the operator's envelope; its gain this sample.
    IDEATH_DETAIL_FORCE_INLINE float nextGain(int op)
    {
        const float env = ops_[op].env.process();
        return env * level_[op].value * ops_[op].velFactor;
    }

    static IDEATH_DETAIL_FORCE_INLINE void advancePhase(Operator& op, double inc)
    {
        op.phase += inc;
        op.phase -= std::floor(op.phase);
    }

    float sampleRate_ = 44100.0f;
    float baseFreq_ = 440.0f; // set (the target while a glide moves)
    float velocity_ = 1.0f;
    float pendingVelocity_ = 1.0f;
    bool phaseReset_ = true;

    Operator ops_[kNumOperators];
    Glide mod_[kNumOperators][kNumOperators];
    Glide out_[kNumOperators];
    Glide level_[kNumOperators];
    int glideSamples_ = 441;
    float glideSeconds_ = kSmoothingSeconds;

    int factor_ = 1;        // 1 or 2, the mode in effect
    float rate_ = 44100.0f; // sampleRate_ × factor_

private:
    Derived& derived() { return static_cast<Derived&>(*this); }

    static double tunedFactor(const Operator& op); // ratio · 2^(cents/1200)
    int samplesFor(float seconds) const; // at the running rate, at least 1
    void snapAllGlides();
    void updateRouting(); // output / level bits from the glide targets
    void landRouting();   // glides landed: only the targets count
    bool heard() const;   // a live carrier with level > 0 and output > 0 (or the fade runs)
    void endNote();       // nothing heard: every envelope to idle
    void updatePhaseIncrements(); // every operator's factor from ratio / detune, no glide
    void retune(int op);          // ratio / detune changed: at once or a glide
    void refreshIncrements();     // phaseInc from the base increment and factors in effect
    void tickPitch();             // one sample of the pitch glides in progress
    void snapPitch();             // pitch glides to their targets
    void updateVelocityFactors();
    void restart();
    void applyRate(); // (re)derive every per-sample quantity from sampleRate_ × factor_
    void takeOversampling(); // apply a requested 1×/2× switch (voice silent)
    float renderSample();

    int glideTicks_ = 0; // samples until every glide has landed (0 = none moving)

    // Pitch glides.  baseInc_ is the base frequency in effect in cycles per
    // sample; freqLog_.pos is log2 of it in Hz while freqLog_ moves.
    double baseInc_ = 440.0 / 44100.0;
    Glide freqLog_;
    int freqGlideSamples_ = 0; // 0 = setFrequency applies at once
    float freqGlideSeconds_ = 0.0f;
    bool ratioGlide_ = false;
    unsigned pitchBits_ = 0; // operators whose ratio glide moves

    // Bit i set where output / level i may be non-zero: the targets, plus
    // where a glide started, until it lands.  Values are ≥ 0, so a glide is
    // 0 only where both ends are.
    unsigned outBits_ = 1u, outTargetBits_ = 1u;
    static constexpr unsigned kAllOperators = (1u << N) - 1u;
    unsigned levelBits_ = kAllOperators, levelTargetBits_ = kAllOperators;

    bool wantOversampling_ = false;
    detail::Halfband2x decimator_;
    // Output samples for the decimator to ring out once nothing is heard:
    // output n reads 2× samples 2n + 1 − 46 … 2n + 1, so the last 2× sample
    // leaves the window (kTaps − 1)/2 = 23 outputs later.
    static constexpr int kDecimatorFlush = (detail::Halfband2x::kTaps - 1) / 2;
    int flush_ = 0;         // ring-out samples left (2× only)
    bool sounding_ = false; // a note is on (start → nothing heard)

    int chokeSamples_ = 44;
    int chokePos_ = -1;     // −1 = not choking, else samples into the fade
    int gateStart_ = 0;     // chokePos_ at the latest noteOn during the fade
    int pendingGate_ = -1;  // gate (samples) of a noteOff during the fade, −1 = none
    int offCountdown_ = -1; // samples until that noteOff reaches the new note, −1 = none
};

} // namespace detail
} // namespace ideath
