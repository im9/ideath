#pragma once

#include <ideath/SVFilter.h>

namespace ideath {

/// Formant filter — 3 parallel bandpass filters morphing between 11 vowels,
/// with a formant shift.  Input is mono, output is mono.  The morph parameter
/// interpolates continuously across A(0)–E(1)–I(2)–O(3)–U(4)–ʊ(5)–ʌ(6)–æ(7)–
/// ɛ(8)–ɪ(9)–ɝ(10).
class FormantFilter
{
public:
    /// Number of vowels in the table; setMorph() spans [0, kMaxMorph].
    static constexpr int kNumVowels = 11;
    static constexpr float kMaxMorph = static_cast<float>(kNumVowels - 1);
    /// setShift() clamps to ±kMaxShiftSemitones.
    static constexpr float kMaxShiftSemitones = 12.0f;

    /// Usable without prepare(): vowel A at 44100 Hz.
    FormantFilter();

    void prepare(float sampleRate);
    void reset();

    /// Set morph position: 0=A, 1=E, 2=I, 3=O, 4=U, 5=ʊ (book), 6=ʌ (but),
    /// 7=æ (bat), 8=ɛ (bet), 9=ɪ (bit), 10=ɝ (bird).  Clamped to
    /// [0, kMaxMorph]; fractional values interpolate between adjacent vowels.
    void setMorph(float morph);

    /// Shift every formant by `semitones` (frequencies × 2^(s/12)),
    /// independent of the input's pitch.  Clamped to ±kMaxShiftSemitones;
    /// 0 (default) is bit-identical with no shift.  Shifted cutoffs are
    /// clamped to 0.45·sr by SVFilter.
    void setShift(float semitones);

    /// Set resonance/Q for all three formant bands (0–1, default 0.5).
    /// Higher values give a more pronounced vocal character.
    void setResonance(float resonance);

    /// Set dry/wet mix (0 = fully dry, 1 = fully wet).
    void setMix(float mix);

    float process(float input);

private:
    void updateFormants();

    float sampleRate_ = 44100.0f;
    float morph_      = 0.0f;   // 0–kMaxMorph
    float shift_      = 0.0f;   // semitones, ±kMaxShiftSemitones
    float shiftRatio_ = 1.0f;   // 2^(shift_/12)
    float resonance_  = 0.5f;   // 0–1
    float mix_        = 1.0f;   // 0–1

    // Per-band gain (interpolated from vowel table)
    float gain_[3] = { 1.0f, 1.0f, 1.0f };

    SVFilter band_[3];

    // Vowels 5–10 are Peterson & Barney (1952) adult male averages scaled by
    // their reported female/male formant ratio, so they sit in the same voice
    // range as A–U (×1.16 puts ɑ at 847 / 1264 / 2830 Hz; A is within 10 %).
    static constexpr float kPbFemaleScale = 1.16f;

    // Vowel formant table: [vowel][formant] = frequency in Hz
    static constexpr float kFreqs[kNumVowels][3] = {
        { 800.0f, 1150.0f, 2800.0f },  // A
        { 400.0f, 1600.0f, 2700.0f },  // E
        { 350.0f, 2300.0f, 3000.0f },  // I
        { 450.0f,  800.0f, 2830.0f },  // O
        { 325.0f,  700.0f, 2530.0f },  // U
        { 440.0f * kPbFemaleScale, 1020.0f * kPbFemaleScale, 2240.0f * kPbFemaleScale },  // ʊ book
        { 640.0f * kPbFemaleScale, 1190.0f * kPbFemaleScale, 2390.0f * kPbFemaleScale },  // ʌ but
        { 660.0f * kPbFemaleScale, 1720.0f * kPbFemaleScale, 2410.0f * kPbFemaleScale },  // æ bat
        { 530.0f * kPbFemaleScale, 1840.0f * kPbFemaleScale, 2480.0f * kPbFemaleScale },  // ɛ bet
        { 390.0f * kPbFemaleScale, 1990.0f * kPbFemaleScale, 2550.0f * kPbFemaleScale },  // ɪ bit
        { 490.0f * kPbFemaleScale, 1350.0f * kPbFemaleScale, 1690.0f * kPbFemaleScale },  // ɝ bird
    };

    // Relative gain per formant (higher formants are naturally quieter).
    // Vowels 5–10 use the per-formant mean of A–U (1, 0.52, 0.23), so the
    // balance between formants does not jump when the morph crosses U.
    static constexpr float kGains[kNumVowels][3] = {
        { 1.0f, 0.5f, 0.25f },  // A — open, strong F1
        { 1.0f, 0.7f, 0.3f  },  // E
        { 1.0f, 0.5f, 0.2f  },  // I — closed, weak upper
        { 1.0f, 0.5f, 0.2f  },  // O
        { 1.0f, 0.4f, 0.2f  },  // U — closed, weakest upper
        { 1.0f, 0.52f, 0.23f }, // ʊ
        { 1.0f, 0.52f, 0.23f }, // ʌ
        { 1.0f, 0.52f, 0.23f }, // æ
        { 1.0f, 0.52f, 0.23f }, // ɛ
        { 1.0f, 0.52f, 0.23f }, // ɪ
        { 1.0f, 0.52f, 0.23f }, // ɝ
    };
};

} // namespace ideath
