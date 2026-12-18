#pragma once

#include <array>
#include <complex>
#include <cstdint>
#include <vector>

namespace ideath {

namespace detail {
// Level L of WavetableBank holds harmonics 1..512/2^L in max(8·H_L, 64) samples.
constexpr int wavetableBankHarmonics(int level) { return 512 >> level; }
constexpr int wavetableBankSize(int level)
{
    return (8 * wavetableBankHarmonics(level) > 64) ? 8 * wavetableBankHarmonics(level) : 64;
}
constexpr int wavetableBankOffset(int level)
{
    int off = 0;
    for (int l = 0; l < level; ++l)
        off += wavetableBankSize(l);
    return off;
}
} // namespace detail

/// Band-limited bank of arbitrary single-cycle frames, read statelessly at a
/// caller-owned phase (for phase distortion, PM / through-zero, hard sync —
/// see `PolyBlep` for the sync reset), rebuilt in bounded steps while
/// it plays.
///
/// Frames: 1..maxFrames (≤ 64) single cycles, each given either as
///   (a) an arbitrary-length sample list (2..2048 samples, one period), split
///       into harmonics by a DFT (radix-2 FFT for a power-of-two length,
///       direct DFT otherwise), or
///   (b) harmonic amplitudes (and phases) for harmonics 1..512:
///       frame(φ) = Σ aₕ·sin(2πhφ + φₕ).
/// DC is removed.  Only harmonics 1..512 are kept (a sample frame's Nyquist
/// bin, length/2 for an even length, is dropped: its phase is ambiguous).
///
/// Mipmap: 10 levels, level L holds harmonics 1..H_L, H_L = 512 / 2^L
/// (512 … 1), in a table of N_L = max(8·H_L, 64) samples (4096 … 64) — 8×
/// oversampled, so a harmonic sits at ≤ 1/8 of its table's sample rate and
/// linear interpolation's images stay low (below).  A read at increment
/// |inc| (cycles/sample) needs H·|inc| ≤ 1/2; level L serves
/// |inc| ∈ (1/(4·H_L), 1/(2·H_L)] and is crossfaded toward level L+1 across
/// that octave by t = |inc|·4·H_L − 1 (always on: a phase-modulated
/// increment that crosses a level edge every few samples leaves no
/// spectral step).  Level 9 (the fundamental alone) fades to silence at
/// |inc| = 1/2, and above 1/2 the read is 0, so nothing is ever played at or
/// above Nyquist.  Below |inc| = 1/2048 (21.5 Hz at 44.1 kHz, 23.4 Hz at
/// 48 kHz) level 0 plays alone and content above harmonic 512 is missing.
/// Table values are pre-divided by sinc²(h/N_L), the droop of linear
/// interpolation at harmonic h, so every harmonic plays at its given
/// amplitude at any increment (the largest correction is 1/sinc²(1/8) =
/// 1.053, +0.45 dB).
///
/// Alias: interpolation images of harmonic h sit at harmonics q·N_L ± h with
/// relative amplitude sinc²(q ± h/N_L)/sinc²(h/N_L).  Measured on the
/// played output over the whole increment range (exactly periodic reads,
/// level crossfade included): a saw (1/h) aliases −47 dB below its harmonic
/// energy at worst (|inc| ≈ 1/32, 1.4 kHz at 44.1 kHz, where level 6's 8×
/// table is the shortest that still holds 8 harmonics), −64 dB at the
/// lowest increments and −69 dB at the top; a frame with all harmonics at
/// equal amplitude −38 dB at worst.  Tables are stored as 16-bit integers
/// with one float scale per frame and level (quantisation error ≤ ½ LSB =
/// 2⁻¹⁶ of the table's peak, −96.3 dB).
///
/// Output ceiling: |out| ≤ the largest built table.  Quantisation keeps
/// every stored value within its table's peak (|q| ≤ 32767, scale =
/// peak / 32767), and every blend — linear interpolation, frame position,
/// level crossfade, swap fade — is a convex mix, so the output never exceeds
/// the tables it mixes.  Harmonic frames: ≤ 1.053·Σ|aₕ| (the droop
/// pre-compensation times the in-phase sum).  Sample frames of peak P:
/// band-limiting overshoots — a ±P square reaches ≈ 1.21·P at level 0 (the
/// Gibbs overshoot 1.18, raised a little by the droop pre-compensation of
/// the top harmonics) and 4/π·P / sinc²(1/64) = 1.274·P at the levels
/// holding the fundamental alone.  The paper bound for any source is the
/// band-limiting kernel's L1 norm per level, max over φ of
/// Σₙ |(2/L)·Σₕ cos(2πh(φ − n/L)) / sinc²(h/N_L)| (2048-sample source,
/// φ sampled 16× finer than the source): 4.39 at level 0 (512 harmonics),
/// 3.27 at level 3 (64), 1.27 at level 9 (1) → ±4.39·P.
///
/// Memory (all allocated in the constructor; nothing after):
///   tables  2 banks × maxFrames × (8 320 samples × 2 B + 10 scales × 4 B)
///           = 33 360 B per frame of capacity (playing bank + rebuild bank)
///   build workspace 16 KiB FFT scratch + 4 KiB harmonic spectrum = 20 480 B
///   → 16 frames: 554 240 B (541 KiB); 64 frames: 2 155 520 B (2.06 MiB).
///   (30 banks of 16 frames: 16.6 MB.)  A process-wide 16 KiB twiddle table
///   is shared by every instance.
///
/// Rebuild while playing (one thread: the audio thread may do everything):
///   1. `beginBuild(frameCount)` — refused (false) while a swap crossfade
///      is running; restarts a build that has not finished.
///   2. `setFrameSamples` / `setFrameHarmonics` for each frame — copies the
///      input (≤ 8 KiB per frame) into the rebuild bank.  A frame left
///      unset is silent.  Accepted only between beginBuild and the first
///      buildStep.
///   3. `buildStep(budget)` once per block until it returns true.  Each call
///      does at most max(budget, kMaxChunkWork) work units (one unit ≈ one
///      FFT butterfly, DFT term or sample copied / quantised; see
///      `lastStepWork`).  A harmonic frame costs 37 824 units (a 16-frame
///      bank 605 184); sample frames add their analysis (a power-of-two
///      length L: 2L + ½L·log₂L + 512, otherwise L per harmonic kept, up to
///      min(512, (L − 1)/2) harmonics: 1.05 M units for a 2047-sample frame).
///      Units are not equal in time: measured 1.5 ns per unit for harmonic
///      frames, 2.1–2.7 ns for sample frames (Apple M2 Max), so a 32 768-unit
///      step takes ≈ 50–90 µs (worst measured call ≈ 100 µs); a 16-frame
///      bank of 2047-sample frames is 17.4 M units, 532 steps, ≈ 1.5 s at
///      one step per 128-sample block at 44.1 kHz.
///   4. On the step that finishes, the rebuilt bank becomes the playing one
///      and the previous bank fades out over the swap time, as set when the
///      swap starts (default 10 ms, linear: the two banks are usually close
///      in shape — a knob tweak — so their sum stays put, and a convex mix
///      never exceeds either bank).  A bank's first build fades in from
///      silence the same way (`reset()` skips the fade).
///      Until then the previous bank plays unchanged.
///   `advance()` once per sample (after that sample's reads) moves the
///   crossfade on.  `readAt` never allocates or locks, before, during or
///   after a build.
///
/// Thread safety: none internal.  Calls must not overlap (one thread, or
/// external synchronisation); several reads of the same sample may come from
/// different threads only while no other call runs.
class WavetableBank
{
public:
    static constexpr int kMaxFrames = 64;
    static constexpr int kMaxHarmonics = 512;
    static constexpr int kLevels = 10;
    static constexpr int kMaxSourceLength = 2048;
    /// Largest piece of work one buildStep may do regardless of budget
    /// (a level-0 pass over its 2048-point half-size FFT).
    static constexpr int kMaxChunkWork = 2048;
    static constexpr int kDefaultStepWork = 32768;

    /// Harmonic limit and table size of a level.
    static constexpr int levelHarmonics(int level) { return detail::wavetableBankHarmonics(level); }
    static constexpr int levelSize(int level) { return detail::wavetableBankSize(level); }
    static constexpr int kFrameSamples = detail::wavetableBankOffset(kLevels); // 8320
    static constexpr int kScratchSize = detail::wavetableBankSize(0) / 2;     // 2048 complex
    static constexpr long kWorkspaceBytes = 8L * (kScratchSize + kMaxHarmonics);

    /// Bytes this instance holds for a capacity of `maxFrames` (both banks
    /// + build workspace).
    static constexpr long memoryBytes(int maxFrames)
    {
        return 2L * maxFrames * (2L * kFrameSamples + 4L * kLevels) + kWorkspaceBytes;
    }

    explicit WavetableBank(int maxFrames = 16);

    /// Sample rate only sets the swap crossfade length.  Completes a
    /// running crossfade; keeps the tables and any build in progress.
    void prepare(float sampleRate);

    /// Completes a running swap crossfade (the newest bank plays alone).
    void reset();

    /// Swap crossfade time in seconds, clamped to [0, 1]; 0 swaps at once.
    /// Default 0.01.  Takes effect at the next swap: a fade already running
    /// keeps the length it started with.
    void setSwapTime(float seconds);

    // --- reading ----------------------------------------------------------

    /// Stateless read: value at `phase` (any real, wrapped to [0, 1); a
    /// non-finite phase reads at 0), mipmap from |phaseIncrement|
    /// (cycles/sample, either sign; NaN reads as 0), frames crossfaded
    /// linearly at `framePosition` ∈ [0, frameCount − 1] (clamped per bank;
    /// NaN reads frame 0).  0 while no bank has been built.
    float readAt(double phase, float phaseIncrement, float framePosition) const;

    /// Moves the swap crossfade on by one sample.  Call once per sample.
    void advance();

    int frameCount() const;   ///< Frames of the playing (newest) bank.
    int capacity() const { return maxFrames_; }
    bool isSwapping() const { return fadeGain_ < 1.0f; }

    // --- rebuilding ---------------------------------------------------------

    /// Starts a build of `frameCount` ∈ [1, capacity()] frames.  False (and
    /// nothing changes) while a swap crossfade runs or for a bad count.
    bool beginBuild(int frameCount);

    /// Frame `frame` from `length` samples of one period (2 ≤ length ≤
    /// kMaxSourceLength; non-finite samples read as 0).  False outside
    /// beginBuild…first buildStep, or for a bad frame index or length.
    bool setFrameSamples(int frame, const float* samples, int length);

    /// Frame `frame` from harmonic amplitudes (`amplitudes[i]` is harmonic
    /// i + 1, count ≤ kMaxHarmonics; extra entries ignored) and optional
    /// phases in radians (nullptr: all 0, sine phase).  Non-finite values
    /// read as 0.  Same acceptance rules as setFrameSamples.
    bool setFrameHarmonics(int frame, const float* amplitudes, const float* phases, int count);

    /// Does up to max(workBudget, kMaxChunkWork) units of the build (at least
    /// one chunk).  Returns true on the call that completes it (the swap
    /// starts there), false otherwise — also when no build is pending.
    bool buildStep(int workBudget = kDefaultStepWork);

    /// Runs the whole build now (unbounded; for setup off the audio thread).
    /// Returns true if a build was pending and has completed.
    bool buildAll();

    bool isBuilding() const { return buildState_ != BuildState::Idle; }
    int lastStepWork() const { return lastStepWork_; }

private:
    enum class Source : uint8_t { None, Harmonics, Samples };

    struct Bank
    {
        std::vector<int16_t> samples; // maxFrames × kFrameSamples
        std::vector<float> scales;    // maxFrames × kLevels
        int frameCount = 0;
    };

    enum class BuildState { Idle, Staging, Running };
    enum class Job { Spectrum, Fill, BitReverse, Butterflies, Peak, Quantize };

    float readBank(const Bank& bank, double phase01, int level, float t, float framePos) const;
    float readFrame(const Bank& bank, int frame, int level, double phase01) const;

    int nextChunkCost() const;
    int runChunk();          // one chunk of the build; returns its work units
    bool spectrumChunk();    // true when the frame's spectrum is complete
    void fillLevel();
    void quantizeLevel();
    void finishBuild();

    // The frame's source is parked in its level-0 slot of the rebuild bank.
    char* sourceBytes(int frame);

    int maxFrames_;
    float sampleRate_ = 44100.0f;
    float swapTime_ = 0.01f;
    int swapSamples_ = 441;

    std::array<Bank, 2> banks_;
    int front_ = 0;          // playing bank
    float fadeGain_ = 1.0f;  // weight of the front bank; < 1 while swapping
    int fadeCount_ = 0;
    int fadeLength_ = 0;     // samples of the running swap fade, taken at its start

    // Build state.
    BuildState buildState_ = BuildState::Idle;
    int buildFrames_ = 0;
    std::array<Source, kMaxFrames> sources_{};
    std::array<int, kMaxFrames> sourceLengths_{};
    int frame_ = 0;
    int level_ = 0;
    Job job_ = Job::Spectrum;
    int jobIndex_ = 0;      // butterfly stage, or harmonic / chunk index
    int spectrumCount_ = 0; // harmonics present in the staging spectrum
    float peak_ = 0.0f;
    int lastStepWork_ = 0;
    std::vector<std::complex<float>> scratch_;  // kScratchSize
    std::vector<std::complex<float>> spectrum_; // kMaxHarmonics (index h − 1)
};

} // namespace ideath
