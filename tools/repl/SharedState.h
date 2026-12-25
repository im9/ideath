#pragma once

#include <ideath/HarmonicOscillator.h>
#include <ideath/BowedString.h>
#include <ideath/LowPassGate.h>
#include <ideath/ModalResonator.h>
#include <ideath/MultiShapeWavetable.h>
#include <ideath/DXFMSynth.h>
#include <ideath/MatrixSynth.h>
#include <ideath/MultibandDynamics.h>
#include <array>
#include <atomic>
#include <cstdint>

namespace ideath { namespace repl {

static constexpr int kMaxSeqSteps = 64;

/// The REPL engine runs at a fixed rate (main.cpp opens the device at it).
inline constexpr float kReplSampleRate = 44100.0f;

enum class SourceType { Oscillator, Wavetable, Noise, FM, Unison, KarplusStrong, Modal, Harmonic, Bowed, Ping, MultiShape, HarmonicWt, Bank, DXFM, MatrixFM, None };
enum class OscWaveform { Saw, Square };
enum class WtShape { Square, Saw, Triangle, Sine };
enum class FilterType { Off, Lowpass, Highpass, Bandpass };
enum class LfoTarget { Off, Pitch, Filter, Volume };
enum class LfoWaveform { Sine, Triangle, Square, Saw, SampleAndHold };
enum class FgTarget { Off, Pitch, Filter, Volume };
enum class ReverbType { Off, Room, Hall, Shimmer, Spring };
enum class TapeStereo { Mono, Offset, PingPong };
enum class ShimmerMode { Feedback, Input };

struct VoiceParams
{
    // Source
    SourceType source = SourceType::None;
    OscWaveform oscWaveform = OscWaveform::Saw;
    WtShape wtShape = WtShape::Square;
    float frequency = 440.0f;

    // Envelope
    float attack = 0.01f;
    float decay = 0.1f;
    float sustain = 0.7f;
    float release = 0.3f;
    bool envelopeEnabled = false;

    // Filter
    FilterType filterType = FilterType::Off;
    float filterFreq = 1000.0f;
    float filterQ = 0.707f;

    // BitCrusher
    bool crushEnabled = false;
    int crushBits = 8;
    float crushRate = 22050.0f;

    // Saturation
    bool satEnabled = false;
    float satDrive = 1.0f;
    int satAntialias = 0; // 0 off (plain tanh), 1 Adaa, 2 Adaa2x

    // Delay
    bool delayEnabled = false;
    float delayTime = 0.3f;
    float delayFeedback = 0.3f;

    // TapeDelay
    bool tapeDelayEnabled = false;
    float tapeDelayTime = 0.35f;
    float tapeDelayFeedback = 0.45f;
    float tapeDelayWowDepth = 0.002f;
    float tapeDelayWowRate = 0.3f;
    float tapeDelayFlutterDepth = 0.0007f;
    float tapeDelayFlutterRate = 4.0f;
    float tapeDelayLowpass = 6000.0f;
    float tapeDelayHighpass = 80.0f;
    float tapeDelayDrive = 2.0f;
    bool tapeDelaySaturation = true;
    float tapeDelayDiffusion = 0.0f;
    TapeStereo tapeDelayStereo = TapeStereo::Mono;
    float tapeDelayOffset = 0.012f;

    // LFO
    LfoTarget lfoTarget = LfoTarget::Off;
    LfoWaveform lfoWaveform = LfoWaveform::Sine;
    float lfoRate = 5.0f;
    float lfoDepth = 0.0f;

    // Function generator (West Coast rise/fall envelope, see FunctionGenerator.h)
    // Pitch / filter depth is in cents (output is unipolar [0,1] * depth).
    // Volume depth is percent (sample *= 1 + fgVal * depth/100).
    FgTarget fgTarget = FgTarget::Off;
    bool fgCycle = false;
    float fgRise = 0.1f;
    float fgFall = 0.5f;
    float fgCurve = 0.0f;
    float fgDepth = 0.0f;

    // FM Synth
    int fmAlgorithm = 0;
    float fmRatios[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    float fmLevels[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    float fmFeedback[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

    // Compressor
    bool compEnabled = false;
    float compThreshold = -20.0f;
    float compRatio = 4.0f;
    float compAttack = 0.01f;
    float compRelease = 0.1f;
    float compMakeup = 0.0f;

    // Reverb
    ReverbType reverbType = ReverbType::Off;
    float reverbSize = 0.5f;
    float reverbDamp = 0.3f;
    float reverbMix = 0.3f;
    bool reverbFreeze = false;
    // Hall + Shimmer (shared tank) + Spring
    float reverbPreDelay = 0.03f;
    float reverbModDepth = 0.5f;
    float reverbModRate = 0.6f;
    // Shimmer-specific
    float reverbShimmer = 0.5f;
    ShimmerMode reverbShimmerMode = ShimmerMode::Feedback;
    float reverbVoicePitch[2] = { 12.0f, 19.0f };
    float reverbVoiceLevel[2] = { 1.0f, 0.0f };

    // Wavefolder
    bool foldEnabled = false;
    float foldDrive = 1.0f;
    float foldMix = 1.0f;
    int foldAntialias = 0; // 0 off (plain 1× fold), 1 Adaa, 2 Adaa2x

    // Waveshaper
    bool shapeEnabled = false;
    int shapeMode = 0;      // 0 HardClip, 1 Asymmetric
    float shapeDrive = 4.0f; // +12 dB: "shape hard" alone clips a −12 dBFS source
    float shapeBias = 0.0f;
    float shapeDeadZone = 0.0f;
    // 0 off, 1 Adaa, 2 Adaa2x.  Adaa by default: the REPL is the reference
    // engine and a hard clip is the worst aliaser in the chain (11–12 dB
    // less alias for half a sample of delay).
    int shapeAntialias = 1;

    // Distortion.  The fields start at the library defaults; "dist od" and
    // "dist fuzz" load the voiced presets (CommandParser.cpp).
    bool distEnabled = false;
    int distMode = 0;           // 0 Overdrive, 1 Fuzz
    float distDrive = 12.0f;    // dB
    float distBias = 0.0f;
    float distTightHz = 200.0f;
    float distTightDb = 0.0f;
    float distTone = 0.45f * kReplSampleRate; // the top: open
    float distBloom = 0.0f;
    float distBloomRecovery = 0.1f;
    float distSag = 0.0f;       // dB
    float distStarve = 0.0f;
    float distLevel = 0.0f;     // dB
    float distMix = 1.0f;
    int distAntialias = 1;      // Adaa, as shape

    // Crossover (band solo: audition one band of the split)
    bool xoverEnabled = false;
    int xoverBands = 3;
    int xoverSolo = 3;      // 0 low, 1 mid, 2 high, 3 sum (allpass)
    float xoverLow = 200.0f;
    float xoverHigh = 2000.0f;

    // MultibandDynamics (per band: 0 low, 1 mid, 2 high)
    bool mbdEnabled = false;
    float mbdDepth = 1.0f;
    float mbdTimeScale = 1.0f;
    float mbdXoverLow = 200.0f;
    float mbdXoverHigh = 2000.0f;
    float mbdUpper[3] = { -12.0f, -12.0f, -12.0f };
    float mbdDownRatio[3] = { 4.0f, 4.0f, 4.0f };
    float mbdLower[3] = { -40.0f, -40.0f, -40.0f };
    float mbdUpRatio[3] = { 4.0f, 4.0f, 4.0f };
    float mbdCap[3] = { ideath::MultibandDynamics::kDefaultCapDb, ideath::MultibandDynamics::kDefaultCapDb,
                        ideath::MultibandDynamics::kDefaultCapDb };
    float mbdFloor[3] = { -90.0f, -90.0f, -90.0f };
    float mbdAttack[3] = { 0.01f, 0.01f, 0.01f };
    float mbdRelease[3] = { 0.1f, 0.1f, 0.1f };
    float mbdGain[3] = { 0.0f, 0.0f, 0.0f };

    // FormantFilter (vowel morph + formant shift, after the filter)
    bool  formantEnabled   = false;
    float formantMorph     = 0.0f;  // 0–10: A E I O U ʊ ʌ æ ɛ ɪ ɝ
    float formantShift     = 0.0f;  // semitones, ±12
    float formantResonance = 0.5f;
    float formantMix       = 1.0f;

    // CombFilter
    bool combEnabled = false;
    float combDelay = 0.01f;
    float combFeedback = 0.8f;
    float combDamp = 0.3f;
    float combMix = 1.0f;

    // AllpassFilter (Schroeder diffusor)
    bool  allpassEnabled  = false;
    float allpassDelay    = 0.005f;
    float allpassFeedback = 0.6f;

    // Chorus (multi-voice bucket-brigade)
    bool  chorusEnabled  = false;
    int   chorusVoices   = 3;
    float chorusRate     = 0.5f;   // Hz
    float chorusDepth    = 3.0f;   // ms
    float chorusSpread   = 0.5f;
    float chorusFeedback = 0.0f;
    float chorusMix      = 0.5f;

    // Phaser (serial first-order allpass, LFO-swept)
    bool  phaserEnabled  = false;
    int   phaserStages   = 4;
    float phaserRate     = 0.5f;   // Hz
    float phaserDepth    = 0.5f;
    float phaserCenter   = 800.0f; // Hz
    float phaserFeedback = 0.0f;
    float phaserMix      = 0.5f;

    // Unison oscillator
    int unisonVoices = 5;
    float unisonDetune = 15.0f;

    // Karplus-Strong plucked string
    float ksDecay   = 1.0f;
    float ksDamping = 0.3f;
    float ksExciter = 1.0f;
    float ksTone    = 0.5f;   // exciter tone: 0 soft finger, 0.5 raw, 1 hard pick

    // ModalResonator (bell engine).  Fundamental tracks `frequency` like
    // every other source; partial count / decay / inharmonicity are exposed
    // as a single sweep via `modal` REPL command.  `strike()` is fired on
    // every note-on / sequencer step automatically.
    int   modalPartials      = 8;
    float modalDecay         = 0.7f;
    float modalInharmonicity = 0.0f;
    // Per-partial gain (Rings-style Position knob).  Default 1.0 → unity
    // per partial (matches pre-partial-gain behaviour bit-exactly).
    // Written from the REPL via `partialgain <idx> <value>`; pushed to
    // ModalResonator::setPartialGain at block-rate.
    std::array<float, ideath::ModalResonator::kMaxPartials> modalPartialGain
        = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f,
           1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};

    // HarmonicOscillator (Plaits-style additive engine).  Fundamental
    // tracks `frequency`; the three Plaits-style band levels and within-band
    // taper are exposed as a single sweep via the `harmonic` REPL command.
    // `partials` is a CPU knob (1..32) — the band amplitudes are written
    // to all 32 partial slots regardless.  Defaults: balanced 3-band mix,
    // flat within-band, 32 partials.
    int   harmonicPartials = ideath::HarmonicOscillator::kMaxPartials;
    float harmonicLow      = 1.0f;
    float harmonicMid      = 0.5f;
    float harmonicHigh     = 0.25f;
    float harmonicShape    = 0.0f;

    // BowedString (two-segment waveguide + bow table).
    // Fundamental tracks `frequency`; the bow is held on at `bowedVelocity`
    // whenever a note is active and released to 0 on note-off.  Pressure /
    // Position / Damping are the voice's three controls.
    float bowedPressure = 0.6f;
    float bowedPosition = 0.1f;
    float bowedDamping  = 0.2f;
    /// Bow velocity used while a note is active.  Pressure is relative to
    /// bow speed (BowedString's stick width scales with |v|), so the speed
    /// only sets the level; 0.3 leaves headroom under the master limiter.
    float bowedVelocity = 0.3f;

    // LowPassGateVoice (Buchla 292-style LPG + saw/square morph carrier).
    // `tone` is the carrier morph (0 = square, 1 = saw).
    // `damping` controls LPG fall time (80 ms → 600 ms).  `brightness`
    // controls peak LPG cutoff (50 Hz → 6 kHz).  The LPG envelope is
    // re-pinged on every note-on / sequencer step.
    float pingTone       = 1.0f;
    float pingDamping    = 0.3f;
    float pingBrightness = 0.7f;

    // MultiShapeWavetable (multi-shape band-limited wavetable
    // engine, distinct from chiptune-focused Wavetable).  `multiwtPosition`
    // is a continuous morph over the 10 shapes in enum order (0=Sine, 1=Square,
    // 2=Saw, 3=Triangle, 4=Pulse, 5=SuperSaw, 6=Metallic, 7=Spectral,
    // 8=FormantA, 9=FormantO).  Fractional values crossfade between adjacent
    // shapes; the REPL command accepts a shape name OR a float position.
    float multiwtPosition = 0.0f;
    bool  multiwtXfade = false;    // fractional crossfade between mipmap levels

    // HarmonicWavetable (128 tables, 1..128 harmonics at 1/h).  Morph 0-1:
    // 0 = sine, 1 = all 128 harmonics (saw-like).
    float harmwtMorph = 0.0f;

    // WavetableBank (8 frames, crossfaded by `bankPosition` 0-7).  Presets:
    // 0 = harmonic frames (sine-like → saw, alternating-sign series so the
    // wrap at phase 0 is continuous), 1 = drawn frames (2048 samples of a
    // phase-distorted sine, smooth → resonant).  Every `bank` command posts
    // a BankBuild event; the engine rebuilds on the audio thread in bounded
    // steps and the old bank keeps playing until the swap fade.
    int   bankPreset = 0;
    float bankPosition = 0.0f;

    // Table-source modulation (multiwt and bank, both read with readAt):
    // phase modulation by a sine at ratio × the note frequency, peak phase
    // deviation `tablePmIndex` radians (index > 1 at ratio 1 runs the read
    // through zero), and hard sync to a master at the note frequency with
    // the table at `tableSyncRatio` × it (0 = off), its resets corrected by
    // PolyBlep (step + slope).
    float tablePmIndex = 0.0f;
    float tablePmRatio = 1.0f;
    float tableSyncRatio = 0.0f;

    // DXFMSynth (DX7-style general-purpose FM, distinct from chiptune-focused
    // FMSynth).  32 algorithms, 6 ops, per-op ratio/level/feedback/detune.
    // The REPL exposes only the common-case knobs (algorithm, ratios, levels,
    // feedback); per-op envelope and LFO sensitivity stay at sensible defaults
    // until a deeper command is added.
    int   dxfmAlgorithm = 31;       // DX7 alg 32 (additive) as default
    float dxfmRatios[6] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    float dxfmLevels[6] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f }; // last op = single carrier
    float dxfmFeedback  = 0.0f;     // applied to the algorithm's feedback op

    // MatrixSynth6 (6 operators, routing as a modulation matrix, each
    // operator a Tone / Noise / Ring / Fold / Filter).  Operators are
    // numbered 1-6 in the commands, 0-5 here.  With every operator a Tone
    // at shape 0 it plays exactly what MatrixFM6 plays (edge amount × 4π =
    // radians), and a 4-operator patch (operators 5 and 6 at output 0,
    // unmodulated) exactly what MatrixFM plays.  Every field is pushed to
    // the primitive at block rate (matrix / outputs / levels / shape / fold
    // / resonance glide 10 ms inside it; a kind change on a sounding voice
    // waits for the next note); the base frequency is pushed every sample
    // so portamento, LFO and the pitch envelope (`penv`, a kick's pitch
    // drop) reach it.  Defaults are the primitive's own: operator 1 the
    // only carrier, every operator a sine, no modulation.
    static constexpr int kMfmOps = MatrixSynth6::kNumOperators;
    static_assert(kMfmOps == 6, "the defaults below list one value per operator");
    float mfmMod[kMfmOps][kMfmOps] = {};           // [src][dst] amount 0-1
    float mfmOut[kMfmOps]     = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    float mfmRatio[kMfmOps]   = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    float mfmDetune[kMfmOps]  = {};                // cents
    float mfmLevel[kMfmOps]   = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    float mfmAttack[kMfmOps]  = { 0.001f, 0.001f, 0.001f, 0.001f, 0.001f, 0.001f };
    float mfmDecay[kMfmOps]   = { 0.2f, 0.2f, 0.2f, 0.2f, 0.2f, 0.2f };
    float mfmSustain[kMfmOps] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    float mfmRelease[kMfmOps] = { 0.2f, 0.2f, 0.2f, 0.2f, 0.2f, 0.2f };
    float mfmVelSens[kMfmOps] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    MatrixKind mfmKind[kMfmOps] = { MatrixKind::Tone, MatrixKind::Tone, MatrixKind::Tone,
                                    MatrixKind::Tone, MatrixKind::Tone, MatrixKind::Tone };
    float mfmShape[kMfmOps]      = {};              // 0 sine … 1 square
    float mfmNoiseWidth[kMfmOps] = { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    float mfmFoldGain[kMfmOps]   = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    float mfmFoldBias[kMfmOps]   = {};
    MatrixFilterMode mfmFilterMode[kMfmOps] = {};  // Low
    float mfmFilterRes[kMfmOps]  = {};
    bool  mfmLoop[kMfmOps]       = {};
    float mfmPitchStart[kMfmOps] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f }; // 1 = off
    float mfmPitchFall[kMfmOps]  = { 0.05f, 0.05f, 0.05f, 0.05f, 0.05f, 0.05f };
    bool  mfmPhaseReset = true;
    bool  mfmOversample = false;
    float mfmGlide      = MatrixSynth6::kSmoothingSeconds; // live-change glide time
    bool  mfmRatioGlide = false;                             // ratio / detune glide in octaves
    float mfmFreqGlide  = 0.0f;                              // base frequency glide (0 = at once)

    // GranularProcessor (input-consuming, like delay)
    bool  granularEnabled = false;
    float granularRate = 40.0f;          // grains per second
    float granularSize = 0.08f;          // seconds per grain
    float granularPitchSpread = 0.0f;    // ±semitones
    float granularPitchOffset = 0.0f;    // bipolar centre, semitones
    float granularScatter = 0.5f;        // [0, 1]
    float granularMix = 0.5f;            // dry/wet
    bool  granularFreeze = false;
    float granularSos = 0.0f;            // 0 = overwrite, 1 = keep buffer
    bool  granularReverse = false;
    bool  granularKeepPhase = false;     // rate changes keep the spawn phase
    uint32_t granularSeed = 0x9E3779B9u;

    // Looper (FeedbackBuffer)
    float loopFeedback = 0.8f;
    float loopMix = 1.0f;

    // Pitch envelope (for kicks/percussion)
    bool pitchEnvEnabled = false;
    float pitchEnvAmount = 24.0f;  // semitones
    float pitchEnvDecay = 0.05f;   // seconds

    // Portamento
    float portaTime = 0.0f;

    // Master
    float volume = 0.5f;
};

struct SequencerState
{
    float frequencies[kMaxSeqSteps] = {}; // 0 = rest
    float velocities[kMaxSeqSteps] = {};  // 0.0-1.0 per step
    int numSteps = 0;
    float bpm = 120.0f;
    float gatePercent = 80.0f;            // 1-100
    bool running = false;
};

/// Hands the latest value from the command thread to the audio thread, lock-
/// and wait-free.  Of three copies the writer owns one, the reader another,
/// and the third changes hands: a value is never written while it is read.
template <class T>
class Mailbox
{
public:
    /// Command thread.  Replaces a value not taken yet.
    void publish(const T& value)
    {
        slots_[writing_] = value;
        writing_ = waiting_.exchange(writing_ | kNew, std::memory_order_acq_rel) & ~kNew;
    }

    /// Audio thread.  The value published since the last call, or nullptr;
    /// valid until the next call.
    const T* take()
    {
        if (!(waiting_.load(std::memory_order_relaxed) & kNew))
            return nullptr;
        reading_ = waiting_.exchange(reading_, std::memory_order_acq_rel) & ~kNew;
        return &slots_[reading_];
    }

private:
    static constexpr int kNew = 4;
    T slots_[3];
    int writing_ = 0;
    std::atomic<int> waiting_{1};
    int reading_ = 2;
};

/// What a command does once, as opposed to the settings it leaves behind.
enum class TrackEvent : uint8_t
{
    Source, ///< a source, or none, was selected
    NoteOn,
    NoteOff,
    Stop,
    SequenceStart,
    SequenceStop,
    BankBuild,
    // From here on: what a later `stop` does not undo.
    LoopRecord,
    LoopStop,
    LoopPlay,
    LoopOverdub,
    LoopOff
};

struct SharedState
{
    // `staging` and `seqStaging` belong to the command thread; the audio
    // thread gets copies.
    VoiceParams staging;
    SequencerState seqStaging;
    bool sourceSelected = false; // since `staging` was last published
    Mailbox<VoiceParams> params;
    Mailbox<SequencerState> sequence;

    // The events, in the order typed; the engine runs each of them once.
    // eventCount counts every event ever posted, the engine keeps its own
    // count of those it has run.  An event is posted after the settings
    // or sequence it goes with are published, except Stop.  Should a whole
    // queue's worth arrive within one audio block, the oldest are
    // overwritten.
    static constexpr unsigned kEventQueueSize = 1024; // power of two
    std::atomic<TrackEvent> events[kEventQueueSize] = {};
    std::atomic<float> pitches[kEventQueueSize] = {}; // typed when the event was posted
    std::atomic<unsigned> eventCount{0};

    TrackEvent event(unsigned i) const
    {
        return events[i % kEventQueueSize].load(std::memory_order_relaxed);
    }
    float pitch(unsigned i) const
    {
        return pitches[i % kEventQueueSize].load(std::memory_order_relaxed);
    }
};

}} // namespace ideath::repl
