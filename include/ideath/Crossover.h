#pragma once

namespace ideath {

/// Linkwitz–Riley 4th-order crossover, 2 or 3 bands, built from TPT state
/// variable filter stages (Cytomic / Zavalishin), so the frequencies can
/// move every block — or every sample — without instability.
///
/// Each split at fc is two cascaded 2nd-order Butterworth sections
/// (k = 1/Q = √2): low = LP·LP, high = HP·HP.  With s normalised to fc,
/// LP² + HP² = (1 + s⁴)/(s² + √2·s + 1)² = (s² − √2·s + 1)/(s² + √2·s + 1),
/// a 2nd-order allpass: the bands sum to flat magnitude, each band is
/// −6.02 dB at fc (|LP|² = ½ there), and each slope tends to 24 dB/oct.
/// The bilinear transform (prewarped through tan(π·fc/sr)) maps that
/// rational identity to the digital filters unchanged, so the digital sum
/// is the digital allpass exactly, up to float rounding.
///
/// 3 bands at f₁ ≤ f₂: split x at f₁ into L₁ / H₁, split H₁ at f₂ into
/// mid / high, and pass L₁ through the allpass of the f₂ split (one SVF:
/// AP = x − 2k·BP), so low + mid + high = AP₂·(L₁ + H₁) = AP₂·AP₁·x —
/// flat again.  Seven SVF stages per sample (2 bands: three).
///
/// Frequencies are clamped to [20 Hz, 0.45·sr]; in the 3-band form the
/// upper one is raised to the lower one if set below it (equal frequencies
/// still sum flat).  Defaults 200 Hz / 2 kHz: bass and body below 200 Hz,
/// the voice fundamentals and first formants between, presence and air
/// above.
///
/// Output: the bands sum to the input's magnitude at every frequency.  A
/// single band overshoots (Butterworth² step response, plus the high-pass
/// impulse's leading spike), so the per-band paper bound is the impulse
/// response's L1 norm Σ|h| times max|x|.  Its maximum over split
/// frequencies 20 Hz … 0.45·sr (25 log steps per split) rises slightly
/// with the sample rate, toward the analog filters' norms; at 192 kHz,
/// which bounds 44.1–192 kHz:
///   3 bands: low 2.74, mid 4.15, high 3.64 (Σ of the three ≤ 6.84);
///   2 bands: low 2.25, high 2.96.
/// (48 kHz: mid 4.02, high 3.63, Σ 6.55.)
/// Program material stays near ±1 per band.
class Crossover
{
public:
    struct Bands
    {
        float low = 0.0f;
        float mid = 0.0f;  ///< 0 in the 2-band form
        float high = 0.0f;
    };

    static constexpr float kMinFrequency = 20.0f;

    Crossover();

    void prepare(float sampleRate);
    void reset();

    /// 2 or 3 (clamped).  Changing it resets the filter state.
    void setBandCount(int bands);
    int getBandCount() const { return bands_; }

    /// Low / mid split (the only split in the 2-band form).  Requested
    /// values are kept; [20 Hz, 0.45·sr] is applied to them, so a value cut
    /// at one sample rate comes back after prepare() at a higher one.
    void setLowFrequency(float hz);
    /// Mid / high split (3-band form only).
    void setHighFrequency(float hz);
    void setFrequencies(float lowHz, float highHz);

    /// The lower split frequency in effect (clamped).
    float getLowFrequency() const { return f1_; }
    /// The upper split frequency in effect: max(clamped value, low frequency).
    float getHighFrequency() const { return f2eff_; }

    Bands process(float x);

private:
    struct Coeffs
    {
        float a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
    };
    struct Stage
    {
        float s1 = 0.0f, s2 = 0.0f;
        // One TPT SVF step: returns low, writes band.
        float tick(const Coeffs& c, float x, float& band);
    };
    struct Split
    {
        Stage a, b, c;
        // LR4 low / high of x.
        void process(const Coeffs& c, float x, float& low, float& high);
        void reset() { a = b = c = Stage{}; }
    };

    static Coeffs coeffsFor(float hz, float sampleRate);
    void updateCoefficients();

    float sampleRate_ = 44100.0f;
    int bands_ = 3;
    float f1Requested_ = 200.0f;
    float f2Requested_ = 2000.0f;
    float f1_ = 200.0f;  // requested, clamped to the current sample rate
    float f2_ = 2000.0f;
    float f2eff_ = 2000.0f;
    Coeffs c1_, c2_;
    Split split1_, split2_;
    Stage allpass2_;
};

} // namespace ideath
