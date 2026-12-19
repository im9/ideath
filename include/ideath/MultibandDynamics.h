#pragma once

#include <ideath/Crossover.h>

namespace ideath {

/// Upward + downward compression per band of a 3-band Linkwitz–Riley
/// Crossover (mono, or stereo-linked).
///
/// Per band:
/// 1. RMS detector: the mean square through a one-pole of time constant
///    kRmsWindow (10 ms) × time scale, read in dB (floored at −150 dB, the
///    mean-square floor 1e−15).  10 ms spans ten periods at 1 kHz and two
///    at 200 Hz (the default low split); its 2f ripple on a sine is
///    1/(2π·2f·τ) of the mean square — ±0.035 dB at 1 kHz.
/// 2. Static curve on that level L (dB):
///    - L > upper threshold T_u: gain −(L − T_u)·(1 − 1/R_down);
///    - floor < L < lower threshold T_l: boost toward T_l,
///      min((T_l − L)·(1 − 1/R_up), cap, L − floor);
///    - otherwise 0 dB.
///    The (L − floor) term withdraws the boost at 1 dB per dB as the level
///    falls to the floor (a 1:2 expansion back to unity), so the output
///    level stays continuous and monotonic in the input level, and nothing
///    at or below the floor is boosted: silence stays silent.
///    T_l is used as min(T_l, T_u), the floor as min(floor, T_l).
/// 3. Ballistics on the gain in dB: a one-pole that follows the curve's
///    gain with the attack time while the gain falls (more cut, less
///    boost) and the release time while it rises (less cut, more boost) —
///    both × time scale, then held at the setters' lower limits 0.1 ms /
///    1 ms.  A loud onset is cut, and a boost left from a quiet passage
///    withdrawn, on the attack time; a boost comes in on the release time.
///    From silence the 10 ms window passes −40 dB within a few samples of a
///    full-scale onset, so the boost range is crossed before the release
///    can raise the gain by more than ≈ 0.01 dB.  (Smoothing the level
///    instead would leave it climbing from the −150 dB floor through the
///    boost range for milliseconds and lift every onset after silence by
///    up to the cap.)  On a steady tone the window's ripple reaches the
///    gain through the curve's slope (≤ 1) and is smoothed further, so the
///    asymmetric one-pole biases the settled gain by at most that ripple
///    and the ratio holds (an asymmetric one-pole on x² instead would
///    settle above the true mean square).  Once within 1e−6 dB of its
///    target the gain snaps to it, so it never decays into denormals.
/// 4. Band output: band · (1 + depth·(g·o − 1)), g the smoothed gain, o the
///    band's output gain.  Depth 0 is the unprocessed band sum bit for bit.
///
/// Dry path: at depth < 1 the dry part is the crossover's own band sum,
/// AP₂·AP₁·x — the input's magnitude at every frequency, with the same
/// phase as the processed bands.  The processing adds no latency (0
/// samples, no lookahead), but an IIR crossover shifts phase, so the raw
/// input is not the aligned dry: x + AP₂·AP₁·x has a notch wherever the
/// allpass product passes an odd multiple of −180°.  For a single split
/// that is the split itself (AP₁(f₁) = −1); with three bands the second
/// allpass moves the two notches beside the splits (defaults: −180° at
/// 183 Hz, −540° at 2.19 kHz; −196° at 200 Hz).  Depth therefore blends
/// per band gains, and depth 0 returns the crossover sum exactly.
///
/// Defaults:
/// - Crossover 200 Hz / 2 kHz (Crossover's defaults).
/// - T_u −12 dBFS, 4:1: a full-scale sine reads −3 dBFS RMS, so downward
///   compression takes the top 9 dB of a full-scale tone; 4:1 is the
///   Compressor default.  Attack 10 ms / release 100 ms likewise.
/// - T_l −40 dBFS, 4:1 up, the mirror of the downward stage, 28 dB of
///   untouched range between the thresholds.
/// - Floor −90 dBFS: 16-bit TPDF-dithered silence is q/2 = 2⁻¹⁶ RMS =
///   −96.3 dBFS full band (quantisation q²/12 + dither q²/6), and any band
///   of it is at or below that; 6 dB above it the dither of a 16-bit
///   source is never boosted, even when one band carries most of its power
///   (2 kHz–24 kHz holds 92 % of white noise: −96.7 dBFS).
/// - Cap 21.43 dB: the largest boost the default curve gives — where the
///   upward leg meets the floor's 1:2 leg, (T_l − floor)·r / (1 + r) with
///   r = 1 − 1/R_up = 0.75, at L = −68.6 dBFS.  The default curve is
///   therefore uncapped (continuous, no plateau), and the cap holds the
///   largest boost there when the curve is widened: an infinite upward
///   ratio would otherwise allow 25 dB, a −120 dBFS floor 34 dB.
///
/// Output.  At unity gains the bands sum to the input's magnitude.  Each
/// band's factor lies in [0, max(1, 10^((cap + o)/20))]: steady tones come
/// out per the curve, but on a jump from a quiet passage the boost still in
/// force multiplies the onset until the attack withdraws it.  Paper bound
/// for |x| ≤ 1: (Σ band L1 norms ≤ 6.84 at 44.1–192 kHz, see Crossover) ×
/// max(1, 10^((cap + max o)/20)) — the 1 is the dry part at depth < 1 —
/// with the defaults (cap 21.43 dB, o = 0) ±81 (±77 at 48 kHz).  A
/// PeakLimiter after it is required, as for the library as a whole.
class MultibandDynamics
{
public:
    static constexpr int kBands = 3;
    enum Band
    {
        Low = 0,
        Mid = 1,
        High = 2,
    };

    static constexpr float kRmsWindow = 0.010f;     // s, × time scale
    static constexpr float kLevelFloorDb = -150.0f; // detector floor
    static constexpr float kDefaultUpperDb = -12.0f;
    static constexpr float kDefaultDownRatio = 4.0f;
    static constexpr float kDefaultLowerDb = -40.0f;
    static constexpr float kDefaultUpRatio = 4.0f;
    static constexpr float kDefaultFloorDb = -90.0f;
    /// (T_l − floor)·r / (1 + r), r = 1 − 1/R_up (see class comment).
    static constexpr float kDefaultCapDb =
        (kDefaultLowerDb - kDefaultFloorDb) * (1.0f - 1.0f / kDefaultUpRatio)
        / (2.0f - 1.0f / kDefaultUpRatio);
    static constexpr float kMaxCapDb = 60.0f;
    static constexpr float kMinTimeScale = 0.1f;
    static constexpr float kMaxTimeScale = 10.0f;

    MultibandDynamics();

    void prepare(float sampleRate);
    void reset();

    /// Crossover split frequencies (see Crossover; 20 Hz … 0.45·sr).
    void setCrossoverFrequencies(float lowHz, float highHz);

    // Per band (band index clamped to 0…2).
    /// [−120, 0] dBFS.
    void setUpperThreshold(int band, float dB);
    /// ≥ 1 (1 = no downward compression).
    void setDownwardRatio(int band, float ratio);
    /// [−120, 0] dBFS; used as min(lower, upper).
    void setLowerThreshold(int band, float dB);
    /// ≥ 1 (1 = no upward compression).
    void setUpwardRatio(int band, float ratio);
    /// Largest boost, [0, kMaxCapDb] dB.  60 dB = ×1000: far past any
    /// musical use, and keeps the gain finite in float for any curve.
    void setBoostCap(int band, float dB);
    /// [kLevelFloorDb, 0] dBFS; used as min(floor, lower threshold).
    void setFloor(int band, float dB);
    /// Seconds, [0.1 ms, 10 s] (attack) / [1 ms, 10 s] (release), as
    /// Compressor's lower limits; multiplied by the time scale, and the
    /// product held at the same lower limits (so a 0.1 ms attack is not
    /// shortened by a scale below 1).
    void setAttack(int band, float seconds);
    void setRelease(int band, float seconds);
    /// Band output gain (applied to the processed part), [−40, +40] dB as
    /// Compressor's makeup.
    void setOutputGain(int band, float dB);

    // Global.
    /// 0 (dry: the crossover sum) … 1 (fully processed).
    void setDepth(float depth);
    /// Multiplies the RMS window, attack and release: [0.1, 10].  The scaled
    /// attack / release stay ≥ 0.1 ms / 1 ms (see setAttack).
    void setTimeScale(float scale);

    float process(float input);
    /// Stereo-linked: one gain per band from the louder channel's mean
    /// square, applied to both.
    void process(float& left, float& right);

    /// Smoothed gain currently applied to a band (dB, before depth and
    /// output gain), for metering and tests.
    float getGainDb(int band) const;
    /// RMS level of a band (dB, the detector window's; no ballistics).
    float getLevelDb(int band) const;

    float latencySamples() const { return 0.0f; }

private:
    struct BandParams
    {
        float upperDb = kDefaultUpperDb;
        float downRatio = kDefaultDownRatio;
        float lowerDb = kDefaultLowerDb;
        float upRatio = kDefaultUpRatio;
        float capDb = kDefaultCapDb;
        float floorDb = kDefaultFloorDb;
        float attack = 0.010f;
        float release = 0.100f;
        float outputGainDb = 0.0f;
        // Derived.
        float downSlope = 0.75f;  // 1 − 1/R_down
        float upSlope = 0.75f;    // 1 − 1/R_up
        float lowerEff = kDefaultLowerDb;
        float floorEff = kDefaultFloorDb;
        float outputGain = 1.0f;
        float attackCoeff = 0.0f;
        float releaseCoeff = 0.0f;
    };
    struct BandState
    {
        float msL = 0.0f;
        float msR = 0.0f;
        float levelDb = kLevelFloorDb;
        float gainDb = 0.0f;
    };

    static int clampBand(int band);
    void updateDerived(BandParams& p) const;
    void updateTimeCoeffs();
    float staticGainDb(const BandParams& p, float levelDb) const;
    float bandFactor(int band, float meanSquare);

    float sampleRate_ = 44100.0f;
    float depth_ = 1.0f;
    float timeScale_ = 1.0f;
    float rmsCoeff_ = 0.0f;   // one-pole weight 1 − e^(−1/(τ·sr))
    BandParams params_[kBands];
    BandState state_[kBands];
    Crossover xoverL_;
    Crossover xoverR_;
};

} // namespace ideath
