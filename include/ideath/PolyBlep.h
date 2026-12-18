#pragma once

namespace ideath {

/// 2-point polyBLEP / polyBLAMP corrector for discontinuities that fall
/// between samples: hard-sync resets, waveform wraps, phase-distortion
/// breakpoints.
///
/// A naive signal with a jump of `height` at a fractional time aliases
/// because the jump's spectrum falls only as 1/f.  `addStep` adds the
/// 2-point polyBLEP residual to the sample before and the sample after the
/// event, which turns the jump into the jump convolved with a triangle of
/// half-width one sample (the linear B-spline): its spectrum is multiplied
/// by sinc²(f/sr), so what folds back from f = k·sr ± f_a is scaled by
/// sinc²(k ± f_a/sr) (≈ −38 dB at f_a = 0.1·sr from the first image, −12 dB
/// at 0.4·sr).  `addRamp` does the same for a jump in slope (polyBLAMP, the
/// residual's integral), whose spectrum falls as 1/f².  The triangle leaves
/// straight segments unchanged, so a piecewise-linear naive waveform (saw,
/// triangle, hard-synced or not) with every value and slope jump corrected
/// becomes exactly the sampled triangle-filtered waveform.  Corrections are
/// linear: several events per sample, or events closer than a sample, add.
///
/// Timing (one sample of latency): for each sample, first report the events
/// since the previous sample, then pass the naive sample:
///
///     // event at fraction `delay` of a sample before sample n (0 ≤ delay < 1)
///     blep.addStep(delay, valueAfter - valueBefore);
///     blep.addRamp(delay, (slopeAfter - slopeBefore));   // per sample
///     out = blep.process(naive_n);                       // returns sample n − 1
///
/// For hard sync of a stateless read (`readAt`): when the master wraps
/// `delay` samples before sample n, the slave's phase restarts there; the
/// step is the read at the restart phase minus the read where the slave
/// would have been at that instant, both at the slave's increment, and the
/// ramp is the difference of the two slopes (e.g. by finite difference of
/// readAt).  The correction band-limits the jump and the kink only, not the
/// table content cut off at the restart: a band-limited table carries
/// harmonics up to near its level's Nyquist, and truncating them mid-cycle
/// spreads them.  Measured on synced band-limited saw tables (master
/// 100 Hz–2 kHz × slave ratio 1.27–4.9, 44.1 kHz): alias 30–59 dB below the
/// harmonics, worse at higher pitch (−30 to −44 dB at a 2 kHz master), and
/// 0–19 dB below the uncorrected reset — least where the reset lands on the
/// table's own jump (ratio 2.5 restarts from phase 0.5, the saw's edge:
/// 3–11 dB) or where the slave is so high that its table holds only a few
/// harmonics (2 kHz × 4.9: 0 dB).  Restart where the table is
/// smooth: a table whose phase 0 sits inside a transition (a square with its
/// edge at 0) restarts on its Gibbs ripple.
///
/// Output: a value step's corrected samples lie between the levels before
/// and after it (the triangle is non-negative); a slope change of s per
/// sample moves the two samples by ≤ |s|/6.
class PolyBlep
{
public:
    static constexpr int kLatency = 1;

    PolyBlep() = default;

    /// No sample-rate dependence (delays are in samples); clears state.
    void prepare(float sampleRate);
    void reset();

    /// Value jump of `height` at `delay` ∈ [0, 1] samples before the next
    /// processed sample (clamped; non-finite arguments are ignored).
    void addStep(float delay, float height);

    /// Slope jump of `slopeChange` (value per sample) at `delay` ∈ [0, 1]
    /// samples before the next processed sample (clamped; non-finite
    /// arguments are ignored).
    void addRamp(float delay, float slopeChange);

    /// Takes naive sample n, returns corrected sample n − 1.
    float process(float x);

private:
    float held_ = 0.0f;     // sample n − 1 (naive)
    float heldCorr_ = 0.0f; // its correction
    float nextCorr_ = 0.0f; // correction for the sample about to arrive
};

} // namespace ideath
