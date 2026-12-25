#pragma once

#include <ideath/Antialiasing.h>
#include <ideath/Waveshaper.h>

namespace ideath {

/// Overdrive / fuzz: a Waveshaper curve with the circuit around it — tone
/// shaping on both sides of the curve, an operating point that moves with
/// the playing, supply sag, level compensation and a time-aligned dry mix.
///
/// Signal path (all at the base rate except the curve, which runs at 2×
/// under Adaa2x):
///
///   x → tight (pre) → × sag → − bloom shift → curve → tight (post)
///     → DC blocker → tone → × compensation → mix with dry → × level
///
/// Modes: Overdrive = Waveshaper::Asymmetric (soft, a·tanh per side),
/// Fuzz = Waveshaper::HardClip; bias (−1..1) sets the per-side ceilings
/// as in Waveshaper.  Drive 0–36 dB (Waveshaper's 1–64).
///
/// Tight (setTight, corner 20–1000 Hz, amount 0–24 dB, default 0 dB = off):
/// an emphasis pair.  Before the curve a first-order low shelf
/// (s + g·ω)/(s + ω), g = 10^(−amount/20), cuts the lows by `amount`;
/// after it the exact inverse lifts them back (same TPT one-pole, solved
/// for its input, so the pair is the identity in exact arithmetic while
/// the curve is linear).  Below clipping the response is flat; once
/// clipping starts the lows reach the knee `amount` dB later than the
/// mids, so bass stays clean under a distorted top and stops
/// intermodulating with it — the frequency-dependent clipping of a stage
/// whose coupling network rolls off the lows before the clipper.
///
/// Bloom (setBloom 0–1, setBloomRecovery 10 ms–1 s, default 0 / 100 ms):
/// the operating point moves with the playing, as a grid-leak-biased tube
/// stage's does.  Where the driven signal u passes the positive clip
/// point — a₊, plus the dead zone in Fuzz, where the curve reaches a₊ — the
/// grid conducts and charges the coupling capacitor; the charge shifts the
/// operating point down by o, which recovers through the grid leak.  Here
/// o follows bloom · max(u − clip point, 0) (u already shifted by o, so
/// the shift limits itself as the grid stops conducting) with a 1 ms
/// attack — inside one cycle of a low E string (12 ms), as a capacitor
/// charging through the conduction resistance, far below the leak, does
/// (two decades under the default 100 ms recovery) — and the recovery time
/// as release.  o is capped at 1 (one knee width): beyond that the quiet
/// part of the waveform sits in the negative clip and the stage gates,
/// which is what starve is for.  The shifted curve is lopsided, so loud
/// notes gain even harmonics and then clean up as the shift recovers.  The
/// shift's own DC goes to the DC blocker.
///
/// Sag (setSag, 0–12 dB, default 0): the supply droops under load.  An
/// envelope of min(|curve output|, 1) (Adaa2x's downsampler can overshoot
/// the ceiling; 10 ms attack, 100 ms release — the library's attack and
/// release defaults) lowers the gain before the curve by sag · envelope
/// dB, so a fully clipped output (|c| ≈ 1 throughout) is driven `sag` dB
/// less, then swells back as it lets go.
///
/// Starve (setStarve, 0–1, default 0; Fuzz only): Waveshaper's dead zone in
/// units of u = drive·x (the unbiased knee is at 1) — signals with |u|
/// below it drop out, so a decaying note sputters instead of fading; at 1
/// nothing under the unbiased knee passes.  Overdrive ignores it (a tube
/// stage does not gate); set there, it is kept and applies once the mode
/// is Fuzz.
///
/// Tone (setTone, 1 kHz to 0.45·sr, default 0.45·sr): first-order TPT
/// low-pass after the curve (a pedal tone cap's 6 dB/oct).  At the default
/// it costs ≤ 0.09 dB below 10 kHz at 44.1 kHz and up; a corner at
/// Nyquist would be a pole on the unit circle, so 0.45·sr is the top.
///
/// DC blocker: Waveshaper's 5 Hz high-pass (detail::DcBlocker), after the
/// tight post-shelf — the post-shelf lifts DC by up to 24 dB, so the
/// curve's DC (bias, bloom) is removed after it (the Waveshaper's own
/// blocker is switched off).
///
/// Level compensation: the output is scaled by
/// comp(d) = r / curve(r, d) with r = −18 dBFS (EBU R68 alignment level),
/// the curve at bias 0 without dead zone — a −18 dBFS input level comes
/// out at −18 dBFS at any drive, so turning the drive changes the
/// character, not the loudness.  A sine at peak r gives a fundamental
/// between r and (4/π)·r (a compressive curve's fundamental exceeds its
/// peak, up to the square's 4/π), so 0 to +2.1 dB across the drive range.
/// comp ≤ 1.006 (drive 0 dB, where tanh(r) < r).  Level (±24 dB) comes on
/// top, applied to the mix.
///
/// Mix (0–1, default 1): the dry path matches the curve's latency — Off:
/// x; Adaa: the two-point mean (identity's ADAA, half-sample delay);
/// Adaa2x: x through its own pair of halfband filters with the same mean at
/// 2× — so dry and wet are time-aligned at every mix.  The wet path runs at
/// every mix (no state goes stale).
///
/// Output: |y| ≤ level · (mix · 2 · L · comp(d) · k / g
///                        + (1 − mix) · k_dry · max|x|),
/// g = 10^(−tight amount/20), k = 1 (Off, Adaa) or 1.59 (Adaa2x: the
/// downsampler's Σ|h|), k_dry = 1 or 1.59 × 2.18 = 3.46 (the upsampler's
/// 2Σ|g| as well).  The curve is within [−1, 1]; the post-shelf is
/// 1 + ((1 − g)/g)·LP with a non-negative unit-area LP impulse, L1 ≤ 1/g;
/// the DC blocker doubles a signal held at one side that jumps to the
/// other (≤ 2); L is the tone LP's L1 norm, max(1, 2G) with
/// G = tan(πf/sr)/(1 + tan(πf/sr)) — above sr/4 its pole is negative and
/// the impulse response alternates — 1.727 at the 0.45·sr top (the
/// default).  At defaults (drive 12 dB, comp 0.272) ±0.94; the paper worst
/// case (drive 0 dB, tight 24 dB, level +24 dB, Adaa2x, tone open) is
/// ±1387 — a low square lifted by both 24 dB stages.  Program material at
/// defaults sits near its input level.
///
/// Latency: the curve's (0 / 0.5 / 22.75 samples).
class Distortion
{
public:
    enum class Mode
    {
        Overdrive,
        Fuzz,
    };

    static constexpr float kMaxDriveDb = 36.0f;
    static constexpr float kMinTightHz = 20.0f;
    static constexpr float kMaxTightHz = 1000.0f;
    static constexpr float kMaxTightDb = 24.0f;
    static constexpr float kMinToneHz = 1000.0f;
    static constexpr float kBloomAttackSec = 0.001f;
    static constexpr float kMinBloomRecoverySec = 0.01f;
    static constexpr float kMaxBloomRecoverySec = 1.0f;
    static constexpr float kMaxBloomShift = 1.0f;
    static constexpr float kMaxSagDb = 12.0f;
    static constexpr float kSagAttackSec = 0.01f;
    static constexpr float kSagReleaseSec = 0.1f;
    static constexpr float kMaxLevelDb = 24.0f;
    /// −18 dBFS: the level compensation's reference input.
    static constexpr float kCompensationRef = 0.12589254f;

    /// Prepared at 44.1 kHz, so it works without prepare().
    Distortion();

    void prepare(float sampleRate);
    void reset();

    void setMode(Mode mode);
    Mode getMode() const { return mode_; }

    /// Gain before the curve, dB, clamped to [0, 36].
    void setDrive(float db);
    /// Per-side ceilings, clamped to [−1, 1] (Waveshaper::setBias).
    void setBias(float bias);
    /// Corner clamped to [20, 1000] Hz (and 0.45·sr); amount to [0, 24] dB.
    void setTight(float cornerHz, float amountDb);
    /// Corner clamped to [1000 Hz, 0.45·sr].
    void setTone(float cornerHz);
    /// Amount clamped to [0, 1]; recovery to [0.01, 1] s.
    void setBloom(float amount);
    void setBloomRecovery(float seconds);
    /// Clamped to [0, 12] dB.
    void setSag(float db);
    /// Clamped to [0, 1]; Fuzz only.
    void setStarve(float width);
    /// Clamped to [−24, 24] dB.
    void setLevel(float db);
    /// Clamped to [0, 1].
    void setMix(float mix);
    /// Default Off.  Clears the curve's and the dry path's anti-aliasing
    /// state (the latency changes; not click-free).
    void setAntialiasing(Antialiasing mode);
    Antialiasing getAntialiasing() const { return shaper_.getAntialiasing(); }

    float latencySamples() const { return shaper_.latencySamples(); }

    /// Current operating-point shift o (units of u, 0–1).
    float getBloomShift() const { return bloomShift_; }
    /// Current sag gain, dB (≤ 0).
    float getSagDb() const { return -sagDb_ * sagEnv_; }
    /// The level compensation comp(d) in force (linear).
    float getCompensation() const { return comp_; }

    float process(float input);

private:
    // First-order TPT low-pass state: v = (x − s)·G, lp = v + s, s ← lp + v.
    struct OnePole
    {
        double G = 0.0;
        double s = 0.0;

        double lowpass(double x)
        {
            const double v = (x - s) * G;
            const double lp = v + s;
            s = lp + v + 1e-25; // denormal guard
            return lp;
        }
    };

    void updateTight();
    void updateTone();
    void updateCompensation();
    void updateStarve();
    float dryPath(float x);

    float sampleRate_ = 44100.0f;
    Mode mode_ = Mode::Overdrive;
    float driveDb_ = 12.0f;
    float drive_ = 1.0f;
    float bias_ = 0.0f;
    float levelDb_ = 0.0f;
    float ceilPos_ = 1.0f;   // a₊ at the current bias
    float clipPoint_ = 1.0f; // u where the positive side reaches a₊
    float tightHzRequested_ = 200.0f;
    float tightDb_ = 0.0f;
    float toneHzRequested_ = 1.0e9f; // above any 0.45·sr: the top
    float bloom_ = 0.0f;
    float bloomRecoverySec_ = 0.1f;
    float sagDb_ = 0.0f;
    float starve_ = 0.0f;
    float level_ = 1.0f;
    float mix_ = 1.0f;
    float comp_ = 1.0f;

    // Tight pair: pre y = x − k·lp(x); post solves it for x.
    OnePole tightPre_;
    OnePole tightPost_;
    double tightK_ = 0.0;        // 1 − g
    double tightPostScale_ = 1.0; // 1 / (1 − k·G)
    OnePole tone_;

    float bloomShift_ = 0.0f;
    float bloomAttack_ = 0.0f;   // one-pole coefficients 1 − e^(−1/(τ·sr))
    float bloomRelease_ = 0.0f;
    float sagEnv_ = 0.0f;
    float sagAttack_ = 0.0f;
    float sagRelease_ = 0.0f;

    Waveshaper shaper_;
    detail::DcBlocker dc_;

    // Dry path state: the previous input (Adaa, and at 2×) and its halfband.
    float dryPrev_ = 0.0f;
    detail::Halfband2x dryHalfband_;
};

} // namespace ideath
