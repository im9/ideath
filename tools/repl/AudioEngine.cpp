#include "AudioEngine.h"
#include <algorithm>
#include <cmath>
#include <iterator>

namespace ideath { namespace repl {

namespace {

// VoiceParams' antialias setting: 0 off, 1 Adaa, 2 Adaa2x.
Antialiasing toAntialiasing(int mode)
{
    return mode == 2 ? Antialiasing::Adaa2x : mode == 1 ? Antialiasing::Adaa : Antialiasing::Off;
}

LFO::Waveform toWaveform(LfoWaveform w)
{
    switch (w)
    {
        case LfoWaveform::Sine:          return LFO::Waveform::Sine;
        case LfoWaveform::Triangle:      return LFO::Waveform::Triangle;
        case LfoWaveform::Square:        return LFO::Waveform::Square;
        case LfoWaveform::Saw:           return LFO::Waveform::Saw;
        case LfoWaveform::SampleAndHold: return LFO::Waveform::SampleAndHold;
    }
    return LFO::Waveform::Sine;
}

// FMSynth and DXFMSynth are silent until their operators have an envelope,
// and the REPL has no per-operator one for them: every operator gets the same
// gate.  With the track envelope on it opens at once, so that envelope alone
// shapes the note.  Otherwise it has the decay, sustain and release `mfm`
// starts from and an attack of 5 ms: at 1 ms the onset adds a burst above a
// low note's own harmonics.
template <class Synth>
void setGateEnvelopes(Synth& synth, bool trackEnvelope)
{
    const VoiceParams defaults;
    for (int op = 0; op < Synth::kNumOperators; ++op)
    {
        synth.setAttack(op, trackEnvelope ? 0.0f : 0.005f);
        synth.setDecay(op, defaults.mfmDecay[0]);
        synth.setSustain(op, defaults.mfmSustain[0]);
        synth.setRelease(op, defaults.mfmRelease[0]);
    }
}

bool sameDxfmPatch(const VoiceParams& a, const VoiceParams& b)
{
    return a.dxfmAlgorithm == b.dxfmAlgorithm && a.dxfmFeedback == b.dxfmFeedback
        && std::equal(std::begin(a.dxfmRatios), std::end(a.dxfmRatios), b.dxfmRatios)
        && std::equal(std::begin(a.dxfmLevels), std::end(a.dxfmLevels), b.dxfmLevels);
}

// True on the sample an effect is switched on.  The caller resets the effect
// then, so nothing left over from the last time it ran is heard.
bool switchedOn(bool enabled, bool& wasEnabled)
{
    const bool on = enabled && !wasEnabled;
    wasEnabled = enabled;
    return on;
}

// Of the gain, -80 dB: the 5 ms fade of a `stop` gets there in 9.2 ms.
constexpr float kSilentGain = 1e-4f;

// Gain once round the tape loop after a `stop`, at most: feedback x drive of 1
// or more sustains itself, 0.8 takes 1.94 dB off each repeat, 60 dB in 31.
constexpr float kTapeTailGain = 0.8f;

// The parameters HallReverb, ShimmerReverb and SpringReverb share.
template <class Reverb>
void pushTankReverbParams(Reverb& reverb, const VoiceParams& p)
{
    reverb.setSize(p.reverbSize);
    reverb.setDamp(p.reverbDamp);
    reverb.setPreDelay(p.reverbPreDelay);
    reverb.setModDepth(p.reverbModDepth);
    reverb.setModRate(p.reverbModRate);
    reverb.setMix(p.reverbMix);
    reverb.setFreeze(p.reverbFreeze);
}

} // namespace

void AudioEngine::prepare(float sampleRate)
{
    sampleRate_ = sampleRate;
    osc_.prepare(sampleRate);
    wt_.prepare(sampleRate);
    env_.prepare(sampleRate);
    filter_.prepare(sampleRate);
    formant_.prepare(sampleRate);
    crush_.prepare(sampleRate);
    delay_.prepare(sampleRate, 2.0f); // max 2 seconds delay
    tapeDelay_.prepare(sampleRate, 2.0f);
    comb_.prepare(sampleRate, 0.1f);
    allpass_.prepare(sampleRate, 0.1f);
    lfo_.prepare(sampleRate);
    fg_.prepare(sampleRate);
    porta_.prepare(sampleRate);
    fm_.prepare(sampleRate);
    comp_.prepare(sampleRate);
    reverb_.prepare(sampleRate);
    hallReverb_.prepare(sampleRate);
    shimmerReverb_.prepare(sampleRate);
    springReverb_.prepare(sampleRate);
    wavefolder_.prepare(sampleRate);
    waveshaper_.prepare(sampleRate);
    distortion_.prepare(sampleRate);
    crossover_.prepare(sampleRate);
    mbd_.prepare(sampleRate);
    satAa_.prepare(sampleRate);
    unison_.prepare(sampleRate);
    looper_.prepare(sampleRate, 30.0f); // max 30 seconds loop
    karplus_.prepare(sampleRate);
    modal_.prepare(sampleRate);
    harmonic_.prepare(sampleRate);
    bowed_.prepare(sampleRate);
    ping_.prepare(sampleRate);
    multiwt_.prepare(sampleRate);
    harmwt_.prepare(sampleRate);

    // WavetableBank presets, computed here (off the audio thread) so a
    // rebuild on the audio thread only copies them in.
    //  Harmonic frames: aₕ = 0.5 / h^e with e from 4 (≈ sine) to 1 (saw),
    //  alternating sign (phase π on even harmonics): Σ (−1)^(h+1) sin(hθ)/h
    //  = θ/2 on (−π, π), so the saw's jump sits at phase 0.5 and the wrap
    //  at phase 0 is continuous (a hard-sync reset to 0 lands on a smooth
    //  part of the table).  Peak ≈ 0.5 × 1.852 (the saw's Gibbs peak) = 0.93.
    //  Drawn frames: a phase-distorted sine, the first half-cycle squeezed
    //  into the first d of the period (d 0.5 → 0.05: sine → sharp ramp),
    //  0 at phase 0, peak 0.9.
    for (int h = 1; h <= kBankHarmonics; ++h)
        bankHarmPhases_[h - 1] = (h % 2 == 0) ? 3.14159265f : 0.0f;
    for (int f = 0; f < kBankFrames; ++f)
    {
        const double e = 4.0 - 3.0 * f / (kBankFrames - 1);
        for (int h = 1; h <= kBankHarmonics; ++h)
            bankHarmAmps_[f][h - 1] = static_cast<float>(0.5 / std::pow(h, e));

        const double d = 0.5 - 0.45 * f / (kBankFrames - 1);
        for (int i = 0; i < kBankDrawnLength; ++i)
        {
            const double x = static_cast<double>(i) / kBankDrawnLength;
            const double w = x < d ? x / (2.0 * d) : 0.5 + (x - d) / (2.0 * (1.0 - d));
            bankDrawn_[f][i] = static_cast<float>(0.9 * std::sin(2.0 * 3.14159265358979 * w));
        }
    }
    bank_.prepare(sampleRate);
    bankBuildPending_ = false;
    startBankBuild();
    bank_.buildAll();
    bank_.reset(); // no fade-in from silence for the initial bank
    tablePhase_ = tableMaster_ = tablePmPhase_ = 0.0;
    tableBlep_.prepare(sampleRate);
    dxfm_.prepare(sampleRate);
    mfm_.prepare(sampleRate);
    chorus_.prepare(sampleRate);
    phaser_.prepare(sampleRate);
    // 2-second ring buffer matches DelayLine / TapeDelay headroom; gives
    // up to 2 s of recall material at positionScatter=1.0.
    granular_.prepare(sampleRate, static_cast<int>(2.0f * sampleRate));
    pitchEnv_.prepare(sampleRate);
    gainSmoother_.prepare(sampleRate);
    gainSmoother_.setTime(0.005f); // 5ms fade
    gainSmoother_.setValue(0.0f);
    gainSmoother_.setTarget(0.0f);
    loopGain_.prepare(sampleRate);
    loopGain_.setTime(0.005f);
    loopGain_.setValue(1.0f);
    tailHold_.prepare(sampleRate);
    tailHold_.setTime(0.005f);
    tailHold_.setValue(1.0f);

    seq_ = {};
    seqStep_ = 0;
    seqSampleCounter_ = 0;
    seqSamplesPerStep_ = 0;
    seqGateSamples_ = 0;
    seqGateOpen_ = false;
}

void AudioEngine::applyPendingState(SharedState& shared)
{
    shared_ = &shared;
    if (!stopping_)
        takeCommands();

    // WavetableBank: a `bank` command requests a build, which starts
    // here (retried every block while a previous swap still fades) and
    // runs one bounded step per block, so the old bank plays until the new
    // one is complete and then crossfades into it.
    if (bankBuildPending_ && !bank_.isSwapping())
    {
        bankBuildPending_ = false;
        startBankBuild();
    }
    bank_.buildStep();
}

// Takes over the settings and runs the events posted since the last time; up
// to the last `stop` only, if there is one and something still sounds.
void AudioEngine::takeCommands()
{
    // Counted before the settings are looked at: an event found here never
    // runs ahead of the settings published before it.
    const unsigned count = shared_->eventCount.load(std::memory_order_acquire);
    if (count - eventsRun_ > SharedState::kEventQueueSize)
        eventsRun_ = count - SharedState::kEventQueueSize;

    for (unsigned i = count; i != eventsRun_; --i)
    {
        if (shared_->event(i - 1) != TrackEvent::Stop) continue;
        // Before a stop only what outlasts it counts.
        for (; eventsRun_ != i; ++eventsRun_)
        {
            const TrackEvent event = shared_->event(eventsRun_);
            if (event >= TrackEvent::LoopRecord) runEvent(event, 0.0f);
        }
        seq_.running = false;
        seqGateOpen_ = false;
        releaseVoices();
        gainSmoother_.setTarget(0.0f);
        loopGain_.setTarget(0.0f);
        tailHold_.setTarget(0.0f);
        stopping_ = true;
        if (!fadedOut())
            return; // process() goes on from here
        finishStop();
        break;
    }

    if (const VoiceParams* published = shared_->params.take())
        applyParams(*published);
    runEvents(count);
}

bool AudioEngine::loopSounds() const
{
    const auto mode = looper_.getMode();
    return mode == FeedbackBuffer::Mode::Playing || mode == FeedbackBuffer::Mode::Overdub;
}

bool AudioEngine::fadedOut() const
{
    return gainSmoother_.getValue() < kSilentGain
        && (!loopSounds() || loopGain_.getValue() < kSilentGain);
}

// The old source has faded out: clear all that is left of it.
void AudioEngine::finishStop()
{
    stopping_ = false;
    gainSmoother_.setValue(0.0f);
    params_.source = SourceType::None;
    running_.shaping = {};
    looper_.stop();
    loopGain_.setValue(1.0f);
    // On the level they run on: the tails are heard through them.
    if (params_.lfoTarget != LfoTarget::Volume) lfo_.reset();
    if (params_.fgTarget != FgTarget::Volume) fg_.reset();
    env_.reset();
    pitchEnv_.reset();
    resetOperators();
    mfm_.reset();
    karplus_.reset();
    modal_.reset();
    bowed_.reset();
    ping_.reset();
}

void AudioEngine::applyParams(const VoiceParams& newParams)
{
    // Wavetable: only rebuild when shape actually changes
    if (newParams.source == SourceType::Wavetable &&
        (newParams.wtShape != params_.wtShape || params_.source != SourceType::Wavetable))
    {
        switch (newParams.wtShape)
        {
            case WtShape::Square:   wt_ = Wavetable::squareTable(); break;
            case WtShape::Saw:      wt_ = Wavetable::sawTable(); break;
            case WtShape::Triangle: wt_ = Wavetable::triangleTable(); break;
            case WtShape::Sine:     wt_ = Wavetable::sineTable(); break;
        }
        wt_.prepare(sampleRate_);
    }

    const bool sourceChanged = newParams.source != params_.source;
    const bool envelopeTurnedOff = params_.envelopeEnabled && !newParams.envelopeEnabled;
    const bool dxfmPatchChanged = !sameDxfmPatch(newParams, params_);
    params_ = newParams;

    if (envelopeTurnedOff && seqSilenced_)
    {
        // The envelope alone kept the source silent, or was fading it out:
        // the gain goes on from its level.  Sounding operators do so
        // themselves, below.
        if (sourceChanged || !operatorsActive())
            gainSmoother_.setValue(gainSmoother_.getValue() * env_.getValue());
        gainSmoother_.setTarget(0.0f);
    }

    // fm / dxfm.  The `fm` patch is taken at the next note, the `dxfm`
    // one at once.
    if (sourceChanged)
    {
        resetOperators();
    }
    else if (envelopeTurnedOff && !gateOpen_ && operatorsActive())
    {
        // The envelope was fading a released note: go on from its level
        // to silence.
        operatorGain_ = env_.getValue();
        operatorSwitch_ = true;
        operatorStop_ = true;
    }
    else if (dxfmPatchChanged && dxfm_.isActive())
    {
        operatorSwitch_ = true;
    }

    // Function generator: sync rise/fall/curve every block (setters are
    // modulation-safe).  setCycle drives the run-switch — setCycle(true)
    // from Idle auto-starts the cycle; setCycle(false) lets the current
    // segment complete before going idle.
    fg_.setRise(params_.fgRise);
    fg_.setFall(params_.fgFall);
    fg_.setCurve(params_.fgCurve);
    fg_.setCycle(params_.fgTarget != FgTarget::Off && params_.fgCycle);

    // Modal resonator: count / decay / inharmonicity are non-modulated
    // and live-tweakable, so they're applied at block boundary.
    // Fundamental tracks `freq` per-sample (in process()) because it's
    // a modulatable pitch parameter.  setPartialDecay short-circuits when
    // the value hasn't moved, so calling it for every partial each block
    // is essentially free after the first call.
    modal_.setPartialCount(params_.modalPartials);
    modal_.setInharmonicity(params_.modalInharmonicity);
    for (int i = 0; i < ideath::ModalResonator::kMaxPartials; ++i)
    {
        modal_.setPartialDecay(i, params_.modalDecay);
        modal_.setPartialGain(i, params_.modalPartialGain[i]);
    }

    // HarmonicOscillator: bands + partial count are block-rate.  The
    // fundamental is pitch-modulated and so pushed per-sample below.
    // setBands writes all 32 partial amplitudes; setPartialCount caps
    // how many are summed in process() (CPU knob).
    harmonic_.setBands(params_.harmonicLow,
                       params_.harmonicMid,
                       params_.harmonicHigh,
                       params_.harmonicShape);
    harmonic_.setPartialCount(params_.harmonicPartials);

    // BowedString: pressure / position / damping are block-rate (no
    // per-sample modulation of them in the REPL).  Bow velocity is
    // driven by the note gate in the note-event handlers below.
    bowed_.setPressure(params_.bowedPressure);
    bowed_.setPosition(params_.bowedPosition);
    bowed_.setDamping(params_.bowedDamping);

    // LowPassGateVoice: tone / damping / brightness are
    // block-rate.  Frequency / ping() are handled in process() / the
    // note-event handlers below.
    ping_.setTone(params_.pingTone);
    ping_.setDamping(params_.pingDamping);
    ping_.setBrightness(params_.pingBrightness);

    // MultiShapeWavetable: morph position is block-rate (could go
    // per-sample under modulation, but the REPL keeps it as a static
    // selection per command).
    multiwt_.setShapePosition(params_.multiwtPosition);
    multiwt_.setMipmapCrossfade(params_.multiwtXfade);

    // HarmonicWavetable: morph position is block-rate.
    harmwt_.setMorphPosition(params_.harmwtMorph);

    // MatrixSynth: all block-rate.  Matrix entries, outputs, levels and
    // the kind parameters glide inside the primitive (and return early
    // when unchanged), so pushing all of them on every parameter update
    // is click-free; a kind change on a sounding voice waits for the
    // next note.  Glide settings first: the values pushed below glide
    // with them.
    mfm_.setGlideTime(params_.mfmGlide);
    mfm_.setRatioGlide(params_.mfmRatioGlide);
    mfm_.setFrequencyGlideTime(params_.mfmFreqGlide);
    for (int op = 0; op < MatrixSynth6::kNumOperators; ++op)
    {
        for (int dst = 0; dst < MatrixSynth6::kNumOperators; ++dst)
            mfm_.setModulation(op, dst, params_.mfmMod[op][dst]);
        mfm_.setOutput(op, params_.mfmOut[op]);
        mfm_.setRatio(op, params_.mfmRatio[op]);
        mfm_.setDetune(op, params_.mfmDetune[op]);
        mfm_.setLevel(op, params_.mfmLevel[op]);
        mfm_.setAttack(op, params_.mfmAttack[op]);
        mfm_.setDecay(op, params_.mfmDecay[op]);
        mfm_.setSustain(op, params_.mfmSustain[op]);
        mfm_.setRelease(op, params_.mfmRelease[op]);
        mfm_.setVelocitySensitivity(op, params_.mfmVelSens[op]);
        // On every parameter update: the latest call decides
        // (re-sending the kind in effect cancels a change still
        // waiting for the next note).
        mfm_.setKind(op, params_.mfmKind[op]);
        mfm_.setShape(op, params_.mfmShape[op]);
        mfm_.setNoiseWidth(op, params_.mfmNoiseWidth[op]);
        mfm_.setFoldGain(op, params_.mfmFoldGain[op]);
        mfm_.setFoldBias(op, params_.mfmFoldBias[op]);
        if (mfm_.getFilterMode(op) != params_.mfmFilterMode[op])
            mfm_.setFilterMode(op, params_.mfmFilterMode[op]);
        mfm_.setFilterResonance(op, params_.mfmFilterRes[op]);
        mfm_.setLoop(op, params_.mfmLoop[op]);
        mfm_.setPitchStart(op, params_.mfmPitchStart[op]);
        mfm_.setPitchFall(op, params_.mfmPitchFall[op]);
    }
    mfm_.setPhaseReset(params_.mfmPhaseReset);
    mfm_.setOversampling(params_.mfmOversample);
}

void AudioEngine::runEvents(unsigned count)
{
    // The settings and the sequence are those after the last command, so
    // several note-ons in one block are the same note, and several sequences
    // the same one: only the last of each counts.
    unsigned lastNoteOn = count;
    unsigned lastStart = count;
    for (unsigned i = eventsRun_; i != count; ++i)
    {
        if (shared_->event(i) == TrackEvent::NoteOn) lastNoteOn = i;
        if (shared_->event(i) == TrackEvent::SequenceStart) lastStart = i;
    }

    for (; eventsRun_ != count; ++eventsRun_)
    {
        const TrackEvent event = shared_->event(eventsRun_);
        if (event == TrackEvent::NoteOn && eventsRun_ != lastNoteOn) continue;
        if (event == TrackEvent::SequenceStart && eventsRun_ != lastStart) continue;
        runEvent(event, shared_->pitch(eventsRun_));
    }
}

void AudioEngine::runEvent(TrackEvent event, float pitch)
{
    const bool plays = event == TrackEvent::Source || event == TrackEvent::NoteOn
                    || event == TrackEvent::SequenceStart;
    if ((plays && params_.source != SourceType::None)
        || event == TrackEvent::LoopPlay || event == TrackEvent::LoopOverdub)
        tailHold_.setTarget(1.0f);

    switch (event)
    {
        case TrackEvent::Source:
            // The steps of a running sequence set pitch and level.
            if (seq_.running) break;
            pitch_ = pitch;
            gainSmoother_.setTarget(params_.source != SourceType::None ? 1.0f : 0.0f);
            seqSilenced_ = false;
            break;
        case TrackEvent::NoteOn:
            // Set gain immediately — envelope handles amplitude shaping.
            // Ramping gain per-note caused clicks from 0→1 transients.
            if (params_.source != SourceType::None)
                gainSmoother_.setValue(1.0f);
            pitch_ = pitch;
            triggerNote(pitch_, 1.0f);
            break;
        case TrackEvent::NoteOff:       releaseVoices(); break;
        case TrackEvent::Stop:          break; // see takeCommands
        case TrackEvent::SequenceStart: startSequence(); break;
        case TrackEvent::SequenceStop:  stopSequence(); break;
        case TrackEvent::BankBuild:     bankBuildPending_ = true; break;
        case TrackEvent::LoopRecord:    looper_.record(); break;
        case TrackEvent::LoopStop:      looper_.stop(); break;
        case TrackEvent::LoopPlay:      looper_.play(); break;
        case TrackEvent::LoopOverdub:   looper_.overdub(); break;
        case TrackEvent::LoopOff:       looper_.reset(); break;
    }
}

// Starts the staged sequence from its first step.
void AudioEngine::startSequence()
{
    if (const SequencerState* published = shared_->sequence.take())
        seq_ = *published;
    else if (seq_.running)
        return; // it was published just before the event before this one ran

    // It may have been stopped again since; that event is still to come.
    seq_.running = seq_.numSteps > 0;
    if (!seq_.running) return;

    seqStep_ = 0;
    seqSampleCounter_ = 0;
    seqSamplesPerStep_ = static_cast<int>(sampleRate_ * 60.0f / seq_.bpm);
    seqGateSamples_ = seqSamplesPerStep_ * static_cast<int>(seq_.gatePercent) / 100;

    if (seq_.frequencies[0] > 0.0f)
        triggerStep(true);
    else
        closeStepGate();
}

void AudioEngine::stopSequence()
{
    seq_.running = false;
    if (seqGateOpen_)
        closeStepGate();
}

// Every note-off path (key release, stop, sequencer gate-off, rest and
// stop) goes through here, so a source with a release of its own is
// released on all of them.  The BowedString's loop rings out under its
// damping once the bow lifts; the LowPassGateVoice has no note-off (its
// decay is the gate).
void AudioEngine::releaseVoices()
{
    gateOpen_ = false;
    env_.noteOff();
    if (operatorNoteFreq_ >= 0.0f)
    {
        // Released before the fade-out made room for it: never heard.
        operatorNoteFreq_ = -1.0f;
        operatorStop_ = true;
    }
    // With the track envelope on, its release alone fades fm and dxfm; their
    // operators' own would cut a longer one short.
    if (!params_.envelopeEnabled)
    {
        fm_.noteOff();
        dxfm_.noteOff();
    }
    mfmPendingVelocity_ = -1.0f; // released before it started: never heard
    mfm_.noteOff();
    bowed_.setBowVelocity(0.0f);
}

bool AudioEngine::operatorsActive() const
{
    return fm_.isActive() || dxfm_.isActive();
}

void AudioEngine::resetOperators()
{
    fm_.reset();
    dxfm_.reset();
    operatorSwitch_ = false;
    operatorStop_ = false;
    operatorNoteFreq_ = -1.0f;
    operatorGain_ = 1.0f;
}

void AudioEngine::pushOperatorPatch()
{
    if (params_.source == SourceType::FM)
    {
        fm_.setAlgorithm(params_.fmAlgorithm);
        for (int op = 0; op < FMSynth::kNumOperators; ++op)
        {
            fm_.setRatio(op, params_.fmRatios[op]);
            fm_.setLevel(op, params_.fmLevels[op]);
            fm_.setFeedback(op, params_.fmFeedback[op]);
        }
    }
    else
    {
        // Feedback is applied to every op (only the algorithm's feedback op
        // actually responds — others ignore it per the DXFMSynth contract).
        dxfm_.setAlgorithm(params_.dxfmAlgorithm);
        for (int op = 0; op < DXFMSynth::kNumOperators; ++op)
        {
            dxfm_.setRatio(op, params_.dxfmRatios[op]);
            dxfm_.setLevel(op, params_.dxfmLevels[op]);
            dxfm_.setFeedback(op, params_.dxfmFeedback);
        }
    }
}

void AudioEngine::triggerOperators(float freq, float velocity)
{
    if (!operatorsActive())
    {
        startOperators(freq, velocity);
        return;
    }
    operatorSwitch_ = true;
    operatorStop_ = false;
    operatorNoteFreq_ = freq;
    operatorNoteVelocity_ = velocity;
}

void AudioEngine::startOperators(float freq, float velocity)
{
    resetOperators();
    pushOperatorPatch();
    if (params_.source == SourceType::FM)
    {
        setGateEnvelopes(fm_, params_.envelopeEnabled);
        fm_.noteOn(freq);
    }
    else
    {
        setGateEnvelopes(dxfm_, params_.envelopeEnabled);
        dxfm_.noteOn(freq, velocity);
    }
}

// Gain of this sample's fm_ / dxfm_ output; carries out a waiting switch
// once the fade-out has reached 0.
float AudioEngine::operatorGain()
{
    const float step = 1.0f / (0.001f * sampleRate_);
    if (!operatorSwitch_)
    {
        operatorGain_ = std::min(1.0f, operatorGain_ + step);
        return operatorGain_;
    }
    operatorGain_ -= step;
    if (operatorGain_ > 0.0f)
        return operatorGain_;

    operatorGain_ = 0.0f;
    operatorSwitch_ = false;
    if (operatorNoteFreq_ >= 0.0f)
        startOperators(operatorNoteFreq_, operatorNoteVelocity_);
    else if (operatorStop_)
        resetOperators();
    else
        pushOperatorPatch();
    return operatorGain_;
}

void AudioEngine::pushKarplusParams(float freq)
{
    karplus_.setFrequency(freq);
    karplus_.setDecay(params_.ksDecay);
    karplus_.setDamping(params_.ksDamping);
    karplus_.setExciter(params_.ksExciter);
    karplus_.setExciterTone(params_.ksTone);
}

// Every note start (key, sequencer step) goes through here.  The caller has
// already set the gain, which depends on what started the note.
void AudioEngine::triggerNote(float freq, float velocity)
{
    gateOpen_ = true;
    seqSilenced_ = false;
    porta_.setTarget(freq);

    if (params_.envelopeEnabled)
    {
        env_.setAttack(params_.attack);
        env_.setDecay(params_.decay);
        env_.setSustain(params_.sustain);
        env_.setRelease(params_.release);
        env_.noteOn();
    }

    if (params_.pitchEnvEnabled)
    {
        pitchEnv_.setDecay(params_.pitchEnvDecay);
        pitchEnv_.trigger(1.0f);
    }

    // Function generator: one-shot mode fires on note-on.  Cycle mode is
    // free-running (started in applyParams), so ignore the note.
    if (params_.fgTarget != FgTarget::Off && !params_.fgCycle)
        fg_.trigger();

    switch (params_.source)
    {
        case SourceType::FM:
        case SourceType::DXFM:
            triggerOperators(freq, velocity);
            break;

        case SourceType::MatrixFM:
            // Pitch is pushed every sample in processSource() (portamento,
            // LFO / FG pitch, pitch envelope), and the note starts there
            // too, after the new note's frequency.
            mfmPendingVelocity_ = velocity;
            break;

        case SourceType::KarplusStrong:
            // The settings are also applied per sample (for modulation), but
            // pluck() takes the exciter level and sizes its DC correction to
            // the line as they stand, so the new note's values go in first.
            pushKarplusParams(freq);
            karplus_.pluck();
            break;

        case SourceType::Modal:
            modal_.strike(velocity);
            break;

        case SourceType::Bowed:
            // Engage the bow; releaseVoices() lifts it.
            bowed_.setBowVelocity(params_.bowedVelocity);
            break;

        case SourceType::Ping:
            // No note-off — the LPG decay IS the gate.
            ping_.ping(velocity);
            break;

        default:
            break;
    }
}

void AudioEngine::triggerStep(bool jumpToGain)
{
    pitch_ = seq_.frequencies[seqStep_];
    const float velocity = seq_.velocities[seqStep_] > 0.0f ? seq_.velocities[seqStep_] : 1.0f;
    if (jumpToGain)
        gainSmoother_.setValue(velocity);
    else
        gainSmoother_.setTarget(velocity);
    triggerNote(pitch_, velocity);
    seqGateOpen_ = true;
}

void AudioEngine::closeStepGate()
{
    releaseVoices();
    // When envelope is on, the ADSR release handles the fade —
    // don't ramp gain to avoid direction-change clicks.
    // When envelope is off, the gain smoother is the only amplitude
    // control, so it must ramp down on gate-off.
    if (!params_.envelopeEnabled)
        gainSmoother_.setTarget(0.0f);
    seqGateOpen_ = false;
    seqSilenced_ = true;
}

void AudioEngine::advanceSequencer()
{
    if (!seq_.running || seq_.numSteps <= 0) return;

    // Gate off at gate percent of step
    if (seqGateOpen_ && seqSampleCounter_ >= seqGateSamples_)
        closeStepGate();

    ++seqSampleCounter_;
    if (seqSampleCounter_ < seqSamplesPerStep_) return;

    // Advance to next step
    seqSampleCounter_ = 0;
    seqStep_ = (seqStep_ + 1) % seq_.numSteps;

    if (seq_.frequencies[seqStep_] > 0.0f)
    {
        // With envelope: set gain immediately (ADSR retrigger fade handles
        // the transition). Without envelope: ramp to avoid gain-step clicks.
        triggerStep(params_.envelopeEnabled);
    }
    else
    {
        closeStepGate(); // rest
    }
}

void AudioEngine::startBankBuild()
{
    if (!bank_.beginBuild(kBankFrames))
        return;
    for (int f = 0; f < kBankFrames; ++f)
    {
        if (params_.bankPreset == 1)
            bank_.setFrameSamples(f, bankDrawn_[f], kBankDrawnLength);
        else
            bank_.setFrameHarmonics(f, bankHarmAmps_[f], bankHarmPhases_, kBankHarmonics);
    }
}

float AudioEngine::readTable(double phase, float increment) const
{
    if (params_.source == SourceType::Bank)
        return bank_.readAt(phase, increment, params_.bankPosition);
    return multiwt_.readAt(phase, increment, params_.multiwtPosition);
}

float AudioEngine::processTableSource(float freq)
{
    constexpr double kTwoPi = 6.283185307179586;
    const double masterInc = static_cast<double>(freq) / sampleRate_;
    const bool sync = params_.tableSyncRatio > 0.0f;
    const double inc = sync ? masterInc * params_.tableSyncRatio : masterInc;

    // Advance to this sample.
    const double prevPhase = tablePhase_;
    tablePhase_ += inc;
    tableMaster_ += masterInc;

    // Phase modulation: read offset β/(2π)·sin(2π·pm) cycles; its
    // per-sample derivative β·pmInc·cos(2π·pm) adds to the read increment
    // (which picks the mipmap, and runs negative through zero).
    double offset = 0.0;
    double readInc = inc;
    const double beta = params_.tablePmIndex;
    if (beta > 0.0)
    {
        const double pmInc = masterInc * params_.tablePmRatio;
        tablePmPhase_ += pmInc;
        tablePmPhase_ -= std::floor(tablePmPhase_);
        const double a = kTwoPi * tablePmPhase_;
        offset = beta / kTwoPi * std::sin(a);
        readInc += beta * pmInc * std::cos(a);
    }
    const float readIncF = static_cast<float>(readInc);

    // Hard sync: the master wrapped `d` samples ago (d ∈ [0, 1)); the table
    // restarted there.  Correct the value jump and the slope jump at that
    // instant (slopes as one-sample differences along the read direction).
    if (sync && tableMaster_ >= 1.0)
    {
        tableMaster_ -= std::floor(tableMaster_);
        const double d = std::min(tableMaster_ / masterInc, 1.0);
        const double before = prevPhase + inc * (1.0 - d) + offset;
        const double after = offset;
        const float yBefore = readTable(before, readIncF);
        const float yAfter = readTable(after, readIncF);
        const float slopeBefore = yBefore - readTable(before - readInc, readIncF);
        const float slopeAfter = readTable(after + readInc, readIncF) - yAfter;
        tableBlep_.addStep(static_cast<float>(d), yAfter - yBefore);
        tableBlep_.addRamp(static_cast<float>(d), slopeAfter - slopeBefore);
        tablePhase_ = inc * d;
    }
    else
    {
        tableMaster_ -= std::floor(tableMaster_);
    }
    tablePhase_ -= std::floor(tablePhase_);

    return tableBlep_.process(readTable(tablePhase_ + offset, readIncF));
}

AudioEngine::Modulation AudioEngine::processModulators()
{
    // Without a source only those on the level run on, for the tails.
    const bool sounding = params_.source != SourceType::None;
    Modulation mod;
    if (params_.lfoTarget == LfoTarget::Volume || (sounding && params_.lfoTarget != LfoTarget::Off))
    {
        lfo_.setRate(params_.lfoRate);
        lfo_.setWaveform(toWaveform(params_.lfoWaveform));
        lfo_.setPolarity(LFO::Polarity::Bipolar);
        mod.lfo = lfo_.process();
    }

    // Function generator (West Coast Contour), unipolar [0, 1].
    if (params_.fgTarget == FgTarget::Volume || (sounding && params_.fgTarget != FgTarget::Off))
        mod.fg = fg_.process();
    return mod;
}

float AudioEngine::modulatedPitch(const Modulation& mod)
{
    // --- Portamento ---
    // Minimum 3ms glide for sequencer retriggers to avoid clicks
    // from abrupt frequency changes through resonant filters.  fm and dxfm
    // fade the old note out instead and start the new one on its pitch.
    float portaTime = params_.portaTime;
    const bool operators = params_.source == SourceType::FM || params_.source == SourceType::DXFM;
    if (seq_.running && !operators && portaTime < 0.003f)
        portaTime = 0.003f;
    porta_.setTime(portaTime);
    porta_.setTarget(pitch_);
    float freq = porta_.process();

    // --- Pitch envelope (kick/perc sweep) ---
    if (params_.pitchEnvEnabled)
    {
        float pitchMod = pitchEnv_.process() * params_.pitchEnvAmount;
        freq *= std::pow(2.0f, pitchMod / 12.0f);
    }

    // --- LFO and function generator, depth in cents ---
    if (params_.lfoTarget == LfoTarget::Pitch)
        freq *= std::pow(2.0f, mod.lfo * params_.lfoDepth / 1200.0f);
    if (params_.fgTarget == FgTarget::Pitch)
        freq *= std::pow(2.0f, mod.fg * params_.fgDepth / 1200.0f);

    return freq;
}

float AudioEngine::processSource(float freq)
{
    switch (params_.source)
    {
        case SourceType::Oscillator:
            osc_.setFrequency(freq);
            return osc_.process(params_.oscWaveform == OscWaveform::Saw ? 1.0f : 0.0f);

        case SourceType::Wavetable:
            wt_.setFrequency(freq);
            return wt_.process();

        case SourceType::Noise:
            return noise_.process();

        case SourceType::FM:
        {
            const float gain = operatorGain();
            if (!operatorSwitch_) fm_.setFrequency(freq); // a fading note keeps its pitch
            return fm_.process() * gain;
        }

        case SourceType::Unison:
            unison_.setFrequency(freq);
            unison_.setVoiceCount(params_.unisonVoices);
            unison_.setDetune(params_.unisonDetune);
            return unison_.process(params_.oscWaveform == OscWaveform::Saw ? 1.0f : 0.0f);

        case SourceType::KarplusStrong:
            // Setters are modulation-safe and cheap; sync them every sample
            // so LFO / FG / pitch-env modulations on `freq` track in tune.
            pushKarplusParams(freq);
            return karplus_.process();

        case SourceType::Modal:
            // setFundamental recomputes every partial's BP coefficient, so
            // it's the one parameter that's expensive per sample.  We still
            // push it each sample because pitch can be modulated (LFO / FG /
            // pitch-env / portamento) — the cost is amortised across whatever
            // the bell sequence demands.  Count / decay / inharmonicity are
            // applied at block boundary (applyPendingState) instead.
            modal_.setFundamental(freq);
            return modal_.process();

        case SourceType::Harmonic:
            // setFrequency short-circuits when the value hasn't moved, so
            // per-sample calls under modulation are cheap.  Bands / count
            // are block-rate (applyPendingState).
            harmonic_.setFrequency(freq);
            return harmonic_.process();

        case SourceType::Bowed:
            // setFrequency short-circuits on no-op; a real pitch change
            // recomputes both segment lengths, the nut fraction and the
            // bridge gain.  Pressure / position / damping are block-rate.
            bowed_.setFrequency(freq);
            return bowed_.process();

        case SourceType::Ping:
            // Carrier-frequency setter is cheap (Oscillator); LPG runs
            // the envelope and filter coefficient recompute.  Block-rate
            // tone / damping / brightness applied in applyPendingState.
            ping_.setFrequency(freq);
            return ping_.process();

        case SourceType::HarmonicWt:
            harmwt_.setFrequency(freq);
            return harmwt_.process();

        case SourceType::MultiShape:
        case SourceType::Bank:
            // Both table sources are read statelessly (readAt) on the
            // engine's own phases, so phase modulation and hard sync work
            // the same on either.  Shape / frame position are block-rate.
            return processTableSource(freq);

        case SourceType::DXFM:
        {
            const float gain = operatorGain();
            if (!operatorSwitch_) dxfm_.setFrequency(freq); // as FM
            return dxfm_.process() * gain;
        }

        case SourceType::MatrixFM:
            // Base frequency every sample: portamento, LFO / FG pitch and the
            // pitch envelope (kick drop) all land here; the primitive keeps
            // its phases continuous (and glides to it when `mfglide freq`
            // is above 0).  Routing is block-rate (above).  A note start
            // waits for this sample's frequency: noteOn takes every glide at
            // its target, so the note starts on its own pitch instead of
            // gliding from the previous note's.
            mfm_.setFrequency(freq);
            if (mfmPendingVelocity_ >= 0.0f)
            {
                mfm_.noteOn(mfmPendingVelocity_);
                mfmPendingVelocity_ = -1.0f;
            }
            return mfm_.process();

        case SourceType::None:
            break;
    }
    return 0.0f;
}

float AudioEngine::processFilters(float sample, const Modulation& mod)
{
    // --- Filter (SVFilter — modulation-safe) ---
    // Filter runs before the envelope (standard subtractive: VCO → VCF → VCA).
    // This ensures the ADSR retrigger fade masks any filter state transients.
    if (switchedOn(params_.filterType != FilterType::Off, running_.shaping.filter))
        filter_.reset();
    if (params_.filterType != FilterType::Off)
    {
        float filterFreq = params_.filterFreq;

        // LFO → filter modulation
        if (params_.lfoTarget == LfoTarget::Filter)
            filterFreq *= std::pow(2.0f, mod.lfo * params_.lfoDepth / 1200.0f);

        // Function generator → filter modulation
        if (params_.fgTarget == FgTarget::Filter)
            filterFreq *= std::pow(2.0f, mod.fg * params_.fgDepth / 1200.0f);

        filter_.setCutoff(filterFreq);
        // Map Biquad Q range to SVFilter resonance (0–0.9).
        // Q=0.707 → res=0, Q=20 → res≈0.86. Capped to avoid ringing.
        float res = (1.0f - (0.707f / std::max(params_.filterQ, 0.707f))) * 0.9f;
        filter_.setResonance(res);

        switch (params_.filterType)
        {
            case FilterType::Lowpass:  filter_.setMode(SVFilter::Mode::Lowpass); break;
            case FilterType::Highpass: filter_.setMode(SVFilter::Mode::Highpass); break;
            case FilterType::Bandpass: filter_.setMode(SVFilter::Mode::Bandpass); break;
            default: break;
        }

        sample = filter_.process(sample);
    }

    // --- FormantFilter (vowel morph + shift) ---
    // Beside the filter, before the envelope, for the same reason: the ADSR
    // retrigger fade masks the band-pass state transients.
    if (switchedOn(params_.formantEnabled, running_.shaping.formant))
        formant_.reset();
    if (params_.formantEnabled)
    {
        // Unchanged values return early.
        formant_.setMorph(params_.formantMorph);
        formant_.setShift(params_.formantShift);
        formant_.setResonance(params_.formantResonance);
        formant_.setMix(params_.formantMix);
        sample = formant_.process(sample);
    }

    return sample;
}

float AudioEngine::processDynamics(float sample)
{
    // --- Compressor ---
    if (switchedOn(params_.compEnabled, running_.shaping.comp))
        comp_.reset();
    if (params_.compEnabled)
    {
        comp_.setThreshold(params_.compThreshold);
        comp_.setRatio(params_.compRatio);
        comp_.setAttack(params_.compAttack);
        comp_.setRelease(params_.compRelease);
        comp_.setMakeup(params_.compMakeup);
        sample = comp_.process(sample);
    }

    // --- MultibandDynamics (upward + downward, 3 bands) ---
    if (switchedOn(params_.mbdEnabled, running_.shaping.mbd))
        mbd_.reset();
    if (params_.mbdEnabled)
    {
        // The setters with transcendental work (crossover tan, time
        // coefficients, output gain) return early on unchanged values; the
        // rest are clamps and two divisions each, so pushing every sample
        // is cheap.
        mbd_.setCrossoverFrequencies(params_.mbdXoverLow, params_.mbdXoverHigh);
        mbd_.setDepth(params_.mbdDepth);
        mbd_.setTimeScale(params_.mbdTimeScale);
        for (int b = 0; b < MultibandDynamics::kBands; ++b)
        {
            mbd_.setUpperThreshold(b, params_.mbdUpper[b]);
            mbd_.setDownwardRatio(b, params_.mbdDownRatio[b]);
            mbd_.setLowerThreshold(b, params_.mbdLower[b]);
            mbd_.setUpwardRatio(b, params_.mbdUpRatio[b]);
            mbd_.setBoostCap(b, params_.mbdCap[b]);
            mbd_.setFloor(b, params_.mbdFloor[b]);
            mbd_.setAttack(b, params_.mbdAttack[b]);
            mbd_.setRelease(b, params_.mbdRelease[b]);
            mbd_.setOutputGain(b, params_.mbdGain[b]);
        }
        sample = mbd_.process(sample);
    }

    // --- BitCrusher ---
    if (switchedOn(params_.crushEnabled, running_.shaping.crush))
        crush_.reset();
    if (params_.crushEnabled)
    {
        crush_.setBitDepth(params_.crushBits);
        crush_.setDownsampleRate(params_.crushRate);
        sample = crush_.process(sample);
    }

    return sample;
}

float AudioEngine::processDrive(float sample)
{
    // --- Saturation ---
    if (switchedOn(params_.satEnabled, running_.shaping.sat))
        satAa_.reset();
    if (params_.satEnabled)
    {
        if (params_.satAntialias == 0)
        {
            satAa_.setAntialiasing(Antialiasing::Off); // resets on change
            sample = Saturation::tanhDrive(sample, params_.satDrive);
        }
        else
        {
            satAa_.setAntialiasing(toAntialiasing(params_.satAntialias));
            satAa_.setDrive(params_.satDrive);
            sample = satAa_.process(sample);
        }
    }

    // --- Wavefolder ---
    if (switchedOn(params_.foldEnabled, running_.shaping.fold))
        wavefolder_.reset();
    if (params_.foldEnabled)
    {
        wavefolder_.setAntialiasing(toAntialiasing(params_.foldAntialias));
        wavefolder_.setDrive(params_.foldDrive);
        wavefolder_.setMix(params_.foldMix);
        sample = wavefolder_.process(sample);
    }

    // --- Waveshaper (hard clip / asymmetric soft clip) ---
    // The bias goes in before the mode change and the reset on enable: both
    // decide from the bias in force whether a HardClip runs its DC blocker,
    // so a hard clip at bias 0 is the bare clamp whatever came before.
    const bool shapeEnabling = switchedOn(params_.shapeEnabled, running_.shaping.shape);
    if (params_.shapeEnabled)
    {
        waveshaper_.setDrive(params_.shapeDrive);
        waveshaper_.setBias(params_.shapeBias);
        waveshaper_.setDeadZone(params_.shapeDeadZone);
        waveshaper_.setMode(params_.shapeMode == 1 ? Waveshaper::Mode::Asymmetric
                                                   : Waveshaper::Mode::HardClip);
        waveshaper_.setAntialiasing(toAntialiasing(params_.shapeAntialias));
        if (shapeEnabling)
            waveshaper_.reset();
        sample = waveshaper_.process(sample);
    }

    // --- Distortion (overdrive / fuzz) ---
    if (switchedOn(params_.distEnabled, running_.shaping.dist))
        distortion_.reset();
    if (params_.distEnabled)
    {
        // Every setter with transcendental work (drive, bias, tight, tone,
        // recovery, level) returns early on an unchanged value.
        distortion_.setMode(params_.distMode == 1 ? Distortion::Mode::Fuzz : Distortion::Mode::Overdrive);
        distortion_.setAntialiasing(toAntialiasing(params_.distAntialias));
        distortion_.setDrive(params_.distDrive);
        distortion_.setBias(params_.distBias);
        distortion_.setTight(params_.distTightHz, params_.distTightDb);
        distortion_.setTone(params_.distTone);
        distortion_.setBloom(params_.distBloom);
        distortion_.setBloomRecovery(params_.distBloomRecovery);
        distortion_.setSag(params_.distSag);
        distortion_.setStarve(params_.distStarve);
        distortion_.setLevel(params_.distLevel);
        distortion_.setMix(params_.distMix);
        sample = distortion_.process(sample);
    }

    return sample;
}

float AudioEngine::processCrossover(float sample)
{
    if (switchedOn(params_.xoverEnabled, running_.shaping.xover))
        crossover_.reset();
    if (params_.xoverEnabled)
    {
        crossover_.setBandCount(params_.xoverBands);
        crossover_.setFrequencies(params_.xoverLow, params_.xoverHigh);
        const auto b = crossover_.process(sample);
        switch (params_.xoverSolo)
        {
            case 0:  sample = b.low; break;
            case 1:  sample = b.mid; break;
            case 2:  sample = b.high; break;
            default: sample = b.low + b.mid + b.high; break;
        }
    }
    return sample;
}

float AudioEngine::processModulationEffects(float sample)
{
    // --- Chorus (multi-voice detune) ---
    // Positioned before delay-based effects so the chorus width is preserved
    // as the delay/reverb tail spreads it out spatially.
    if (switchedOn(params_.chorusEnabled, running_.chorus))
        chorus_.reset();
    if (params_.chorusEnabled)
    {
        chorus_.setVoiceCount(params_.chorusVoices);
        chorus_.setRate(params_.chorusRate);
        chorus_.setDepth(params_.chorusDepth);
        chorus_.setSpread(params_.chorusSpread);
        chorus_.setFeedback(params_.chorusFeedback);
        chorus_.setMix(params_.chorusMix);
        sample = chorus_.process(sample);
    }

    // --- Phaser (LFO-swept allpass cascade) ---
    // After chorus so pad + chorus width feeds a coherent spectrum into the
    // notch sweep; before delay so the notch character enters the delay tail.
    if (switchedOn(params_.phaserEnabled, running_.phaser))
        phaser_.reset();
    if (params_.phaserEnabled)
    {
        phaser_.setStages(params_.phaserStages);
        phaser_.setRate(params_.phaserRate);
        phaser_.setDepth(params_.phaserDepth);
        phaser_.setCenterHz(params_.phaserCenter);
        phaser_.setFeedback(params_.phaserFeedback);
        phaser_.setMix(params_.phaserMix);
        sample = phaser_.process(sample);
    }

    return sample;
}

void AudioEngine::processDelays(float& sample, float& side)
{
    const float hold = tailHold_.process();

    // --- Delay ---
    if (switchedOn(params_.delayEnabled, running_.delay))
        delay_.reset();
    if (params_.delayEnabled)
    {
        delay_.setDelay(params_.delayTime);
        delay_.setFeedback(params_.delayFeedback);
        delay_.setMix(0.5f);
        sample = delay_.process(sample);
    }

    // --- TapeDelay ---
    if (switchedOn(params_.tapeDelayEnabled, running_.tapeDelay))
        tapeDelay_.reset();
    if (params_.tapeDelayEnabled)
    {
        tapeDelay_.setDelay(params_.tapeDelayTime);
        float feedback = params_.tapeDelayFeedback;
        if (params_.tapeDelaySaturation)
        {
            const float limit = kTapeTailGain / std::max(params_.tapeDelayDrive, 1.0f);
            const float tail = std::clamp(feedback, -limit, limit);
            feedback = hold * feedback + (1.0f - hold) * tail;
        }
        tapeDelay_.setFeedback(feedback);
        tapeDelay_.setMix(0.5f);
        tapeDelay_.setWowDepth(params_.tapeDelayWowDepth);
        tapeDelay_.setWowRate(params_.tapeDelayWowRate);
        tapeDelay_.setFlutterDepth(params_.tapeDelayFlutterDepth);
        tapeDelay_.setFlutterRate(params_.tapeDelayFlutterRate);
        tapeDelay_.setLowpass(params_.tapeDelayLowpass);
        tapeDelay_.setHighpass(params_.tapeDelayHighpass);
        tapeDelay_.setDrive(params_.tapeDelayDrive);
        tapeDelay_.setSaturation(params_.tapeDelaySaturation);
        tapeDelay_.setDiffusion(params_.tapeDelayDiffusion);
        tapeDelay_.setStereoOffset(params_.tapeDelayOffset);
        if (params_.tapeDelayStereo == TapeStereo::Mono)
        {
            sample = tapeDelay_.process(sample);
        }
        else
        {
            tapeDelay_.setStereoMode(params_.tapeDelayStereo == TapeStereo::PingPong
                                         ? TapeDelay::StereoMode::PingPong
                                         : TapeDelay::StereoMode::Offset);
            auto [l, r] = tapeDelay_.processStereo(sample);
            sample = 0.5f * (l + r);
            side = 0.5f * (l - r);
        }
    }

    // --- CombFilter ---
    if (switchedOn(params_.combEnabled, running_.comb))
        comb_.reset();
    if (params_.combEnabled)
    {
        comb_.setDelay(params_.combDelay);
        comb_.setFeedback(params_.combFeedback);
        comb_.setDamp(params_.combDamp);
        comb_.setMix(params_.combMix);
        sample = comb_.process(sample);
        // Mono effects after the stereo delay process the mid only; the
        // side follows each one's dry gain so a fully wet effect does not
        // leave raw echoes on the sides.
        side *= 1.0f - std::clamp(params_.combMix, 0.0f, 1.0f);
    }

    // --- AllpassFilter (Schroeder diffusor) ---
    if (switchedOn(params_.allpassEnabled, running_.allpass))
        allpass_.reset();
    if (params_.allpassEnabled)
    {
        allpass_.setDelay(params_.allpassDelay);
        allpass_.setFeedback(params_.allpassFeedback);
        sample = allpass_.process(sample);
    }

    // --- Looper (FeedbackBuffer) ---
    {
        looper_.setFeedback(params_.loopFeedback);
        const float mix = std::clamp(params_.loopMix, 0.0f, 1.0f) * loopGain_.process();
        looper_.setMix(mix);
        sample = looper_.process(sample);
        if (loopSounds()) side *= 1.0f - mix;
    }

    // --- Granular (ring-buffer grain cloud) ---
    if (switchedOn(params_.granularEnabled, running_.granular))
        granular_.reset();
    if (params_.granularEnabled)
    {
        if (params_.granularKeepPhase)
            granular_.setGrainRateKeepingPhase(params_.granularRate);
        else
            granular_.setGrainRate(params_.granularRate);
        granular_.setGrainSize(params_.granularSize);
        granular_.setPitchSpread(params_.granularPitchSpread);
        granular_.setPitchOffset(params_.granularPitchOffset);
        granular_.setPositionScatter(params_.granularScatter);
        granular_.setFreeze(params_.granularFreeze);
        granular_.setSos(params_.granularSos * hold);
        granular_.setPlaybackDirection(params_.granularReverse);
        granular_.setSeed(params_.granularSeed);
        granular_.writeSample(sample);
        const float wet = granular_.process();
        sample = sample * (1.0f - params_.granularMix) + wet * params_.granularMix;
        side *= 1.0f - params_.granularMix;
    }
}

// Stereo out; the dry side passes at the dry gain.
std::pair<float, float> AudioEngine::processReverb(float sample, float side)
{
    if (params_.reverbType != running_.reverb)
    {
        running_.reverb = params_.reverbType;
        resetReverb();
    }

    std::pair<float, float> out;
    switch (params_.reverbType)
    {
        case ReverbType::Off:
            return { sample + side, sample - side };

        case ReverbType::Room:
            reverb_.setSize(params_.reverbSize);
            reverb_.setDamp(params_.reverbDamp);
            reverb_.setMix(params_.reverbMix);
            reverb_.setFreeze(params_.reverbFreeze);
            out = reverb_.process(sample);
            break;

        case ReverbType::Hall:
            pushTankReverbParams(hallReverb_, params_);
            out = hallReverb_.process(sample);
            break;

        case ReverbType::Shimmer:
            pushTankReverbParams(shimmerReverb_, params_);
            shimmerReverb_.setShimmer(params_.reverbShimmer);
            shimmerReverb_.setMode(params_.reverbShimmerMode == ShimmerMode::Input
                                       ? ShimmerReverb::Mode::Input
                                       : ShimmerReverb::Mode::Feedback);
            for (int v = 0; v < 2; ++v)
            {
                shimmerReverb_.setVoicePitch(v, params_.reverbVoicePitch[v]);
                shimmerReverb_.setVoiceLevel(v, params_.reverbVoiceLevel[v]);
            }
            out = shimmerReverb_.process(sample);
            break;

        case ReverbType::Spring:
            pushTankReverbParams(springReverb_, params_);
            out = springReverb_.process(sample);
            break;
    }

    // The reverbs clamp their mix; the dry side must use the same value.
    const float drySide = side * (1.0f - std::clamp(params_.reverbMix, 0.0f, 1.0f));
    return { out.first + drySide, out.second - drySide };
}

// The selected reverb; the others are reset when they are selected.  Freeze
// first: a change of it would glide in.
void AudioEngine::resetReverb()
{
    const auto reset = [this](auto& reverb) {
        reverb.setFreeze(params_.reverbFreeze);
        reverb.reset();
    };
    switch (params_.reverbType)
    {
        case ReverbType::Off:     break;
        case ReverbType::Room:    reset(reverb_); break;
        case ReverbType::Hall:    reset(hallReverb_); break;
        case ReverbType::Shimmer: reset(shimmerReverb_); break;
        case ReverbType::Spring:  reset(springReverb_); break;
    }
}

// The source and the effects that shape it, up to its gain.
float AudioEngine::processVoice(const Modulation& mod)
{
    float sample = processSource(modulatedPitch(mod));
    sample = processFilters(sample, mod);

    // Envelope (VCA) after the filters, so the retrigger fade masks their
    // state transients.
    if (params_.envelopeEnabled)
    {
        sample *= env_.process();
        // Nothing of the note is left to hear: without this its operators,
        // which the release does not reach, would come back with `env off`.
        if (!env_.isActive() && operatorsActive())
            resetOperators();
    }

    sample = processDynamics(sample);
    sample = processDrive(sample);
    return processCrossover(sample);
}

std::pair<float, float> AudioEngine::process()
{
    if (stopping_ && fadedOut())
    {
        finishStop();
        takeCommands();
    }

    advanceSequencer();

    const float gain = gainSmoother_.process();
    const Modulation mod = processModulators();
    float sample = 0.0f;
    if (gain >= kSilentGain || params_.source != SourceType::None)
        sample = gain * processVoice(mod);
    // After this sample's bank reads (WavetableBank::advance contract); the
    // swap crossfade runs whatever is playing.
    bank_.advance();

    // Behind the gain, so that they ring on however the source ends.
    sample = processModulationEffects(sample);

    // Stereo is carried as mid (`sample`, which every mono effect keeps
    // processing) plus `side`, created by a stereo TapeDelay and passed
    // through to the stereo reverb / output.  With the delay in mono the
    // side stays 0 and L = R = the former mono output.
    float side = 0.0f;
    processDelays(sample, side);
    const auto out = processReverb(sample, side);

    // --- LFO → Volume ---
    float level = 1.0f;
    if (params_.lfoTarget == LfoTarget::Volume)
        level *= 1.0f + mod.lfo * params_.lfoDepth * 0.01f;

    // --- Function generator → Volume ---
    if (params_.fgTarget == FgTarget::Volume)
        level *= 1.0f + mod.fg * params_.fgDepth * 0.01f;

    // --- Master volume ---
    level *= params_.volume;

    // --- Soft clip: avoid hard discontinuity from resonant filter peaks ---
    // PeakLimiter on master handles final brickwall.
    return { Saturation::tanhDrive(out.first * level, 1.0f),
             Saturation::tanhDrive(out.second * level, 1.0f) };
}

}} // namespace ideath::repl
