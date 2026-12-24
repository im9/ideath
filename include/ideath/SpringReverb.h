#pragma once

#include "ReverbTank.h"
#include <array>
#include <utility>
#include <vector>

namespace ideath {

/// Spring reverb: pre-delay → onset chirp → four dispersive, weakly coupled
/// spring loops → left / right decorrelators.
///
/// Mono in, stereo out; same setters, ranges and meanings as HallReverb, and
/// the same level, so the two can be crossfaded.
///
/// Model.  A helical spring is dispersive: a wave takes longer the closer
/// its frequency is to the spring's transition frequency (3–5 kHz), so every
/// echo of a click is a chirp.  As in Välimäki, Parker & Abel ("Parametric
/// Spring Reverberation Effect", JAES 58, 2010) each spring is a delay loop
/// around a cascade of allpasses.  Three things differ from that model:
///  - The allpasses are second-order sections placed along the wanted
///    delay curve, one per 2π of phase (Abel & Smith, "Robust Design of Very
///    High-Order Allpass Dispersion Filters", DAFx 2006), so there are no
///    mirrored chirps above the transition frequency to filter away, and the
///    whole band passes: the level equals HallReverb's for any broadband
///    input, not only for one spectrum.
///  - A 64-section cascade before the loops gives every arrival, the first
///    included, a chirp of ≈ 60 ms (delay at 3.9 kHz minus delay at 500 Hz).
///  - Loss is proportional to the time spent, inside the allpasses too
///    (their unit delays are scaled by ρ = 10^(−3 / (sr·T60))), so the
///    transition region, which spends longest in each pass, decays with the
///    same T60 as the rest and does not ring on as a whistle.
///
/// Springs: loop times 55–78 ms, pickup halfway round (first arrival ≈ 28 ms
/// after the pre-delay), coupled by a rotation of 10° per pass with the
/// sign of the reflections negative — every loop eigenvalue is −e^(±i·10°),
/// so the network has no mode at DC.  The input is high-passed (two
/// first-order stages at 20 Hz) as in ReverbTank.
///
/// Size range: spring tanks are specified with decays of 1.2–4 s
/// (Accutronics), i.e. size ≈ 0.2–0.5.  The full range of HallReverb is
/// available all the same, with an exact T60; what changes with size is how
/// much of the sound is separate chirps.  They overlap into a dense tail
/// after ≈ 0.4 s, by which time a hit has given off 1 − 10^(−2.4 s / T60) of
/// its energy: all of it at size 0, 76 % at size 0.5 (3.9 s), 17 % at size 1
/// (30 s).  Above size ≈ 0.6 the attack is a spring and the tail is a long,
/// dense wash no real spring has; a plugin that wants only the realistic
/// range can end its size control there.
///
/// Level: steady-state broadband RMS gain as HallReverb, 0 dB at size 0.5.
/// Held notes vary in level from semitone to semitone no more than
/// HallReverb's up to C7; from C#7 to D#8, the springs' transition region,
/// the standard deviation is up to 0.6 dB larger (1.2 against 0.6 dB at size
/// 0.5, damp 0).
///
/// Output ceiling: ±kMaxOutput (300) for a steady sine of amplitude 1 at any
/// setting (loop modulation still).  Derivation: the loop state is
/// x = (I − A·C·G)⁻¹·A·u with A (allpasses) and C (coupling) of norm ≤ 1
/// and G the per-pass gain, so ‖x‖ ≤ ‖u‖ / (1 − g).  ‖u‖ = b = 0.93 (the
/// input gain, see prepare()), g ≤ 10^(−3 · 0.055 s / 30 s) = 0.98742 for the
/// shortest loop at size 1 → 0.93 / 0.01258 = 73.9, and the pickup is a
/// unit-norm sum.  Each decorrelator stage puts out −g·x + (1 − g²)·Σ gᵏ·xₖ,
/// xₖ the input k + 1 passes ago, |g| = 0.5.  With a fixed delay that is an
/// allpass, but these delays never stop moving, not even at modDepth 0, and
/// the Doppler shift can turn the passes into line: ≤ g + (1 − g²)/(1 − g)
/// = 1 + 2g = 2 per stage, two stages → 73.9 · 4 = 296.
/// That is an estimate, not a strict bound: where a moving delay crosses a
/// half sample the interpolator changes its whole-sample part, and near
/// Nyquist the switch adds to the read.  Simulated alone at 20.5 kHz, one
/// stage reaches 2.6 and two 4.6.  The loops leave the room for it: their
/// strongest mode, from the transfer function at 44.1–192 kHz, has a gain of
/// 32.7, not 73.9 → 32.7 · 4.6 = 151.
/// Measured at 48 kHz, size 1, damp 0, modDepth 0: 52 on the strongest mode
/// (4858 Hz), 107 on one at 20.8 kHz; at modDepth 0.5 both stay under 10.
/// It needs a sine parked on one mode for tens of seconds; an arbitrary ±1
/// signal shaped against the impulse response could reach its L1 norm
/// (≈ 1300).
/// Place a PeakLimiter downstream.
class SpringReverb
{
public:
    static constexpr int kSprings = 4;
    /// Ceiling for a steady ±1 sine, derived above.
    static constexpr float kMaxOutput = 300.0f;
    static constexpr float kMaxPreDelay = 0.12f; // seconds
    /// Peak loop-delay excursion at modDepth = 1 (seconds), as HallReverb:
    /// the loops are as long as the tank's lines on average (67 vs 64 ms), so
    /// the same excursion bends a held note by the same amount.
    static constexpr float kMaxModSec = ReverbTank::kMaxModSec;

    /// Left / right decorrelator modulation rates (Hz), the range and the
    /// reasoning of ReverbTank: the slowest completes its cycle in 17.5 s.
    static constexpr float kDecorrModRateMinHz = 0.057f;
    static constexpr float kDecorrModRateMaxHz = 0.153f;
    /// All delays move toward their LFO's position in straight lines this
    /// many samples long.  A sine of A samples at ω joined like that is off
    /// by at most A·(ω·K)²/8 = 48 · (2π · 6.9 Hz · 32 / 48000)² / 8 = 0.005
    /// samples at the fastest line LFO; rounding stays below that (see Delays).
    static constexpr int kControlSamples = 32;

    SpringReverb();

    void prepare(float sampleRate);
    void reset();

    /// Size (0.0–1.0).  T60 = 0.5 s · 60^size (0.5 s → 30 s), HallReverb's map.
    void setSize(float size);

    /// Damping (0.0–1.0).  Extra absorption at 4 kHz rises linearly from 0 to
    /// 60 dB/s, as HallReverb.
    void setDamp(float damp);

    /// Pre-delay time in seconds (0.0–0.12).
    void setPreDelay(float seconds);

    /// Loop modulation depth (0.0–1.0 → 0–1 ms excursion).
    void setModDepth(float depth);

    /// Loop modulation rate in Hz (0.05–5).
    void setModRate(float rateHz);

    /// Dry/wet mix (0.0 = fully dry, 1.0 = fully wet).
    void setMix(float mix);

    /// Freeze: the loops become lossless, damping is mixed out and the input
    /// is muted, all gliding over ReverbTank::kFreezeRampSec (30 ms) in both
    /// directions, so pressing or releasing does not click.
    void setFreeze(bool freeze);

    /// Process one mono input sample.  Returns {left, right}.
    std::pair<float, float> process(float input);

    /// T60 (seconds) that setSize(size) asks for.
    static float sizeToT60(float size);

private:
    using Lanes = std::array<float, kSprings>;

    // `rows` rows of kSprings second-order allpass sections
    //   y = r²·x + a1·x[−1] + x[−2] − a1·y[−1] − r²·y[−2],
    // each unit delay scaled by ρ.  Every row reads the row above as it was
    // one step earlier, so all rows of a sample are independent; that costs
    // one step of plain delay per row, which the loops count as part of
    // their length.  Above 48 kHz the unit delay is `stretch` samples: the
    // response repeats above 24 kHz, where nothing is heard, and the poles
    // stay at their 48 kHz angles instead of crowding towards z = 1, where
    // float rounding is amplified (noise under a 1 kHz tone 9 dB lower at
    // 192 kHz, 38 dB at 1536 kHz).
    struct Cascade
    {
        int rows = 0;
        int stretch = 1;
        int frame = 0;             // history frame written by the next sample
        std::vector<float> a2;     // r², rows × kSprings
        std::vector<float> a1;     // −2·r·cos θ
        std::vector<float> b1;     // a1 · ρ^stretch
        float b2 = 1.0f;           // ρ^(2·stretch)
        std::vector<float> history; // (3·stretch + 1) frames × (rows + 1) × kSprings
        void prepare(int rowCount, int stretchFactor);
        void reset();
        void setLoss(float rho);
        int frames() const { return 3 * stretch + 1; }
        int width() const { return (rows + 1) * kSprings; }
        // The last computed row of outputs.
        const float* output() const
        {
            const int last = frame == 0 ? frames() - 1 : frame - 1;
            return history.data() + last * width() + rows * kSprings;
        }
    };

    // Rotating unit phasor (re = cos, im = sin of the phase).
    struct Phasor
    {
        float re = 1.0f;
        float im = 0.0f;
    };

    // Four delays, one per lane, in one interleaved ring buffer, each read
    // through a first-order allpass interpolator at a delay that ramps
    // linearly between control-rate knots.  A delay is base + delay: the
    // whole samples that never change are kept apart, because a float near
    // 15000 (a loop at 192 kHz) moves in steps of 0.001, as large as the
    // ramp's own step, and the rounding would be heard as sidebands.
    struct Delays
    {
        std::vector<float> buffer; // frames × kSprings
        int mask = 0;              // frames − 1
        int write = 0;
        std::array<int, kSprings> base{};
        Lanes delay{};             // ≥ 0.5, on top of base
        Lanes step{};
        Lanes apState{};
        void prepare(int minFrames);
        void reset();
        void rampTo(int lane, float target);
    };

    void updateGains();
    void updateModulation();

    float sampleRate_ = 44100.0f;
    float size_ = 0.7f;
    float damp_ = 0.3f;
    float modDepth_ = 0.5f;
    float modRate_ = 0.6f;
    float mix_ = 0.5f;
    bool freeze_ = false;
    float freezeAmount_ = 0.0f;
    float freezeStep_ = 0.0f;
    float rho_ = 1.0f; // gain per sample for the set T60
    float inputGain_ = 1.0f;

    std::vector<float> preDelay_;
    int preDelayMask_ = 0;
    int preDelayWrite_ = 0;
    int preDelaySamples_ = 0;
    float preDelaySec_ = 0.0f;

    ReverbTank::DcBlocker inputHp_;
    ReverbTank::DcBlocker inputHp2_;
    Cascade onset_; // lanes in series: one 64-section cascade
    Cascade loop_;  // one lane per spring

    Delays lines_;
    Lanes lineLength_{};           // samples: loop minus the cascade's own delay
    float lineCentre_ = 0.0f;      // lines_.delay at rest (lineLength_ − base)
    std::array<int, kSprings> tap_{}; // pickup, samples after the cascade
    Lanes loopSec_{};              // one pass at low frequency
    Lanes dampSec_{};              // one pass at the damping reference
    Lanes gain_{};                 // loss of the delay outside the sections
    // Damping low-pass per spring: ReverbTank's (2nd-order Butterworth, TPT).
    Lanes lpA1_{}, lpA2_{}, lpA3_{};
    Lanes lpS1_{}, lpS2_{};

    Phasor lfo1_, lfo2_, lfoStep1_, lfoStep2_;
    int controlCountdown_ = 0;

    // Lanes: left stage 1, right stage 1, left stage 2, right stage 2.
    Delays decorr_;
    Lanes decorrLength_{};
    Lanes decorrExcursion_{};
    Lanes decorrOut_{};
    std::array<Phasor, kSprings> decorrLfo_{};
    std::array<Phasor, kSprings> decorrStep_{};
};

} // namespace ideath
