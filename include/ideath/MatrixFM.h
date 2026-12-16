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
/// over the glide time, `kSmoothingSeconds` = 10 ms by default: long enough
/// to sit inside the 5–10 ms on/off ramps commonly used to keep a switched
/// tone free of audible transients, short enough to stay within the ≈ 10 ms
/// of control latency a player does not notice.  Allowed step: a glided
/// value moves by |Δ|/N per sample (N = samples in the glide time), and
/// that is the step it adds where it acts — an index or feedback glide
/// ≤ |Δ|/N rad on the phase of the operator it feeds, a level glide ≤ |Δ|/N
/// on that operator's output, an output glide ≤ 2·|Δ|/N on the voice output
/// (through the normalisation).  Even a full-range index move
/// (kMaxModIndex) at 10 ms adds ≤ 4π/441 = 0.0285 rad per sample at
/// 44.1 kHz, the slope a full-scale 200 Hz sine already has.  Further
/// downstream it is scaled like any change of that operator: by the index
/// of each modulation edge it passes (a modulator's level glide moves its
/// target's phase by ≤ mod·|Δ|/N) and by 1/(1 − β) through self-feedback
/// below β = 1.  While the voice is idle values apply at once at the next
/// note.  Velocity sensitivity is taken at the next note start.  Envelope
/// times and sustain apply to the stage in progress (AdsrEnvelope) and do
/// not glide: a sustain change while an operator sits at its sustain level
/// moves that level at once (a step, like any AdsrEnvelope) — also for an
/// operator that has decayed to sustain 0, as long as the voice still
/// sounds; once the voice is idle (see `isActive`) nothing changes until
/// the next note.
///
/// ## Glide time and pitch glides
///
/// `setGlideTime(seconds)` (0–30 s) sets how long those glides take, to
/// move a sounding note to another setting over tens of milliseconds to
/// seconds without the caller recomputing every value each block.  Each
/// glide keeps the end it was started with; a new target mid-glide starts a
/// new glide from the current value, so nothing jumps.  A target set every
/// sample therefore follows like a one-pole lag with time constant N: each
/// sample moves (target − value)/N.  Glides run in double and are computed
/// from the target and the samples left (not accumulated), so neither a
/// long glide nor a lag stalls on float resolution: the value read stays
/// within half a float step of its line.
///
/// Ratio, detune and `setFrequency` only change phase increments, so the
/// phase stays continuous and by default they apply at once (frequency:
/// safe to call every sample).  They can glide too, at a constant rate in
/// octaves — ratio 1 → 4 passes 2 half-way, as pitch is heard:
///   - `setRatioGlide(true)`: ratio and detune changes glide over the glide
///     time, with the rest of the timbre (a ratio is part of it);
///   - `setFrequencyGlideTime(seconds)`: base frequency changes glide over
///     their own time, 0 (at once) by default.  Kept apart from the glide
///     time because the frequency is often driven every sample by the
///     caller (its own glide, vibrato, a pitch envelope), where a glide
///     would lag it, while the timbre glides.
/// Both work through the phase increments, so they never step the signal.
/// Nothing glides on an idle voice or into a note start: a note starts on
/// every target, and values staged for the next note (MatrixSynth's
/// `next()`) apply there without a glide.  So set a note's values before
/// its `noteOn`: from silence the note starts at once, and a change made
/// after that is a live change that glides (on a sounding voice, changes
/// made during the 1 ms retrigger fade are still taken by the restart; see
/// Notes).  While nothing moves, the glides cost two counter checks per
/// sample.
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
/// latest noteOn).  A second noteOn during the fade does not lengthen it:
/// the restart still comes 1 ms after the first, with the latest
/// velocity.  `isRestarting()` is true while that fade runs (from the
/// noteOn until the process call on which the restart happens returns;
/// never for a noteOn on a silent voice, ring-out included).  An
/// oversampling switch requested during the fade waits for silence, so it
/// does not change the fade.  Live changes made during the fade are taken
/// by the restart: the new note starts on them, with no glide.  A change
/// meant to glide from the note's start — start at A, glide to B — sets A
/// before or during the fade and B once `isRestarting()` is false, rather
/// than counting the fade's length from `kChokeSeconds` (rounded to whole
/// samples at the internal rate, 2·sr at 2×).  With phase reset off the
/// operators keep running through the restart.  A silent (idle) voice
/// computes nothing, so its phases hold until the next note.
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
class BasicMatrixFM : public detail::MatrixVoiceCore<N, BasicMatrixFM<N>>
{
    static_assert(N == 4 || N == 6, "BasicMatrixFM is built for 4 or 6 operators");

public:
    /// Ready to play at 44.1 kHz: 440 Hz, operator 0 the only carrier, every
    /// operator at ratio 1 / level 1 with attack 1 ms, decay 0.2 s,
    /// sustain 1, release 0.2 s, velocity sensitivity 1, no modulation.
    BasicMatrixFM();

    /// Phase deviation in radians that `src` puts on `dst`, clamped to
    /// [0, kMaxModIndex].  src == dst is self-feedback.  Glides (glide
    /// time).
    void setModulation(int src, int dst, float radians);
    float getModulation(int src, int dst) const;

    // The rest of the interface (pitch, notes, outputs, per-operator
    // parameters, oversampling, process) is MatrixVoiceCore's, documented
    // there; this class supplies the sine operators.

private:
    friend class detail::MatrixVoiceCore<N, BasicMatrixFM<N>>;

    // MatrixVoiceCore hooks: sine operators keep no state of their own.
    IDEATH_MATRIX_INLINE void renderOperators(float* y);
    void onRate() {}
    void onReset() {}
    void beginNote() {}
    void onRestart() {}
    void tickGlides() {}
    void snapGlides() {}
};

extern template class detail::MatrixVoiceCore<4, BasicMatrixFM<4>>;
extern template class detail::MatrixVoiceCore<6, BasicMatrixFM<6>>;
extern template class BasicMatrixFM<4>;
extern template class BasicMatrixFM<6>;

using MatrixFM = BasicMatrixFM<4>;
using MatrixFM6 = BasicMatrixFM<6>;

} // namespace ideath

#pragma pop_macro("IDEATH_MATRIX_INLINE")
