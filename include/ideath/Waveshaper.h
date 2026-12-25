#pragma once

#include <ideath/Antialiasing.h>

namespace ideath {

namespace detail {

/// First-order DC blocker: TPT one-pole high-pass, x − LP(x), state in
/// double.  The corner sits far below the audible band, where a float
/// one-pole would lose the DC it is meant to remove to rounding: the LP
/// state's rounding is amplified by 1/(1 − p) ≈ 1/(2·tan(π·fc/sr)) ≈ 1500
/// at 5 Hz / 48 kHz, i.e. 1e−4 of residual DC in float, 2e−13 in double.
class DcBlocker
{
public:
    void prepare(float sampleRate, float cornerHz);
    void reset() { s_ = 0.0; }
    float process(float x)
    {
        const double v = (static_cast<double>(x) - s_) * G_;
        const double lp = v + s_;
        s_ = lp + v + 1e-25; // DC-offset denormal guard (linear state)
        return static_cast<float>(static_cast<double>(x) - lp);
    }

private:
    double G_ = 0.0; // g / (1 + g), g = tan(π·fc / sr)
    double s_ = 0.0;
};

} // namespace detail

/// Memoryless waveshaper family with antiderivative anti-aliasing, the
/// companion of Saturation::AntialiasedTanh and Wavefolder.
///
/// Curves, u = drive · x, each side with its own ceiling: a₊ for u ≥ 0, a₋
/// below (bias, see Asymmetric):
/// - HardClip:   clamp(u, −a₋, a₊) — at bias 0 clamp(u, −1, 1).
/// - Asymmetric: a·tanh(u / a) with a = a₊ for u ≥ 0 and a = a₋ for u < 0.
///   Both sides leave 0 with slope 1 and curvature 0 (small signals pass
///   clean), then bend into their own ceiling: the knee and the ceiling of
///   a side are both at |u| ≈ a.  bias b ∈ [−1, 1] lowers one side's
///   ceiling by 12·|b| dB: a₊ = 2^(−2·max(b, 0)), a₋ = 2^(−2·max(−b, 0)).
///   b = 0 is a plain tanh (odd: odd harmonics only); b > 0 bends the
///   positive half earlier, b < 0 the negative half, and the curve's even
///   part (a₊·tanh(u/a₊) − a₋·tanh(u/a₋))/2 puts even harmonics and DC in
///   the output.  12 dB at full bias leaves the reduced side a quarter of
///   the swing: clearly lopsided, not yet a half-wave rectifier.
/// Dead zone w ∈ [0, 1] (setDeadZone, default 0), in units of u (the
/// unbiased knee is at 1): the curve is 0 for |u| ≤ w and starts from
/// there, c(u) = curve(u ∓ w) — small signals drop out and a decaying note
/// breaks up instead of fading (a starved transistor's gating).  Odd, so
/// it adds no DC.
///
/// DC: a bias gives the curve an even part, and with it DC.  The output
/// goes through a built-in high-pass at 5 Hz (detail::DcBlocker): always in
/// Asymmetric, and in HardClip once the bias has been non-zero since the
/// last reset() or setMode() — an unbiased HardClip stays the bare clamp
/// (bit-exact in Off), and moving the bias back to 0 does not step the
/// output by the blocker's state.  5 Hz is two octaves under the 20 Hz
/// bottom of hearing — at 20 Hz it costs 0.26 dB and 14° — and its 32 ms
/// time constant clears the DC step of a note onset (or of a bias change)
/// to −40 dB in 0.15 s rather than leaving it to eat headroom; a higher
/// corner would thin the bass, a lower one hold the offset longer.
/// setDcBlocking(false) removes it in both modes (for a host that runs its
/// own, as Distortion does); Off then outputs curve() bit-exact.
///
/// Anti-aliasing (setAntialiasing, default Off), as in Antialiasing:
/// Adaa outputs the mean of the curve over the line between the previous
/// and the current input, (F(x) − F(x₁)) / (x − x₁), with F(x) = G(d·x)/d
/// in double and G(u) = ∫₀ᵘ c, per side with v = |u| − w and that side's a
/// (0 inside the dead zone):
///   HardClip:   G = v²/2 for v ≤ a, else a·v − a²/2;
///   Asymmetric: G = a²·log cosh(v / a).
/// (At w = 0, a = 1: HardClip F = d·x²/2 inside the knees, |x| − 1/(2d)
/// outside.)  G is continuous with continuous slope c at every join — the
/// knees, the dead-zone edges and 0, where both sides give G = 0 and
/// c = 0 — so a step across any of them needs no special case.  G is even
/// at bias 0, not otherwise (the two sides use different ceilings).  When
/// |x − x₁| < 1e−7 the quotient is replaced by the curve at the midpoint:
/// the difference of two nearly equal F values loses ≈ 1e−16·|F| / |Δx| (4e−9 at |x| = 4), and the
/// midpoint differs from the true mean by at most d·|Δx|/8 (8e−7 at drive
/// 64, at a HardClip knee).  F(x₁) is carried between samples and
/// recomputed only after a drive, bias, dead-zone or mode change.  Adaa2x
/// runs the same ADAA at 2× between the halfband filters; the DC blocker
/// runs at the base rate after them.  Off evaluates curve() itself (then
/// the DC blocker where it runs).
///
/// Output for any input: the curve lies in [−a₋, a₊] ⊂ [−1, 1] (Off / Adaa:
/// a mean of such values).  With the DC blocker the high-pass subtracts a
/// one-pole low-pass of it, whose impulse response is non-negative, so the
/// paper bound is a₊ + a₋ ≤ 2 (a signal held at one ceiling that jumps to
/// the other); a DC-free program stays within ≈ ±1.  Without it: a₊ / a₋,
/// ±1 at most.  Adaa2x multiplies either bound by the downsampling FIR's
/// Σ|h| = 1.59 (±3.18 at most), as for Wavefolder / AntialiasedTanh.
class Waveshaper
{
public:
    enum class Mode
    {
        HardClip,
        Asymmetric,
    };

    static constexpr float kMinDrive = 1.0f;
    /// 64 = +36 dB: brings a −36 dBFS input to the knee, so a quiet track
    /// can clip as hard as a loud one.
    static constexpr float kMaxDrive = 64.0f;
    /// Ceiling cut of the reduced side at |bias| = 1, in octaves of
    /// amplitude (2 = 12 dB).
    static constexpr float kBiasOctaves = 2.0f;
    static constexpr float kDcCornerHz = 5.0f;

    /// Prepared at 44.1 kHz, so the DC blocker works without prepare().
    Waveshaper() { prepare(44100.0f); }

    void prepare(float sampleRate);
    void reset();

    /// Changing the mode keeps the anti-aliasing state (the next ADAA step
    /// re-reads F(x₁) on the new curve) and clears the DC blocker.
    void setMode(Mode mode);
    Mode getMode() const { return mode_; }

    /// Gain before the curve, clamped to [kMinDrive, kMaxDrive].
    void setDrive(float drive);

    /// Asymmetry, clamped to [−1, 1]: the ceilings of both modes.
    void setBias(float bias);

    /// Dead zone in units of u, clamped to [0, 1].
    void setDeadZone(float width);

    /// Default on (where it runs: see the class comment).  Turning it off
    /// or on clears the blocker's state.
    void setDcBlocking(bool enabled);

    /// Default Off.  Changing the anti-aliasing mode clears the ADAA memory
    /// and the halfband histories (the latency changes, so the switch is
    /// not click-free); it leaves the DC blocker running.
    void setAntialiasing(Antialiasing mode);
    Antialiasing getAntialiasing() const { return aaMode_; }

    /// Delay in samples: 0 (Off), 0.5 (Adaa), 22.75 (Adaa2x).
    float latencySamples() const { return detail::adaaLatency(aaMode_); }

    /// The naive curve (no anti-aliasing, no DC blocker).  `bias` and
    /// `deadZone` are used as given (clamp them first); drive likewise.
    static float curve(Mode mode, float x, float drive, float bias, float deadZone = 0.0f);

    float process(float input);

private:
    float adaa(float x);
    double antiderivative(double x) const;
    float curveAt(float x) const;

    float sampleRate_ = 44100.0f;
    Mode mode_ = Mode::HardClip;
    float drive_ = 1.0f;
    float bias_ = 0.0f;
    float deadZone_ = 0.0f;
    bool dcBlocking_ = true;
    bool biasSinceReset_ = false; // HardClip runs the DC blocker once set
    float ceilPos_ = 1.0f;  // a₊
    float ceilNeg_ = 1.0f;  // a₋
    Antialiasing aaMode_ = Antialiasing::Off;

    float prevInput_ = 0.0f;
    double prevF_ = 0.0;
    bool prevFStale_ = false; // F(x₁) computed with other drive / bias / dead zone / mode
    detail::Halfband2x halfband_;
    detail::DcBlocker dc_;
};

} // namespace ideath
