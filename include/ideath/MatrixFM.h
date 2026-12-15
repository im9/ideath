#pragma once

#include "Antialiasing.h"
#include "Envelope.h"

namespace ideath {

/// N-operator FM with free routing: the wiring is a modulation matrix, not a
/// fixed algorithm table.  `MatrixFM` has 4 operators, `MatrixFM6` has 6
/// (enough for DX7-class wirings such as two three-operator stacks side by
/// side, or several carriers each with its own modulator chain); the two
/// behave identically apart from the operator count.
///
/// Every operator is a sine with its own frequency ratio + fine detune,
/// output level, ADSR and velocity sensitivity.  `mod[src][dst]` is the peak
/// phase deviation, in radians, that operator `src` puts on operator `dst`
/// when `src` plays at full level (level 1, envelope 1, velocity factor 1),
/// i.e. the FM modulation index.  The diagonal `mod[i][i]` is self-feedback.
/// `output[i]` says how much of operator i is heard: 0 = modulator only,
/// > 0 = carrier.
///
/// Sibling of `FMSynth` (YM2612, 8 fixed algorithms) and `DXFMSynth` (DX7,
/// 32 fixed algorithms): use this one when the routing itself is a
/// parameter (UI that rewires operators while the sound plays).  Pitch
/// envelopes, macros and routing presets belong to the caller.
///
/// ## Evaluation order and feedback
///
/// Operators are computed in index order 0, 1, …, N − 1 every sample.  The
/// phase input of operator `dst` is
///
///     Σ_{src < dst} mod[src][dst] · y_src[n]          (this sample)
///   + Σ_{src > dst} mod[src][dst] · y_src[n − 1]      (previous sample)
///   + mod[dst][dst] · (y_dst[n − 1] + y_dst[n − 2]) / 2
///
/// where y is an operator's output (sine × envelope × level × velocity
/// factor).  So modulation from a lower-numbered operator is immediate, and
/// modulation from a higher-numbered one arrives one sample late — this is
/// what makes any wiring computable, loops (a → b and b → a) included.  The
/// order is fixed rather than sorted from the matrix so that rewiring never
/// changes it (a changing order would itself step the signal).  The one-
/// sample delay only shifts a modulator in time by 1/sr; a sine modulator's
/// sideband magnitudes (Bessel J_n(I)) are unchanged.
///
/// Self-feedback reads the mean of the last two outputs, like `DXFMSynth`
/// (and dexed / msfa).  Linearising sin(ωn + β·(y[n−1] + y[n−2])/2) gives
/// the characteristic z² − (βc/2)z − βc/2, c = cos(phase) ∈ [−1, 1].  It
/// has no root at z = −1 for any β, so the averaged loop cannot ring at
/// Nyquist (period 2); its complex roots (c < 0) have |z|² = β|c|/2 and
/// first reach the unit circle at β = 2, at z = e^{±j2π/3} — an sr/3 mode.
/// Plain one-sample feedback, z = βc, rings at Nyquist from β = 1.  For
/// c > 0 both forms reach z = 1 at β = 1: sin(θ + βy) = y stops having a
/// single solution (the Kepler series converges only below β = 1), but the
/// two-sample loop still settles on one periodic, saw-like wave.  Measured
/// at 48 kHz: the energy off the harmonics stays ≤ −40 dB up to β = 3 at
/// 60–960 Hz; from β ≈ 4 the loop is mostly noise (off-harmonic energy
/// within 2 dB of the total at 60, 960 and 3000 Hz), with periodic windows
/// in between (240 Hz at β = 4, 60 Hz at β = 6).  A loop through two
/// operators (one edge one sample late) has the single root
/// z = mod[a][b]·mod[b][a]·c_a·c_b, so it can ring at Nyquist once that
/// product passes 1.  Nothing can diverge: every operator output is a sine
/// times a gain ≤ 1.
///
/// ## Output
///
///     out = Σ output[i] · y_i / max(1, Σ output[i])
///
/// A single carrier at output 1 is heard at unity; with several carriers the
/// sum is normalised so the result is a convex combination of values in
/// [−1, 1]: |out| ≤ 1 for any wiring (±1.59 with 2× oversampling — the
/// halfband decimator's L1 norm).
///
/// ## Aliasing
///
/// At 1× this is plain sampled FM: the alias is exactly the Bessel energy
/// J_n(I)² of the sidebands above Nyquist, folded back (the tests hold it to
/// ±0.1 dB of that prediction).  It appears once the Carson bandwidth
/// fc + (I + 1)·fm passes sr/2 — not for kick / tom pitches at low ratios,
/// but at 48 kHz with carrier : modulator 1 : 3.5 it is −29 dB
/// alias-to-harmonic at 440 Hz with I = 4π, −29 dB at 1760 Hz with I = 2
/// and +2.8 dB at 1760 Hz with I = 8.  `setOversampling(true)` runs the
/// operators at 2·sr into the library's 47-tap halfband decimator, which
/// removes the sidebands between sr/2 and the 2× Nyquist before they fold:
/// 9 dB (440 Hz, I = 4π) to 34 dB (1760 Hz, I = 8) less alias in those
/// cases, again exactly as the filter response predicts; it helps least when
/// the sidebands reach far past 2·sr.  Off by default: 1× is the sampled FM
/// of the FM chips and of FMSynth / DXFMSynth, costs half and adds no
/// latency; high-index, high-ratio (metallic) patches are the ones to run
/// at 2×.  Self-feedback past β ≈ 3 turns to noise (above) — by design,
/// not alias — and the mode changes it (the two-sample mean spans
/// half the time at 2×), so voice a feedback-heavy patch in the mode it
/// will play in.  A voice retriggered before it ever falls silent keeps the
/// mode it started in until it does.
///
/// ## Live rewiring (click-free)
///
/// Matrix entries, outputs and operator levels glide linearly to a new value
/// over `kSmoothingSeconds` = 10 ms: long enough to sit inside the 5–10 ms
/// on/off ramps commonly used to keep a switched tone free of audible
/// transients, short enough to stay within the ≈ 10 ms of control latency a
/// player does not notice.  Allowed step: a glided value moves by |Δ|/N
/// per sample (N = samples in 10 ms), and that is the step it adds where
/// it acts — an index or feedback glide ≤ |Δ|/N rad on the phase of the
/// operator it feeds, a level glide ≤ |Δ|/N on that operator's output, an
/// output glide ≤ 2·|Δ|/N on the voice output (through the
/// normalisation).  Even a full-range index move (kMaxModIndex) adds
/// ≤ 4π/441 = 0.0285 rad per sample at 44.1 kHz, the slope a full-scale
/// 200 Hz sine already has.  Further downstream it is scaled like any
/// change of that operator: by the index of each modulation edge it passes
/// (a modulator's level glide moves its target's phase by ≤ mod·|Δ|/N) and
/// by 1/(1 − β) through self-feedback below β = 1.  While the voice is
/// idle values apply at once at the next note.  Ratio, detune and
/// `setFrequency` only change phase increments, so the phase stays
/// continuous and they need no glide; velocity sensitivity is taken at the
/// next note start.  Envelope times and sustain apply to the stage in
/// progress (AdsrEnvelope) and do not glide: a sustain change while an
/// operator sits at its sustain level moves that level at once (a step,
/// like any AdsrEnvelope) — also for an operator that has decayed to
/// sustain 0, as long as the voice still sounds; once the voice is idle
/// (see `isActive`) nothing changes until the next note.
///
/// ## Notes
///
/// `noteOn` on a silent voice starts at once — also during the 2× ring-out
/// (see `isActive`), where the new hit adds onto the decimator's tail
/// instead of starting from an empty filter.  On a sounding voice it first
/// fades the output out with a 1 ms half-cosine (`kChokeSeconds`, the same
/// 1 ms the library's ADSR retrigger uses; its largest gain step is
/// π/(2·44) = 0.036 at 44.1 kHz, below the 0.063 a full-scale 440 Hz sine
/// steps by itself), then restarts: envelopes from 0,
/// the new velocity, glides jumped to their targets, and — with
/// `setPhaseReset(true)`, the default — every operator phase and the
/// feedback history set to 0, so each hit has the same attack (at 2× the
/// decimator's 47-tap window still holds the end of the fade for the first
/// 23 output samples of the new hit; from silence it has already rung
/// out).  A noteOff that arrives during the fade keeps its gate: the new
/// note is released that many samples after it starts (counted from the
/// latest noteOn).  With phase reset off the operators keep running
/// through the restart.  A silent (idle) voice computes nothing, so its
/// phases hold until the next note.
///
/// ## Operator count
///
/// N is a template parameter so the loops over operators and the matrix
/// (N² entries) have a compile-time bound; `MatrixFM` (N = 4) and
/// `MatrixFM6` (N = 6) are the instantiations the library builds.  With
/// operators 4 and 5 left unrouted (output 0, no modulation to or from them)
/// a `MatrixFM6` gives the same samples as a `MatrixFM` with the same patch:
/// they only add exact zeros to every sum.
template <int N>
class BasicMatrixFM
{
    static_assert(N == 4 || N == 6, "BasicMatrixFM is built for 4 or 6 operators");

public:
    static constexpr int kNumOperators = N;
    /// Largest mod[src][dst] in radians: two cycles of peak deviation.
    /// Carson's rule puts 98 % of the power within ±(I + 1)·fm of the
    /// carrier, so at 4π the spectrum spans ±13.6·fm: for any modulator above
    /// sr / 27 (1.8 kHz at 48 kHz) it already reaches Nyquist and a larger
    /// index would mostly add alias, while a low modulator already gets ≈ 14
    /// sidebands.  The same limit applies to feedback, mostly noise from β ≈ 4
    /// (see "Evaluation order and feedback"); the range above is kept for
    /// noise timbres.
    static constexpr float kMaxModIndex = 4.0f * 3.14159265358979323846f;
    static constexpr float kMinRatio = 0.5f;
    static constexpr float kMaxRatio = 32.0f;
    static constexpr float kMaxDetuneCents = 100.0f;
    /// Glide time for matrix entries, outputs and levels.
    static constexpr float kSmoothingSeconds = 0.010f;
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

    /// Ready to play at 44.1 kHz: 440 Hz, operator 0 the only carrier, every
    /// operator at ratio 1 / level 1 with attack 1 ms, decay 0.2 s,
    /// sustain 1, release 0.2 s, velocity sensitivity 1, no modulation.
    BasicMatrixFM();

    void prepare(float sampleRate);
    /// Silence: envelopes idle, phases and feedback history 0, glides at
    /// their targets.  Parameters are kept.
    void reset();

    // --- Pitch ---
    /// Base frequency in Hz, clamped to [0, 0.45·sr].  Safe to call every
    /// sample (one multiply per operator); operator phases stay continuous.
    void setFrequency(float hz);
    float getFrequency() const { return baseFreq_; }

    // --- Notes ---
    void noteOn(float velocity = 1.0f);
    void noteOff();
    /// True while a note sounds: from a note start until no heard operator
    /// has a live envelope (the retrigger fade counts as heard).  Heard:
    /// level > 0 and either output > 0 or modulating a heard operator; a
    /// value still gliding counts with either end of its glide.  Live: not
    /// idle and not held at sustain 0.  So a percussive patch goes idle
    /// once its heard operators have decayed, whatever unrouted operators or
    /// modulators of a silent carrier still hold — and muting every output
    /// ends the note once the glide lands.  The note then ends for every
    /// operator (held ones too), so nothing changed while idle sounds until
    /// the next note.  At 2× the voice stays active 23 more output samples
    /// while the decimator rings out its 47-tap window.
    bool isActive() const;
    /// Reset all operator phases (and the feedback history) to 0 on every
    /// note start.  Default true.
    void setPhaseReset(bool on) { phaseReset_ = on; }

    // --- Routing ---
    /// Phase deviation in radians that `src` puts on `dst`, clamped to
    /// [0, kMaxModIndex].  src == dst is self-feedback.  Glides (10 ms).
    void setModulation(int src, int dst, float radians);
    float getModulation(int src, int dst) const;
    /// How much of operator `op` is heard, clamped to [0, 1].  0 =
    /// modulator only.  Glides (10 ms).
    void setOutput(int op, float amount);
    float getOutput(int op) const;

    // --- Per-operator parameters (op 0..N − 1; out-of-range op is ignored) ---
    /// Frequency ratio to the base frequency, clamped to [0.5, 32].
    void setRatio(int op, float ratio);
    /// Fine detune in cents, clamped to ±100.
    void setDetune(int op, float cents);
    /// Output level, clamped to [0, 1].  Scales the operator both as a
    /// carrier and as a modulator.  Glides (10 ms).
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
    /// of Antialiasing.h (see "Aliasing" above).  Costs ≈ 2× the CPU and
    /// adds `getLatencySamples()` = 11 samples.  Takes effect once the voice
    /// is silent (at once when it already is).  Default off.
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

private:
    // Linear glide to a target over a fixed number of samples.
    struct Glide
    {
        float value = 0.0f;
        float target = 0.0f;
        float step = 0.0f;
        int remaining = 0;

        void snap() { value = target; remaining = 0; }
        void tick()
        {
            if (remaining > 0 && --remaining == 0)
                value = target; // land exactly, no accumulated rounding
            else if (remaining > 0)
                value += step;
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
        double freqFactor = 1.0; // ratio · 2^(cents/1200)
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
    void setGlide(Glide& g, float target);
    void updateRouting(); // routing bits from the glide targets
    void landRouting();   // glides landed: only the targets count
    bool heard() const;   // a heard operator has a live envelope (or the fade runs)
    void endNote();       // nothing heard: every envelope to idle
    void updatePhaseIncrements();
    void updateVelocityFactors();
    void restart();
    void applyRate(); // (re)derive every per-sample quantity from sampleRate_ × factor_
    void takeOversampling(); // apply a requested 1×/2× switch (voice silent)
    float renderSample();

    float sampleRate_ = 44100.0f;
    float baseFreq_ = 440.0f;
    float velocity_ = 1.0f;
    float pendingVelocity_ = 1.0f;
    bool phaseReset_ = true;

    Operator ops_[kNumOperators];
    Glide mod_[kNumOperators][kNumOperators];
    Glide out_[kNumOperators];
    Glide level_[kNumOperators];
    int glideSamples_ = 441;
    int glideTicks_ = 0; // samples until every glide has landed (0 = none moving)

    // Bit i (dst bit j for modBits_[i], j ≠ i) set where the value may be
    // non-zero: the targets, plus where a glide started, until it lands.
    // Values are ≥ 0, so a glide is 0 only where both ends are.
    unsigned modBits_[kNumOperators] = {};
    unsigned modTargetBits_[kNumOperators] = {};
    unsigned outBits_ = 1u, outTargetBits_ = 1u;
    static constexpr unsigned kAllOperators = (1u << N) - 1u;
    unsigned levelBits_ = kAllOperators, levelTargetBits_ = kAllOperators;

    bool wantOversampling_ = false;
    int factor_ = 1;           // 1 or 2, the mode in effect
    float rate_ = 44100.0f;    // sampleRate_ × factor_
    detail::Halfband2x decimator_;
    // Output samples for the decimator to ring out once nothing is heard:
    // output n reads 2× samples 2n + 1 − 46 … 2n + 1, so the last 2× sample
    // leaves the window (kTaps − 1)/2 = 23 outputs later.
    static constexpr int kDecimatorFlush = (detail::Halfband2x::kTaps - 1) / 2;
    int flush_ = 0;        // ring-out samples left (2× only)
    bool sounding_ = false; // a note is on (start → nothing heard)

    int chokeSamples_ = 44;
    int chokePos_ = -1;     // −1 = not choking, else samples into the fade
    int gateStart_ = 0;     // chokePos_ at the latest noteOn during the fade
    int pendingGate_ = -1;  // gate (samples) of a noteOff during the fade, −1 = none
    int offCountdown_ = -1; // samples until that noteOff reaches the new note, −1 = none
};

extern template class BasicMatrixFM<4>;
extern template class BasicMatrixFM<6>;

using MatrixFM = BasicMatrixFM<4>;
using MatrixFM6 = BasicMatrixFM<6>;

} // namespace ideath
