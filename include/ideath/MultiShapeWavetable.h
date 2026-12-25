#pragma once

#include <array>

namespace ideath {

/// Multi-shape band-limited wavetable oscillator (general-purpose synthesis).
///
/// Holds a fixed palette of 10 wave shapes (sine/square/saw/tri/pulse/superSaw/
/// metallic/spectral/formantA/formantO).  Each shape is pre-baked into a 2048-sample
/// table with 9 mipmap levels indexed by playback frequency, so a level's harmonics
/// stay below Nyquist for every frequency it plays, with the limits below.
///
/// Limits (alias energy relative to the in-band energy, 44.1 kHz):
///   - Linear interpolation leaves images: worst at and below 32 Hz (Pulse -45 dB,
///     Saw -50 dB, Square -52 dB), about 9 dB lower per octave up.
///   - Metallic is not band-limited: its six partials are not whole numbers of
///     cycles, so the loop has a step whose harmonics pass every level's limit:
///     -45 dB at 64 Hz, -34 dB at 440 Hz, -27 dB at 1.8 kHz, -11 dB at 8 kHz.
///     Kept, because it is part of the sound.
///   - Above 8192 Hz the last level goes on playing.  Its floor(sampleRate / 2 /
///     8192) harmonics fold once they pass Nyquist: from 11 kHz at 44.1 kHz (Saw
///     -6 dB, Pulse 0 dB), from 9.6 kHz at 96 kHz.
///   - Above 65.5 kHz sample rates the lowest level asks for more harmonics than a
///     2048-sample table holds; the excess changes the level of its upper ones.
///   - The level switches at 32·2^k Hz, so a glide or vibrato across such a
///     frequency steps from one table to the next, which can click (steps up
///     to 0.5-0.7 at 44.1 kHz for Saw, Square and Pulse, more for the formant
///     shapes).  The mipmap crossfade below removes it, at the price of a
///     darker top octave.
///
/// Use this when you want a "modern" wavetable engine (Plaits / Serum-class):
/// rich shape palette, anti-aliased, morph-friendly.  Use `Wavetable` instead when
/// you want raw 4-bit Game Boy stairsteps with no band-limiting — they are
/// intentionally separate primitives.
///
/// Shape morphing: `setShapePosition(p)` with `p in [0, shapeCount-1]` linearly
/// interpolates between adjacent shapes in enum order.  E.g. p=2.5 morphs Saw↔Triangle.
///
/// Two ways to read:
///   - `process()` advances the internal phase by `frequency / sampleRate`.
///   - `readAt(phase, phaseIncrement, shapePosition)` is stateless: the caller
///     owns the phase, so it can run backwards, be distorted (mirror, steps,
///     bends) or phase-modulated through zero.  The mipmap is chosen from
///     |phaseIncrement| — the phase advance per sample, whatever its sign —
///     so a reversed or through-zero read is band-limited exactly as a forward
///     read at the same speed.  `readAt(getPhase(), getFrequency() / sr,
///     getShapePosition())` right after `process()` returns the same value,
///     bit for bit (with the crossfade off, `process()` picks its level from
///     the frequency and `readAt` from increment × sr; the two could only
///     differ for a frequency whose increment rounds across a band edge
///     32·2^k Hz, which no frequency does at 44.1, 48 or 96 kHz — tested).
///
/// Mipmap crossfade (`setMipmapCrossfade(true)`, off by default): a read at
/// |inc|·sr = f inside the octave (b/2, b] of level k (b = its band limit)
/// blends level k and level k+1 by t = f/(b/2) − 1, so harmonics that level
/// k+1 drops fade out linearly across the octave instead of switching off at
/// b.  The spectrum is then a continuous function of the increment (no step
/// when a PM'd increment crosses a band edge every few samples) and gains no
/// alias: level k's harmonics stay below Nyquist for f ≤ b and level k+1
/// holds fewer.  A harmonic's weight falls to 0 by the time it reaches Nyquist
/// (weight ≤ 2·(1 − F/Nyquist) at its frequency F), so the top octave is
/// darker than with the switch.  Costs a second table read inside the
/// octave.  Off, every output is bit-identical with the switch (the
/// behaviour before the option existed).
///
/// Output ceiling ±1.05 for `process()` and `readAt()` alike: every table
/// (each shape at each level) is peak-normalised to 1, and linear
/// interpolation, the shape morph and the level crossfade are convex mixes
/// of table values, so |out| ≤ 1 up to float rounding; the contract keeps
/// 0.05 of headroom.
class MultiShapeWavetable
{
public:
    static constexpr int kTableSize = 2048;
    static constexpr int kMipmapLevels = 9;

    /// Enum order defines morph order — adjacent enum entries are adjacent on the
    /// morph slider.  Order is "tame → wild" so a position sweep crosses recognisable
    /// territory first (Sine → Square → Saw → Triangle → Pulse) before exotic shapes
    /// (SuperSaw → Metallic → Spectral → FormantA → FormantO).
    enum class Shape
    {
        Sine = 0,
        Square,
        Saw,
        Triangle,
        Pulse,
        SuperSaw,
        Metallic,
        Spectral,
        FormantA,
        FormantO,
        Count
    };

    MultiShapeWavetable() = default;

    /// Build (or look up cached) 10-shape × 9-mipmap table set for this sample rate.
    /// Table generation costs ≈ 90 ms at 44.1 kHz, ≈ 180 ms at 96 kHz (M2 Max);
    /// cached statically across all instances at the same `sampleRate`.
    /// Subsequent `process()` calls are real-time safe.
    void prepare(float sampleRate);
    void reset();

    /// Frequency in Hz, played clamped to [0, 0.5 × the sample rate].  The
    /// value set is kept across prepare() (NaN is ignored); `getFrequency()`
    /// is the clamped one.
    void setFrequency(float freqHz);

    /// Snap to a single shape (equivalent to setShapePosition((float)s)).
    void setShape(Shape s);

    /// Continuous morph position in `[0, shapeCount() - 1]`.  Fractional values
    /// crossfade linearly between adjacent shapes.  Clamped on entry.
    void setShapePosition(float pos);

    float process();

    /// Stateless read (const, no allocation, no lock: safe from any thread
    /// after `prepare()`).  `phase` is any real number, wrapped to [0, 1)
    /// (a non-finite phase reads at 0); `phaseIncrement` is the phase advance
    /// per sample (cycles/sample, either sign) and only chooses the mipmap,
    /// by |phaseIncrement|·sampleRate as `mipmapLevelFor`; `shapePosition`
    /// is clamped to [0, shapeCount() − 1] (NaN reads shape 0).  Honours
    /// `setMipmapCrossfade`.  Returns 0 before `prepare()`.
    float readAt(double phase, float phaseIncrement, float shapePosition) const;

    /// Opt-in crossfade between adjacent mipmap levels (see the class
    /// comment).  Applies to `process()` and `readAt()`.  Default off.
    void setMipmapCrossfade(bool on) { mipmapCrossfade_ = on; }
    bool getMipmapCrossfade() const { return mipmapCrossfade_; }

    float getPhase() const { return phase_; }
    float getFrequency() const { return freqHz_; }
    float getShapePosition() const { return shapePos_; }

    static constexpr int shapeCount() { return static_cast<int>(Shape::Count); }

    /// Mipmap level selection for a playback frequency (exposed for testing).
    /// Boundaries: [64, 128, 256, 512, 1024, 2048, 4096, 8192] Hz.
    static int mipmapLevelFor(float freqHz);

    /// Opaque shared-table storage type.  Public so the cpp's cache helpers
    /// can reference it; instances never construct one directly.
    struct TableSet;

private:
    static constexpr int kShapeCount = static_cast<int>(Shape::Count);

    /// Lazy-init shared cache keyed by sample rate.  Table sets are immutable after
    /// construction; multiple instances share the same const pointer.  Mutex-guarded
    /// at init time only; `process()` reads the pointer with no synchronisation.
    static const TableSet& getOrBuildTables(float sampleRate);

    void updateIncrement();

    /// Shared by process() and readAt(): phase already in [0, 1).
    /// `freqHz` (≥ 0) chooses the level(s).
    float readWrapped(double phase01, float freqHz, float shapePos) const;
    float readLevel(int level, int i0, int i1, float sf, float shapePos) const;

    float sampleRate_ = 44100.0f;
    float phase_ = 0.0f;
    float phaseInc_ = 0.0f;
    float setFreqHz_ = 0.0f; // as set, unclamped: prepare() re-derives the rest
    float freqHz_ = 0.0f;    // clamped to Nyquist
    float shapePos_ = 0.0f;
    bool mipmapCrossfade_ = false;
    const TableSet* tables_ = nullptr;
};

} // namespace ideath
