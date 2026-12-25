#pragma once

#include <utility>

#include "SharedState.h"
#include <ideath/Oscillator.h>
#include <ideath/Wavetable.h>
#include <ideath/Noise.h>
#include <ideath/Envelope.h>
#include <ideath/SVFilter.h>
#include <ideath/BitCrusher.h>
#include <ideath/Saturation.h>
#include <ideath/DelayLine.h>
#include <ideath/TapeDelay.h>
#include <ideath/CombFilter.h>
#include <ideath/FormantFilter.h>
#include <ideath/AllpassFilter.h>
#include <ideath/LFO.h>
#include <ideath/FunctionGenerator.h>
#include <ideath/Portamento.h>
#include <ideath/FMSynth.h>
#include <ideath/Compressor.h>
#include <ideath/Reverb.h>
#include <ideath/HallReverb.h>
#include <ideath/ShimmerReverb.h>
#include <ideath/SpringReverb.h>
#include <ideath/Wavefolder.h>
#include <ideath/UnisonOscillator.h>
#include <ideath/FeedbackBuffer.h>
#include <ideath/KarplusStrong.h>
#include <ideath/ModalResonator.h>
#include <ideath/GranularProcessor.h>
#include <ideath/HarmonicOscillator.h>
#include <ideath/HarmonicWavetable.h>
#include <ideath/BowedString.h>
#include <ideath/LowPassGateVoice.h>
#include <ideath/MultiShapeWavetable.h>
#include <ideath/WavetableBank.h>
#include <ideath/PolyBlep.h>
#include <ideath/DXFMSynth.h>
#include <ideath/MatrixSynth.h>
#include <ideath/Chorus.h>
#include <ideath/Phaser.h>
#include <ideath/Waveshaper.h>
#include <ideath/Distortion.h>
#include <ideath/Crossover.h>
#include <ideath/MultibandDynamics.h>

namespace ideath { namespace repl {

class AudioEngine
{
public:
    void prepare(float sampleRate);

    /// Called from audio thread at top of each buffer.
    void applyPendingState(SharedState& shared);

    /// Process one sample. Called from audio callback.  Returns {L, R}.
    std::pair<float, float> process();

private:
    float sampleRate_ = 44100.0f;

    // Current params (audio thread local copy)
    VoiceParams params_;
    float pitch_ = 440.0f; // of the note or sequence step played, before modulation
    SharedState* shared_ = nullptr;
    unsigned eventsRun_ = 0; // of SharedState::eventCount
    void takeCommands();
    void applyParams(const VoiceParams& newParams);
    void runEvents(unsigned count);
    void runEvent(TrackEvent event, float pitch);
    void startSequence();
    void stopSequence();

    // `stop` fades the source and the loop out and clears the source; the
    // commands behind it wait for that.  The effects behind the source's gain
    // ring on.
    bool stopping_ = false;
    bool fadedOut() const;
    void finishStop();

    // The effects running at the last sample.  One that starts to is reset
    // first, so forgetting `shaping` empties those in front of the gain.
    struct Running
    {
        struct
        {
            bool filter = false, formant = false;
            bool comp = false, mbd = false, crush = false;
            bool sat = false, fold = false, shape = false, dist = false, xover = false;
        } shaping;
        bool chorus = false, phaser = false;
        bool delay = false, tapeDelay = false, comb = false, allpass = false, granular = false;
        ReverbType reverb = ReverbType::Off;
    } running_;

    // DSP primitives
    Oscillator osc_;
    Wavetable wt_;
    Noise noise_;
    AdsrEnvelope env_;
    SVFilter filter_;
    FormantFilter formant_;
    BitCrusher crush_;
    DelayLine delay_;
    TapeDelay tapeDelay_;
    CombFilter comb_;
    AllpassFilter allpass_;
    LFO lfo_;
    FunctionGenerator fg_;
    Portamento porta_;
    FMSynth fm_;
    Compressor comp_;
    Reverb reverb_;
    HallReverb hallReverb_;
    ShimmerReverb shimmerReverb_;
    SpringReverb springReverb_;
    void resetReverb();
    Wavefolder wavefolder_;
    Saturation::AntialiasedTanh satAa_;
    Waveshaper waveshaper_;
    Distortion distortion_;
    Crossover crossover_;
    MultibandDynamics mbd_;
    UnisonOscillator unison_;
    FeedbackBuffer looper_;
    KarplusStrong karplus_;
    ModalResonator modal_;
    GranularProcessor granular_;
    HarmonicOscillator harmonic_;
    BowedString bowed_;
    LowPassGateVoice ping_;
    MultiShapeWavetable multiwt_;
    HarmonicWavetable harmwt_;

    // WavetableBank source: 8 frames, rebuilt on the audio thread one
    // bounded buildStep per block.  Preset frames are computed in prepare()
    // (off the audio thread), so starting a build only copies them in.
    static constexpr int kBankFrames = 8;
    static constexpr int kBankHarmonics = WavetableBank::kMaxHarmonics;
    static constexpr int kBankDrawnLength = 2048;
    WavetableBank bank_{kBankFrames};
    float bankHarmAmps_[kBankFrames][kBankHarmonics] = {};
    float bankHarmPhases_[kBankHarmonics] = {};
    float bankDrawn_[kBankFrames][kBankDrawnLength] = {};
    bool bankBuildPending_ = false; // requested, not yet started
    void startBankBuild();       // retried each block while a swap runs

    // Table sources (multiwt, bank) are read with readAt on these phases
    // (cycles in [0, 1)): the table, the hard-sync master and the PM sine.
    double tablePhase_ = 0.0;
    double tableMaster_ = 0.0;
    double tablePmPhase_ = 0.0;
    PolyBlep tableBlep_;
    float processTableSource(float freq);
    float readTable(double phase, float increment) const;

    DXFMSynth dxfm_;
    // fm_ and dxfm_ take a new patch or note only while they are silent: a
    // sounding one fades out over 1 ms first.
    bool operatorSwitch_ = false;        // the fade-out runs
    bool operatorStop_ = false;          // … and ends in silence
    float operatorNoteFreq_ = -1.0f;     // … or in this note (−1: none)
    float operatorNoteVelocity_ = 1.0f;
    float operatorGain_ = 1.0f;
    bool gateOpen_ = false;              // between a note and its release
    bool operatorsActive() const;
    void resetOperators();
    void pushOperatorPatch();
    void triggerOperators(float freq, float velocity);
    void startOperators(float freq, float velocity);
    float operatorGain();

    MatrixSynth6 mfm_;
    float mfmPendingVelocity_ = -1.0f; // note start for mfm_ at the next sample (−1: none)
    Chorus chorus_;
    Phaser phaser_;

    DecayEnvelope pitchEnv_;
    Portamento gainSmoother_; // of the source, in front of the effects that ring on
    Portamento loopGain_;     // of the loop's mix: 1, or fading out at a `stop`
    bool loopSounds() const;
    // 1, or 0 from a `stop` until something plays again: a tape feedback or a
    // granular sound-on-sound that would hold its tail for ever lets it go.
    Portamento tailHold_;

    // Sequencer state (audio-thread local)
    SequencerState seq_;
    int seqStep_ = 0;
    int seqSampleCounter_ = 0;
    int seqSamplesPerStep_ = 0;
    int seqGateSamples_ = 0;
    bool seqGateOpen_ = false;
    bool seqSilenced_ = false; // a step's end, a rest: until something else sounds

    void closeStepGate();
    void advanceSequencer();
    /// Start the note of the current step.  The gain jumps to the step's
    /// velocity, or ramps to it.
    void triggerStep(bool jumpToGain);
    void triggerNote(float freq, float velocity);
    void releaseVoices();
    void pushKarplusParams(float freq);

    // This sample's modulator values (0 while the modulator is off).
    struct Modulation
    {
        float lfo = 0.0f; // bipolar
        float fg = 0.0f;  // unipolar
    };

    // The stages of process(), in signal order.
    Modulation processModulators();
    float modulatedPitch(const Modulation& mod);
    float processSource(float freq);
    float processFilters(float sample, const Modulation& mod);
    float processDynamics(float sample);
    float processDrive(float sample);
    float processCrossover(float sample);
    float processVoice(const Modulation& mod); // all of these
    float processModulationEffects(float sample);
    void processDelays(float& sample, float& side);
    std::pair<float, float> processReverb(float sample, float side);
};

}} // namespace ideath::repl
