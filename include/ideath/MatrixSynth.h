#pragma once

#include "MatrixVoiceCore.h"

// Force-inlines the per-sample hook into MatrixVoiceCore's render loop
// (see MatrixVoiceCore.inl); the attribute has to be on this declaration
// for clang to honour it.  A caller's own definition is saved here and
// restored at the end of this header.
#pragma push_macro("IDEATH_MATRIX_INLINE")
#undef IDEATH_MATRIX_INLINE
#if defined(_MSC_VER)
#define IDEATH_MATRIX_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define IDEATH_MATRIX_INLINE inline __attribute__((always_inline))
#else
#define IDEATH_MATRIX_INLINE inline
#endif

#include <cstdint>

namespace ideath {

/// What a MatrixSynth operator sounds and what it does with its inputs.
enum class MatrixKind
{
    Tone,   ///< periodic wave (Shape morph), inputs modulate its phase
    Noise,  ///< band of noise around a centre, inputs modulate the centre frequency
    Ring,   ///< periodic wave, amplitude-modulated by its inputs
    Fold,   ///< periodic wave plus its inputs, through a wavefolder
    Filter, ///< no source: its inputs through a resonant multimode filter
};

/// Response of a MatrixKind::Filter operator.
enum class MatrixFilterMode
{
    Low,
    Band,
    High,
};

/// N-operator matrix voice whose operators are more than phase-modulated
/// sines: each has a kind (Tone, Noise, Ring, Fold, Filter), a looping
/// envelope option and its own pitch envelope.  Built on the same voice
/// machinery as `BasicMatrixFM` (MatrixVoiceCore): per-operator ratio,
/// detune, level, ADSR, velocity sensitivity, outputs normalised by
/// max(1, Σ output), glides (time set by `setGlideTime`, 10 ms by default;
/// opt-in pitch glides), phase reset, the 1 ms retrigger fade, 2×
/// oversampling and idle detection all behave as documented in MatrixFM.h.
/// `MatrixSynth` has 4 operators, `MatrixSynth6` has 6.
///
/// With every operator a Tone at shape 0 (sine), no pitch envelope and no
/// loop, the voice computes exactly what `BasicMatrixFM<N>` computes for the
/// same patch with edge amounts × kMaxModIndex: same samples.
///
/// ## Edges
///
/// `setModulation(src, dst, amount)` takes an amount in [0, 1] for every
/// kind; the destination's kind maps it.  x_src is the source operator's
/// output (y, after its envelope and level), taken with MatrixFM's
/// evaluation order: a lower-numbered source this sample, a higher-numbered
/// one from the previous sample.  With d = amount:
///
/// | kind   | what an edge does                                   | amount 1 means             |
/// |--------|-----------------------------------------------------|----------------------------|
/// | Tone   | phase += Σ d·kMaxModIndex·x  (radians)              | 4π rad peak deviation      |
/// | Noise  | centre f_c·(1 + Σ d·x)  (linear deviation)          | centre swings 0 … 2·f_c    |
/// | Ring   | out = wave · Π (1 − d + d·x̂), x̂ = clamp(x, ±1)      | full ring modulation       |
/// | Fold   | out = fold(wave + Σ d·x)                            | input at unity gain        |
/// | Filter | out = filter(Σ d·x)                                 | input at unity gain        |
///
/// Every form is exactly the no-edge result at d = 0 (a term 0·x, a factor
/// 1 − 0 + 0·x = 1) and changes continuously with d, so raising an amount
/// from 0 never jumps.  Ring's product: each input is clamped to ±1 (Fold
/// and Filter outputs can exceed 1; Tone, Noise and Ring outputs never
/// reach the clamp), so each factor moves between 1 (d = 0) and x̂ (d = 1)
/// and stays within ±1: any number of inputs, of any kind, keeps the
/// operator within ±1, and all amounts at 0 give the plain wave.
/// Noise's deviation is linear frequency modulation of the centre: at
/// amount 1 one full-scale input swings it between 0 and 2·f_c, the widest
/// swing that never runs the centre backwards (several inputs can; the
/// phase then simply runs backwards).
///
/// ## Self-feedback
///
/// The diagonal mod[i][i] acts only on the periodic kinds (Tone, Ring,
/// Fold): their own output, as the mean of the last two samples, phase-
/// modulates their own wave by up to kMaxModIndex, exactly as in MatrixFM
/// (see "Evaluation order and feedback" there).  Noise and Filter do not
/// read it (the filter's resonance is its own control); the value stays
/// stored and acts again if the operator becomes periodic.
///
/// ## Kinds
///
/// - **Tone**: Shape 0 → ⅓ → ⅔ → 1 is sine → triangle → saw → square,
///   crossfading linearly between neighbours.  Every shape is in sine phase
///   (its fundamental is sin 2πφ), so the crossfade never cancels the
///   fundamental, and each is peak-normalised to 1.
/// - **Noise**: sin(2π·φ_c) · r: random ±1 values a, b drawn at rate
///   width · f_c (at most one per sample) and interpolated with constant
///   variance, r = (a·(1 − t) + b·t) / √(2·((1 − t)² + t²)), t the
///   position between draws.  E[r²] = ½ at every t, so the level does not
///   depend on the width, on where the draws fall against the carrier's
///   cycle (a draw rate locked to f_c at whole-number widths) or on the
///   one-draw-per-sample cap: RMS √(½·½) = 0.5 (−3 dB against a sine).
///   |r| ≤ 1 (numerator within ±1, denominator ≥ 1), so |y| ≤ 1.  r is a
///   sum over the draws, each times the same pulse g centred on it, 2/rate
///   wide (g(τ) = u(|τ|), u(t) = (1 − t)/√(2·((1 − t)² + t²)), τ in draw
///   periods), so its spectrum is |G(f)|²: a
///   band of noise around f_c whose main lobe |f − f_c| < rate holds
///   99.7 % of the power, as linear interpolation (sinc⁴) does, but with the
///   same level everywhere.
/// - **Ring**: the Tone wave (same Shape) times the input product above.
/// - **Fold**: v = sin(π/2·G·u + π/2·bias), u = wave + Σ d·x, gain G in
///   [1, 16], bias in [−1, 1]; then a first-order DC blocker at 10 Hz, so
///   bias adds even harmonics, not an offset.  |v| ≤ 1; the blocker's
///   impulse response sums to 2 in absolute value, so |y| ≤ 2 (paper bound;
///   a sustained wave stays near ±1).
/// - **Filter**: TPT state-variable filter (Cytomic / SVFilter equations)
///   on Σ d·x; cutoff = the operator's frequency (ratio × base, detune and
///   pitch envelope included), clamped to [5 Hz, 0.45·rate]; resonance
///   0–1 → Q = 0.5·40^res (0.5 … 20); mode Low / Band / High, crossfaded
///   over the glide time on a change.  The output is normalised to unity
///   peak gain (low and high by Q/√(1 − 1/(4Q²)) above Q = 1/√2, band by
///   1/Q), so a sine at any frequency comes out no louder than it went in.
///   Transients can exceed the input peak by the normalised filter's Σ|h|,
///   at most 2.5 over the cutoff × Q range (2.46, high-pass at Q ≈ 0.8,
///   very low cutoff).  Silent with nothing routed.
///
/// Output bound: |out| ≤ max |y_i| (outputs are a convex combination).
/// Tone, Noise and Ring are within ±1 whatever their inputs (Ring clamps
/// them); Fold within ±2; a Filter within 2.5 × its input sum, which is
/// clamped to ±kFilterInputLimit = ±2·(N − 1) — the most N − 1 non-Filter
/// sources can add up to, so the clamp engages only where Filter outputs
/// feed a Filter (chains, loops: linear paths with gain up to 2.5 per pass
/// that could otherwise grow without bound).  So any patch stays within
/// ±2.5·2·(N − 1) = ±5·(N − 1) (±15 for 4 operators, ±25 for 6), within
/// ±2 without Filters and within ±1 with only Tone, Noise and Ring; at 2×
/// the decimator's Σ|h| = 1.59 multiplies each bound.  The 2.5 is the
/// normalised filter's Σ|h| at a fixed cutoff and Q; the TPT form stays
/// stable while they move (pitch envelope, glides), where the bound is
/// not strict.  The plugin layer's limiter covers the rest.
///
/// ## Aliasing
///
/// - Shapes (Tone, Ring, Fold waves): band-limited tables, 4096 samples per
///   shape for 1, 2, 4 … 1024 harmonics (sample-rate independent, built
///   once per process by the first constructor — 5–8 ms on a desktop CPU,
///   so construct voices off the audio thread — ≈ 0.5 MB).  Each sample the operator's
///   instantaneous frequency |Δφ| (phase increment plus the change of its
///   phase input, so it holds under modulation and through zero) picks
///   h = limit / |Δφ| harmonics, and the tables with 2^⌊log2 h⌋ and half
///   as many are crossfaded — both below the limit, so no shape harmonic
///   passes it, and the timbre moves smoothly as the frequency does.  Cost:
///   up to an octave below the limit is faded (at 1× the limit is Nyquist).
///   At 2× the limit is 0.75·sr (0.375 cycles per sample at the 2× rate),
///   so the fade sits at 0.375–0.75·sr, mostly above the audible band, and
///   a Ring product of two waves (≤ 1.5·sr) folds about the 2× Nyquist sr
///   to no lower than sr/2, where the decimator removes it.  Sine stays
///   std::sin.
/// - The phase-modulation sidebands themselves alias as in MatrixFM; 2×
///   removes them up to the decimator's band.
/// - Fold: first-order antiderivative anti-aliasing in the well-conditioned
///   form sin(d·m + b)·sin(w)/w (as Wavefolder), costing a second sin and a
///   half-sample delay on that operator; with 2× for more.
/// - Ring: no per-operator measure beyond the tables (above); use 2×.
/// - Noise: none: folded noise is noise of the same kind; the main lobe
///   is clean while f_c + width·f_c < sr/2.
/// - Filter: linear, adds no harmonics.  Recomputes its coefficients
///   (one tan) only on samples where its cutoff or resonance moved.
///
/// ## Looping envelope and pitch envelope
///
/// `setLoop(op, true)`: while the gate is held the operator's envelope
/// cycles attack → decay (AdsrEnvelope::setLoop): an LFO between ≈ sustain
/// and 1 with period attack·(1 − sustain) + decay.  At noteOff the loop
/// stops and the release starts from the current level, so the voice still
/// ends after its gate; idle detection is unchanged (a looping carrier is
/// live until its release ends).
///
/// `setPitchStart(op, ratio)` / `setPitchFall(op, seconds)`: each note the
/// operator starts at ratio × its frequency and falls back in pitch: the
/// offset in octaves is log2(ratio)·e^(−6.908·t / fall), 1/1000 of its
/// start at t = fall (the −60 dB convention of the envelopes).  It snaps to
/// exactly 1 once below 1e-6 octave (0.0012 cent, far below the ≈ 5 cent
/// pitch discrimination limit) and then costs nothing.  Ratio 1 = off.
/// Keeps falling after noteOff.
///
/// ## Live changes and staged notes
///
/// A value set on a sounding voice behaves as in MatrixFM (glides over the
/// glide time, or applies at once where documented; ratios, detunes and the
/// base frequency glide in octaves once enabled), except the kind: a kind
/// change on a sounding voice (or one still ringing out at 2×) waits for
/// the next note start, or reset (switching what an operator is mid-note
/// would be discontinuous); on an idle voice it applies at once.  The
/// latest call decides: setting the kind in effect again cancels a waiting
/// change.
///
/// `next()` stages values for the next note instead: any subset of the
/// base frequency, edge amounts and per-operator values, set through the
/// same setters on the object `next()` returns.  They apply in the sample
/// the next note starts — at noteOn from silence, or after the 1 ms
/// retrigger fade when the voice still sounds — with no glide, so the new
/// note's attack starts with exactly those values (and gives the same
/// samples a fresh voice set up with them would, phase reset on; at 2× the
/// decimator still holds the fade's last samples, so the first 23 output
/// samples also carry the old note's faded tail) — glide times and pitch
/// glides included: a staged frequency or ratio starts the note at that
/// value, and a live glide still moving is taken at its target.  The
/// old note's fading tail keeps rendering with the live values: the voice
/// holds two copies, the live set (the tail's) and the staged one, so
/// staging costs a store per value and applying it at the note start a
/// pass over the staged values — nothing per sample.  Staged values are
/// taken by the next note start and cleared; unstaged live values carry
/// over as before.  A staged value overrides a live change of the same
/// value made after staging, and a staged kind overrides a waiting live
/// kind change.
template <int N>
class BasicMatrixSynth : public detail::MatrixVoiceCore<N, BasicMatrixSynth<N>>
{
    static_assert(N == 4 || N == 6, "BasicMatrixSynth is built for 4 or 6 operators");

public:
    using Kind = MatrixKind;
    using FilterMode = MatrixFilterMode;

    static constexpr float kMinNoiseWidth = 0.01f;
    static constexpr float kMaxNoiseWidth = 4.0f;
    static constexpr float kMinFoldGain = 1.0f;
    static constexpr float kMaxFoldGain = 16.0f;
    /// Pitch envelope start ratio: ±4 octaves.
    static constexpr float kMinPitchStart = 1.0f / 16.0f;
    static constexpr float kMaxPitchStart = 16.0f;
    static constexpr float kMaxPitchFall = 30.0f;
    /// Clamp on a Filter's input sum: N − 1 inputs at amount 1, each at
    /// most 2 (Fold's bound) — see "Output bound".
    static constexpr float kFilterInputLimit = 2.0f * static_cast<float>(N - 1);
    /// Fold's DC blocker corner.
    static constexpr float kFoldDcHz = 10.0f;
    /// Table layout (see "Aliasing").
    static constexpr int kTableSize = 4096;
    static constexpr int kTableLevels = 11; // 1, 2, 4 … 1024 harmonics

    /// Ready to play at 44.1 kHz: 440 Hz, operator 0 the only carrier, every
    /// operator a Tone at shape 0 (sine), ratio 1 / level 1, attack 1 ms,
    /// decay 0.2 s, sustain 1, release 0.2 s, velocity sensitivity 1, no
    /// loop, no pitch envelope, no modulation; Noise width 0.5, fold gain 1
    /// and bias 0, filter resonance 0 in Low mode (taken when a kind is
    /// set).
    BasicMatrixSynth();

    // --- Routing ---
    /// Edge amount, clamped to [0, 1] (see "Edges").  Glides (glide time).
    void setModulation(int src, int dst, float amount);
    float getModulation(int src, int dst) const;

    // --- Kind and kind parameters (op 0..N − 1; out-of-range op ignored) ---
    /// At once on an idle voice, else at the next note start (see "Live
    /// changes and staged notes").  Clamped to the enum's range.
    void setKind(int op, Kind kind);
    /// The kind in effect (a change waiting for the next noteOn is not
    /// reported until it applies).
    Kind getKind(int op) const;
    /// Wave shape, clamped to [0, 1]: 0 sine, ⅓ triangle, ⅔ saw, 1 square.
    /// Tone, Ring and Fold.  Glides (glide time).
    void setShape(int op, float shape);
    /// Noise band width as a fraction of the centre, clamped to
    /// [0.01, 4].  Applies at once (it sets the rate random values are
    /// drawn at; the signal stays continuous).
    void setNoiseWidth(int op, float width);
    /// Fold gain G, clamped to [1, 16].  Glides (glide time).
    void setFoldGain(int op, float gain);
    /// Fold bias, clamped to [−1, 1].  Glides (glide time).
    void setFoldBias(int op, float bias);
    /// Filter resonance, clamped to [0, 1] → Q 0.5 … 20.  Glides (glide
    /// time).
    void setFilterResonance(int op, float resonance);
    /// Filter response; the change crossfades over the glide time.
    void setFilterMode(int op, FilterMode mode);

    // --- Envelope options ---
    /// Loop the operator's envelope while the gate is held (see above).
    /// Applies from the current stage on.
    void setLoop(int op, bool on);
    /// Pitch envelope start ratio, clamped to [1/16, 16]; 1 = off.  Taken
    /// at the next note start.
    void setPitchStart(int op, float ratio);
    /// Pitch envelope fall time to 1/1000 of the start offset, clamped to
    /// [0, 30] s.  Applies at once (the offset stays continuous).
    void setPitchFall(int op, float seconds);

    float getShape(int op) const;
    float getNoiseWidth(int op) const;
    float getFoldGain(int op) const;
    float getFoldBias(int op) const;
    float getFilterResonance(int op) const;
    FilterMode getFilterMode(int op) const;
    bool getLoop(int op) const;
    float getPitchStart(int op) const;
    float getPitchFall(int op) const;

    /// Values staged for the next note start (see "Live changes and staged
    /// notes").  Setters mirror the voice's own and clamp the same way when
    /// they apply; an out-of-range operator is ignored.  Setting is a store
    /// and a bit — cheap enough to restage every value on every note.
    class NextNote
    {
    public:
        void setFrequency(float hz);
        void setModulation(int src, int dst, float amount);
        void setOutput(int op, float amount);
        void setRatio(int op, float ratio);
        void setDetune(int op, float cents);
        void setLevel(int op, float level);
        void setAttack(int op, float seconds);
        void setDecay(int op, float seconds);
        void setSustain(int op, float level);
        void setRelease(int op, float seconds);
        void setVelocitySensitivity(int op, float sens);
        void setKind(int op, Kind kind);
        void setShape(int op, float shape);
        void setNoiseWidth(int op, float width);
        void setFoldGain(int op, float gain);
        void setFoldBias(int op, float bias);
        void setFilterResonance(int op, float resonance);
        void setFilterMode(int op, FilterMode mode);
        void setLoop(int op, bool on);
        void setPitchStart(int op, float ratio);
        void setPitchFall(int op, float seconds);
        /// Drop everything staged.
        void clear();
        bool empty() const;

    private:
        friend class BasicMatrixSynth;
        enum Field
        {
            kOutput, kRatio, kDetune, kLevel, kAttack, kDecay, kSustain, kRelease,
            kVelSens, kKind, kShape, kNoiseWidth, kFoldGain, kFoldBias, kResonance,
            kFilterMode, kLoop, kPitchStart, kPitchFall, kFieldCount
        };
        void set(Field f, int op, float v);

        float value_[kFieldCount][N] = {};
        unsigned dirty_[kFieldCount] = {};
        float mod_[N][N] = {};
        uint64_t modDirty_ = 0; // bit src·N + dst
        float freq_ = 0.0f;
        bool freqDirty_ = false;
    };

    NextNote& next() { return next_; }
    const NextNote& next() const { return next_; }

private:
    friend class detail::MatrixVoiceCore<N, BasicMatrixSynth<N>>;
    using Core = detail::MatrixVoiceCore<N, BasicMatrixSynth<N>>;
    using Glide = typename Core::Glide;

    struct Ext
    {
        // Read every sample by every kind: kept together at the front.
        Kind kind = Kind::Tone;
        float pitchOct = 0.0f; // pitch envelope offset in octaves (0 = off)
        double pitchMul = 1.0; // frequency multiplier in effect
        // Phase input of the previous sample (radians), for the shape
        // tables' instantaneous frequency.
        float pmPrev = 0.0f;
        float pitchCoef = 0.0f; // per-sample factor of pitchOct
        Glide shape;

        Glide foldGain;
        Glide foldBias;
        Glide resonance;
        Glide modeWeight[3]; // Low, Band, High
        float noiseWidth = 0.5f;
        FilterMode filterMode = FilterMode::Low;
        bool loop = false;
        float pitchStart = 1.0f;
        float pitchFall = 0.0f;

        // Noise.
        uint32_t rng = 1;
        float noisePos = 0.0f;
        float noiseA = 0.0f, noiseB = 0.0f;
        // Fold: ADAA previous input, DC blocker state.
        float foldPrev = 0.0f;
        float dcIn = 0.0f, dcOut = 0.0f;
        // Filter: TPT state and the coefficients for the cached cutoff / Q.
        float ic1 = 0.0f, ic2 = 0.0f;
        float cachedCutoff = -1.0f, cachedRes = -1.0f;
        float g = 0.0f, k = 2.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f, peakInv = 1.0f;
        // Kind set live on a sounding voice, waiting for the next note
        // start (−1: none).
        int pendingKind = -1;
    };

    // MatrixVoiceCore hooks.
    IDEATH_MATRIX_INLINE void renderOperators(float* y);
    void onRate();
    void onReset();
    void beginNote();
    void onRestart();
    void tickGlides();
    void snapGlides();

    void applyStaged();
    void applyKind(int op, Kind kind);
    void takePendingKind(int op);
    void clearKindState(int op);
    void startPitchEnvelope(int op);
    void updatePitchCoef(int op);
    float wave(Ext& x, double phase, float pm, float inc) const;
    void updateFilter(Ext& x, float cutoff);

    Ext ext_[N];
    float amount_[N][N] = {}; // edge amounts as set (getModulation)
    NextNote next_;
    // Shape-table harmonic limit in cycles per sample at the running rate:
    // 0.5 at 1× (Nyquist), 0.375 at 2× (= 0.75·sr, 1.5× the base Nyquist;
    // see "Aliasing").
    float tableLimit_ = 0.5f;
    float dcCoef_ = 0.0f;
    const float* tables_ = nullptr; // [3 shapes][kTableLevels][kTableSize + 1]
};

extern template class detail::MatrixVoiceCore<4, BasicMatrixSynth<4>>;
extern template class detail::MatrixVoiceCore<6, BasicMatrixSynth<6>>;
extern template class BasicMatrixSynth<4>;
extern template class BasicMatrixSynth<6>;

using MatrixSynth = BasicMatrixSynth<4>;
using MatrixSynth6 = BasicMatrixSynth<6>;

} // namespace ideath

#pragma pop_macro("IDEATH_MATRIX_INLINE")
