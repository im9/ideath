#include "AudioEngine.h"
#include <algorithm>
#include <cmath>

namespace ideath { namespace repl {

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
    bankBuiltRequest_ = params_.bankRequest;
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

    seq_ = {};
    seqStep_ = 0;
    seqSampleCounter_ = 0;
    seqSamplesPerStep_ = 0;
    seqGateSamples_ = 0;
    seqGateOpen_ = false;
}

void AudioEngine::applyPendingState(SharedState& shared)
{
    if (shared.paramsReady.load(std::memory_order_acquire))
    {
        VoiceParams newParams = shared.staging;
        shared.paramsReady.store(false, std::memory_order_release);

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

        // Update gain target for smooth transitions
        if (newParams.source != SourceType::None)
            gainSmoother_.setTarget(1.0f);
        else
            gainSmoother_.setTarget(0.0f);

        // Looper actions
        switch (newParams.loopAction)
        {
            case VoiceParams::LoopAction::Record:  looper_.record(); break;
            case VoiceParams::LoopAction::Stop:    looper_.stop(); break;
            case VoiceParams::LoopAction::Play:    looper_.play(); break;
            case VoiceParams::LoopAction::Overdub: looper_.overdub(); break;
            case VoiceParams::LoopAction::Off:     looper_.reset(); break;
            case VoiceParams::LoopAction::None:    break;
        }
        newParams.loopAction = VoiceParams::LoopAction::None;

        params_ = newParams;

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

        // DXFMSynth: algorithm + per-op ratio/level/feedback are block-rate.
        // Feedback is applied to every op (only the algorithm's feedback op
        // actually responds — others ignore it per the DXFMSynth contract).
        dxfm_.setAlgorithm(params_.dxfmAlgorithm);
        for (int op = 0; op < DXFMSynth::kNumOperators; ++op)
        {
            dxfm_.setRatio(op, params_.dxfmRatios[op]);
            dxfm_.setLevel(op, params_.dxfmLevels[op]);
            dxfm_.setFeedback(op, params_.dxfmFeedback);
        }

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

    // WavetableBank: a `bank` command bumps bankRequest; the build starts
    // here (retried every block while a previous swap still fades) and
    // runs one bounded step per block, so the old bank plays until the new
    // one is complete and then crossfades into it.
    if (bankBuiltRequest_ != params_.bankRequest && !bank_.isSwapping())
    {
        bankBuiltRequest_ = params_.bankRequest;
        startBankBuild();
    }
    bank_.buildStep();

    if (shared.stopRequested.load(std::memory_order_acquire))
    {
        stopped_ = true;
        releaseVoices();
        gainSmoother_.setTarget(0.0f);
        shared.stopRequested.store(false, std::memory_order_release);
    }

    // Check for note events
    int noteOn = shared.noteOnCounter.load(std::memory_order_acquire);
    if (noteOn != lastNoteOn_)
    {
        lastNoteOn_ = noteOn;
        stopped_ = false;
        baseFreq_ = params_.frequency;
        porta_.setTarget(baseFreq_);
        // Set gain immediately — envelope handles amplitude shaping.
        // Ramping gain per-note caused clicks from 0→1 transients.
        gainSmoother_.setValue(1.0f);

        if (params_.envelopeEnabled)
        {
            env_.setAttack(params_.attack);
            env_.setDecay(params_.decay);
            env_.setSustain(params_.sustain);
            env_.setRelease(params_.release);
            env_.noteOn();
        }

        // Pitch envelope
        if (params_.pitchEnvEnabled)
        {
            pitchEnv_.setDecay(params_.pitchEnvDecay);
            pitchEnv_.trigger(1.0f);
        }

        // Function generator: one-shot mode fires on note-on.  Cycle mode
        // is free-running (started in applyPendingState), so ignore noteOn.
        if (params_.fgTarget != FgTarget::Off && !params_.fgCycle)
            fg_.trigger();

        // FM synth note on
        if (params_.source == SourceType::FM)
        {
            fm_.setAlgorithm(params_.fmAlgorithm);
            for (int i = 0; i < 4; ++i)
            {
                fm_.setRatio(i, params_.fmRatios[i]);
                fm_.setLevel(i, params_.fmLevels[i]);
                fm_.setFeedback(i, params_.fmFeedback[i]);
            }
            fm_.noteOn(baseFreq_);
        }

        // DXFMSynth note on — per-op ratio/level/feedback are already
        // pushed in applyPendingState above; here we just trigger the env.
        if (params_.source == SourceType::DXFM)
            dxfm_.noteOn(baseFreq_);

        // MatrixFM: pitch is pushed every sample in process() (portamento,
        // LFO / FG pitch, pitch envelope), and the note starts there too,
        // after the new note's frequency (see the source switch).
        if (params_.source == SourceType::MatrixFM)
            mfmPendingVelocity_ = 1.0f;

        // Karplus-Strong: re-pluck on note-on. Pitch/decay/damping/exciter
        // are also applied per-sample inside process() (for modulation), but
        // pluck() takes the exciter level and sizes its DC correction to the
        // line as they stand, so the new note's values go in first.
        if (params_.source == SourceType::KarplusStrong)
            pluckKarplus(baseFreq_);

        // Modal resonator: strike on every note-on so each note rings the
        // bell.  Per-note params are pushed into the modal source from the
        // audio loop below.
        if (params_.source == SourceType::Modal)
            modal_.strike(1.0f);

        // BowedString: engage the bow on note-on at the configured velocity.
        // The note-off handler will release it.
        if (params_.source == SourceType::Bowed)
            bowed_.setBowVelocity(params_.bowedVelocity);

        // LowPassGateVoice: fire the vactrol envelope on every note-on.
        // No note-off — the LPG decay IS the gate.
        if (params_.source == SourceType::Ping)
            ping_.ping(1.0f);
    }

    int noteOff = shared.noteOffCounter.load(std::memory_order_acquire);
    if (noteOff != lastNoteOff_)
    {
        lastNoteOff_ = noteOff;
        releaseVoices();
    }

    // --- Sequencer ---
    if (shared.seqReady.load(std::memory_order_acquire))
    {
        seq_ = shared.seqStaging;
        shared.seqReady.store(false, std::memory_order_release);

        if (seq_.running && seq_.numSteps > 0)
        {
            seqStep_ = 0;
            seqSampleCounter_ = 0;
            seqSamplesPerStep_ = static_cast<int>(sampleRate_ * 60.0f / seq_.bpm);
            seqGateSamples_ = seqSamplesPerStep_ * static_cast<int>(seq_.gatePercent) / 100;
            seqGateOpen_ = false;

            // Trigger first step immediately
            float freq = seq_.frequencies[0];
            if (freq > 0.0f)
            {
                params_.frequency = freq;
                stopped_ = false;
                baseFreq_ = freq;
                porta_.setTarget(freq);
                seqVelocity_ = seq_.velocities[0] > 0.0f ? seq_.velocities[0] : 1.0f;
                gainSmoother_.setValue(seqVelocity_);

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
                if (params_.fgTarget != FgTarget::Off && !params_.fgCycle)
                    fg_.trigger();
                if (params_.source == SourceType::FM)
                    fm_.noteOn(freq);
                if (params_.source == SourceType::DXFM)
                    dxfm_.noteOn(freq, seqVelocity_);
                if (params_.source == SourceType::MatrixFM)
                    mfmPendingVelocity_ = seqVelocity_;
                if (params_.source == SourceType::KarplusStrong)
                    pluckKarplus(freq);
                if (params_.source == SourceType::Modal)
                    modal_.strike(seqVelocity_);
                if (params_.source == SourceType::Bowed)
                    bowed_.setBowVelocity(params_.bowedVelocity);
                if (params_.source == SourceType::Ping)
                    ping_.ping(seqVelocity_);
                seqGateOpen_ = true;
            }
        }
        else
        {
            seq_.running = false;
            if (seqGateOpen_)
            {
                releaseVoices();
                seqGateOpen_ = false;
            }
        }
    }
}

// Every note-off path (key release, stop, sequencer gate-off, rest and
// stop) goes through here, so a source with a release of its own is
// released on all of them.  The BowedString's loop rings out under its
// damping once the bow lifts; the LowPassGateVoice has no note-off (its
// decay is the gate).
void AudioEngine::releaseVoices()
{
    env_.noteOff();
    fm_.noteOff();
    dxfm_.noteOff();
    mfm_.noteOff();
    if (params_.source == SourceType::Bowed)
        bowed_.setBowVelocity(0.0f);
}

void AudioEngine::pluckKarplus(float freq)
{
    karplus_.setFrequency(freq);
    karplus_.setDecay(params_.ksDecay);
    karplus_.setDamping(params_.ksDamping);
    karplus_.setExciter(params_.ksExciter);
    karplus_.setExciterTone(params_.ksTone);
    karplus_.pluck();
}

void AudioEngine::advanceSequencer()
{
    if (!seq_.running || seq_.numSteps <= 0) return;

    // Gate off at gate percent of step
    if (seqGateOpen_ && seqSampleCounter_ >= seqGateSamples_)
    {
        releaseVoices();
        // When envelope is on, the ADSR release handles the fade —
        // don't ramp gain to avoid direction-change clicks.
        // When envelope is off, the gain smoother is the only amplitude
        // control, so it must ramp down on gate-off.
        if (!params_.envelopeEnabled)
            gainSmoother_.setTarget(0.0f);
        seqGateOpen_ = false;
    }

    ++seqSampleCounter_;
    if (seqSampleCounter_ < seqSamplesPerStep_) return;

    // Advance to next step
    seqSampleCounter_ = 0;
    seqStep_ = (seqStep_ + 1) % seq_.numSteps;

    float freq = seq_.frequencies[seqStep_];
    if (freq > 0.0f)
    {
        params_.frequency = freq;
        stopped_ = false;
        baseFreq_ = freq;
        porta_.setTarget(freq);
        seqVelocity_ = seq_.velocities[seqStep_] > 0.0f ? seq_.velocities[seqStep_] : 1.0f;
        // With envelope: set gain immediately (ADSR retrigger fade handles
        // the transition). Without envelope: ramp to avoid gain-step clicks.
        if (params_.envelopeEnabled)
            gainSmoother_.setValue(seqVelocity_);
        else
            gainSmoother_.setTarget(seqVelocity_);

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
        if (params_.fgTarget != FgTarget::Off && !params_.fgCycle)
            fg_.trigger();
        if (params_.source == SourceType::FM)
            fm_.noteOn(freq);
        if (params_.source == SourceType::DXFM)
            dxfm_.noteOn(freq, seqVelocity_);
        if (params_.source == SourceType::MatrixFM)
            mfmPendingVelocity_ = seqVelocity_;
        if (params_.source == SourceType::KarplusStrong)
            pluckKarplus(freq);
        if (params_.source == SourceType::Modal)
            modal_.strike(seqVelocity_);
        if (params_.source == SourceType::Bowed)
            bowed_.setBowVelocity(params_.bowedVelocity);
        if (params_.source == SourceType::Ping)
            ping_.ping(seqVelocity_);
        seqGateOpen_ = true;
    }
    else
    {
        // Rest: let envelope release naturally
        releaseVoices();
        if (!params_.envelopeEnabled)
            gainSmoother_.setTarget(0.0f);
        seqGateOpen_ = false;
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

std::pair<float, float> AudioEngine::process()
{
    advanceSequencer();

    float gain = gainSmoother_.process();

    if (gain < 0.0001f && params_.source == SourceType::None)
    {
        // Fully faded out, safe to reset
    if (!delayCleared_)
    {
        delay_.reset();
        tapeDelay_.reset();
        comb_.reset();
        lfo_.reset();
        fg_.reset();
        granular_.reset();
        chorus_.reset();
        phaser_.reset();
        delayCleared_ = true;
        }
        bank_.advance(); // the swap crossfade runs on whatever is playing
        return { 0.0f, 0.0f };
    }
    delayCleared_ = false;

    // --- Portamento ---
    // Minimum 3ms glide for sequencer retriggers to avoid clicks
    // from abrupt frequency changes through resonant filters.
    float portaTime = params_.portaTime;
    if (seq_.running && portaTime < 0.003f)
        portaTime = 0.003f;
    porta_.setTime(portaTime);
    porta_.setTarget(params_.frequency);
    float freq = porta_.process();

    // --- Pitch envelope (kick/perc sweep) ---
    if (params_.pitchEnvEnabled)
    {
        float pitchMod = pitchEnv_.process() * params_.pitchEnvAmount;
        freq *= std::pow(2.0f, pitchMod / 12.0f);
    }

    // --- LFO modulation ---
    float lfoVal = 0.0f;
    if (params_.lfoTarget != LfoTarget::Off)
    {
        lfo_.setRate(params_.lfoRate);

        switch (params_.lfoWaveform)
        {
            case LfoWaveform::Sine:          lfo_.setWaveform(LFO::Waveform::Sine); break;
            case LfoWaveform::Triangle:      lfo_.setWaveform(LFO::Waveform::Triangle); break;
            case LfoWaveform::Square:        lfo_.setWaveform(LFO::Waveform::Square); break;
            case LfoWaveform::Saw:           lfo_.setWaveform(LFO::Waveform::Saw); break;
            case LfoWaveform::SampleAndHold: lfo_.setWaveform(LFO::Waveform::SampleAndHold); break;
        }

        lfo_.setPolarity(LFO::Polarity::Bipolar);
        lfoVal = lfo_.process();

        if (params_.lfoTarget == LfoTarget::Pitch)
            freq *= std::pow(2.0f, lfoVal * params_.lfoDepth / 1200.0f); // depth in cents
    }

    // --- Function generator modulation (West Coast Contour) ---
    // FG output is unipolar [0, 1]; depth in cents for pitch/filter targets.
    float fgVal = 0.0f;
    if (params_.fgTarget != FgTarget::Off)
    {
        fgVal = fg_.process();
        if (params_.fgTarget == FgTarget::Pitch)
            freq *= std::pow(2.0f, fgVal * params_.fgDepth / 1200.0f);
    }

    // --- Source ---
    float sample = 0.0f;

    switch (params_.source)
    {
        case SourceType::Oscillator:
            osc_.setFrequency(freq);
            sample = osc_.process(params_.oscWaveform == OscWaveform::Saw ? 1.0f : 0.0f);
            break;

        case SourceType::Wavetable:
            wt_.setFrequency(freq);
            sample = wt_.process();
            break;

        case SourceType::Noise:
            sample = noise_.process();
            break;

        case SourceType::FM:
            sample = fm_.process();
            break;

        case SourceType::Unison:
            unison_.setFrequency(freq);
            unison_.setVoiceCount(params_.unisonVoices);
            unison_.setDetune(params_.unisonDetune);
            sample = unison_.process(params_.oscWaveform == OscWaveform::Saw ? 1.0f : 0.0f);
            break;

        case SourceType::KarplusStrong:
            // Setters are modulation-safe and cheap; sync them every sample
            // so LFO / FG / pitch-env modulations on `freq` track in tune.
            karplus_.setFrequency(freq);
            karplus_.setDecay(params_.ksDecay);
            karplus_.setDamping(params_.ksDamping);
            karplus_.setExciter(params_.ksExciter);
            karplus_.setExciterTone(params_.ksTone);
            sample = karplus_.process();
            break;

        case SourceType::Modal:
            // setFundamental recomputes every partial's BP coefficient, so
            // it's the one parameter that's expensive per sample.  We still
            // push it each sample because pitch can be modulated (LFO / FG /
            // pitch-env / portamento) — the cost is amortised across whatever
            // the bell sequence demands.  Count / decay / inharmonicity are
            // applied at block boundary (applyPendingState) instead.
            modal_.setFundamental(freq);
            sample = modal_.process();
            break;

        case SourceType::Harmonic:
            // setFrequency short-circuits when the value hasn't moved, so
            // per-sample calls under modulation are cheap.  Bands / count
            // are block-rate (applyPendingState).
            harmonic_.setFrequency(freq);
            sample = harmonic_.process();
            break;

        case SourceType::Bowed:
            // setFrequency short-circuits on no-op; a real pitch change
            // recomputes both segment lengths, the nut fraction and the
            // bridge gain.  Pressure / position / damping are block-rate.
            bowed_.setFrequency(freq);
            sample = bowed_.process();
            break;

        case SourceType::Ping:
            // Carrier-frequency setter is cheap (Oscillator); LPG runs
            // the envelope and filter coefficient recompute.  Block-rate
            // tone / damping / brightness applied in applyPendingState.
            ping_.setFrequency(freq);
            sample = ping_.process();
            break;

        case SourceType::HarmonicWt:
            harmwt_.setFrequency(freq);
            sample = harmwt_.process();
            break;

        case SourceType::MultiShape:
        case SourceType::Bank:
            // Both table sources are read statelessly (readAt) on the
            // engine's own phases, so phase modulation and hard sync work
            // the same on either.  Shape / frame position are block-rate.
            sample = processTableSource(freq);
            break;

        case SourceType::DXFM:
            // Pitch is set only by noteOn (note / sequencer step):
            // portamento, LFO / FG pitch and the pitch envelope do not reach
            // DXFMSynth.  Per-op ratios / levels / feedback are block-rate
            // (applyPendingState above).
            sample = dxfm_.process();
            break;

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
            sample = mfm_.process();
            break;

        case SourceType::None:
            break;
    }
    // After this sample's bank reads (WavetableBank::advance contract); the
    // swap crossfade runs whatever source is playing.
    bank_.advance();

    // --- Filter (SVFilter — modulation-safe) ---
    // Filter runs before the envelope (standard subtractive: VCO → VCF → VCA).
    // This ensures the ADSR retrigger fade masks any filter state transients.
    if (params_.filterType != FilterType::Off)
    {
        float filterFreq = params_.filterFreq;

        // LFO → filter modulation
        if (params_.lfoTarget == LfoTarget::Filter)
            filterFreq *= std::pow(2.0f, lfoVal * params_.lfoDepth / 1200.0f);

        // Function generator → filter modulation
        if (params_.fgTarget == FgTarget::Filter)
            filterFreq *= std::pow(2.0f, fgVal * params_.fgDepth / 1200.0f);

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
    if (params_.formantEnabled && !formantWasEnabled_)
        formant_.reset(); // no ringing left over from the last time it ran
    formantWasEnabled_ = params_.formantEnabled;
    if (params_.formantEnabled)
    {
        if (params_.formantMorph != formantMorph_)
        {
            formant_.setMorph(params_.formantMorph);
            formantMorph_ = params_.formantMorph;
        }
        if (params_.formantShift != formantShift_)
        {
            formant_.setShift(params_.formantShift);
            formantShift_ = params_.formantShift;
        }
        if (params_.formantResonance != formantResonance_)
        {
            formant_.setResonance(params_.formantResonance);
            formantResonance_ = params_.formantResonance;
        }
        formant_.setMix(params_.formantMix);
        sample = formant_.process(sample);
    }

    // --- Envelope (VCA — after filter so retrigger fade masks filter transients) ---
    if (params_.envelopeEnabled)
    {
        float envVal = env_.process();
        sample *= envVal;
    }

    // --- Compressor ---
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
    // Re-enabling starts from a clean detector (no boost or reduction
    // carried over from the last time it ran).
    if (params_.mbdEnabled && !mbdWasEnabled_)
        mbd_.reset();
    mbdWasEnabled_ = params_.mbdEnabled;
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
    if (params_.crushEnabled)
    {
        crush_.setBitDepth(params_.crushBits);
        crush_.setDownsampleRate(params_.crushRate);
        sample = crush_.process(sample);
    }

    // --- Saturation ---
    // Re-enabling an anti-aliased stage starts from clean state (no ADAA
    // step from the input it last saw, no stale halfband history).
    if (params_.satEnabled && !satWasEnabled_)
        satAa_.reset();
    satWasEnabled_ = params_.satEnabled;
    if (params_.foldEnabled && !foldWasEnabled_)
        wavefolder_.reset();
    foldWasEnabled_ = params_.foldEnabled;

    if (params_.satEnabled)
    {
        if (params_.satAntialias == 0)
        {
            satAa_.setAntialiasing(Antialiasing::Off); // resets on change
            sample = Saturation::tanhDrive(sample, params_.satDrive);
        }
        else
        {
            satAa_.setAntialiasing(params_.satAntialias == 2 ? Antialiasing::Adaa2x
                                                              : Antialiasing::Adaa);
            satAa_.setDrive(params_.satDrive);
            sample = satAa_.process(sample);
        }
    }

    // --- Wavefolder ---
    if (params_.foldEnabled)
    {
        wavefolder_.setAntialiasing(params_.foldAntialias == 2   ? Antialiasing::Adaa2x
                                    : params_.foldAntialias == 1 ? Antialiasing::Adaa
                                                                 : Antialiasing::Off);
        wavefolder_.setDrive(params_.foldDrive);
        wavefolder_.setMix(params_.foldMix);
        sample = wavefolder_.process(sample);
    }

    // --- Waveshaper (hard clip / asymmetric soft clip) ---
    // The bias goes in before the mode change and the reset on enable: both
    // decide from the bias in force whether a HardClip runs its DC blocker,
    // so a hard clip at bias 0 is the bare clamp whatever came before.
    const bool shapeEnabling = params_.shapeEnabled && !shapeWasEnabled_;
    shapeWasEnabled_ = params_.shapeEnabled;
    if (params_.shapeEnabled)
    {
        waveshaper_.setDrive(params_.shapeDrive);
        waveshaper_.setBias(params_.shapeBias);
        waveshaper_.setDeadZone(params_.shapeDeadZone);
        waveshaper_.setMode(params_.shapeMode == 1 ? Waveshaper::Mode::Asymmetric
                                                   : Waveshaper::Mode::HardClip);
        waveshaper_.setAntialiasing(params_.shapeAntialias == 2   ? Antialiasing::Adaa2x
                                    : params_.shapeAntialias == 1 ? Antialiasing::Adaa
                                                                  : Antialiasing::Off);
        if (shapeEnabling)
            waveshaper_.reset();
        sample = waveshaper_.process(sample);
    }

    // --- Distortion (overdrive / fuzz) ---
    if (params_.distEnabled && !distWasEnabled_)
        distortion_.reset();
    distWasEnabled_ = params_.distEnabled;
    if (params_.distEnabled)
    {
        // Every setter with transcendental work (drive, bias, tight, tone,
        // recovery, level) returns early on an unchanged value.
        distortion_.setMode(params_.distMode == 1 ? Distortion::Mode::Fuzz : Distortion::Mode::Overdrive);
        distortion_.setAntialiasing(params_.distAntialias == 2   ? Antialiasing::Adaa2x
                                    : params_.distAntialias == 1 ? Antialiasing::Adaa
                                                                 : Antialiasing::Off);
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

    // --- Crossover (band solo) ---
    if (params_.xoverEnabled && !xoverWasEnabled_)
        crossover_.reset();
    xoverWasEnabled_ = params_.xoverEnabled;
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

    // --- Chorus (multi-voice detune) ---
    // Positioned before delay-based effects so the chorus width is preserved
    // as the delay/reverb tail spreads it out spatially.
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

    // --- Delay ---
    if (params_.delayEnabled)
    {
        delay_.setDelay(params_.delayTime);
        delay_.setFeedback(params_.delayFeedback);
        delay_.setMix(0.5f);
        sample = delay_.process(sample);
    }

    // Stereo is carried as mid (`sample`, which every mono effect keeps
    // processing) plus `side`, created by a stereo TapeDelay and passed
    // through to the stereo reverb / output.  With the delay in mono the
    // side stays 0 and L = R = the former mono output.
    float side = 0.0f;

    // --- TapeDelay ---
    if (params_.tapeDelayEnabled)
    {
        tapeDelay_.setDelay(params_.tapeDelayTime);
        tapeDelay_.setFeedback(params_.tapeDelayFeedback);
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
    if (params_.allpassEnabled)
    {
        allpass_.setDelay(params_.allpassDelay);
        allpass_.setFeedback(params_.allpassFeedback);
        sample = allpass_.process(sample);
    }

    // --- Looper (FeedbackBuffer) ---
    {
        looper_.setFeedback(params_.loopFeedback);
        looper_.setMix(params_.loopMix);
        sample = looper_.process(sample);
        const auto mode = looper_.getMode();
        if (mode == FeedbackBuffer::Mode::Playing || mode == FeedbackBuffer::Mode::Overdub)
            side *= 1.0f - std::clamp(params_.loopMix, 0.0f, 1.0f);
    }

    // --- Granular (ring-buffer grain cloud) ---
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
        granular_.setSos(params_.granularSos);
        granular_.setPlaybackDirection(params_.granularReverse);
        granular_.setSeed(params_.granularSeed);
        granular_.writeSample(sample);
        const float wet = granular_.process();
        sample = sample * (1.0f - params_.granularMix) + wet * params_.granularMix;
        side *= 1.0f - params_.granularMix;
    }

    // --- Reverb (stereo out; the dry side passes at the dry gain) ---
    float left = sample + side;
    float right = sample - side;
    if (params_.reverbType != ReverbType::Off)
    {
        std::pair<float, float> out{ sample, sample };
        switch (params_.reverbType)
        {
            case ReverbType::Room:
            {
                reverb_.setSize(params_.reverbSize);
                reverb_.setDamp(params_.reverbDamp);
                reverb_.setMix(params_.reverbMix);
                reverb_.setFreeze(params_.reverbFreeze);
                out = reverb_.process(sample);
                break;
            }
            case ReverbType::Hall:
            {
                hallReverb_.setSize(params_.reverbSize);
                hallReverb_.setDamp(params_.reverbDamp);
                hallReverb_.setPreDelay(params_.reverbPreDelay);
                hallReverb_.setModDepth(params_.reverbModDepth);
                hallReverb_.setModRate(params_.reverbModRate);
                hallReverb_.setMix(params_.reverbMix);
                hallReverb_.setFreeze(params_.reverbFreeze);
                out = hallReverb_.process(sample);
                break;
            }
            case ReverbType::Shimmer:
            {
                shimmerReverb_.setSize(params_.reverbSize);
                shimmerReverb_.setDamp(params_.reverbDamp);
                shimmerReverb_.setShimmer(params_.reverbShimmer);
                shimmerReverb_.setPreDelay(params_.reverbPreDelay);
                shimmerReverb_.setModDepth(params_.reverbModDepth);
                shimmerReverb_.setModRate(params_.reverbModRate);
                shimmerReverb_.setMode(params_.reverbShimmerMode == ShimmerMode::Input
                                           ? ShimmerReverb::Mode::Input
                                           : ShimmerReverb::Mode::Feedback);
                for (int v = 0; v < 2; ++v)
                {
                    shimmerReverb_.setVoicePitch(v, params_.reverbVoicePitch[v]);
                    shimmerReverb_.setVoiceLevel(v, params_.reverbVoiceLevel[v]);
                }
                shimmerReverb_.setMix(params_.reverbMix);
                shimmerReverb_.setFreeze(params_.reverbFreeze);
                out = shimmerReverb_.process(sample);
                break;
            }
            case ReverbType::Spring:
            {
                springReverb_.setSize(params_.reverbSize);
                springReverb_.setDamp(params_.reverbDamp);
                springReverb_.setPreDelay(params_.reverbPreDelay);
                springReverb_.setModDepth(params_.reverbModDepth);
                springReverb_.setModRate(params_.reverbModRate);
                springReverb_.setMix(params_.reverbMix);
                springReverb_.setFreeze(params_.reverbFreeze);
                out = springReverb_.process(sample);
                break;
            }
            default: break;
        }
        // The reverbs clamp their mix; the dry side must use the same value.
        const float drySide = side * (1.0f - std::clamp(params_.reverbMix, 0.0f, 1.0f));
        left = out.first + drySide;
        right = out.second - drySide;
    }

    // --- LFO → Volume ---
    float level = 1.0f;
    if (params_.lfoTarget == LfoTarget::Volume)
        level *= 1.0f + lfoVal * params_.lfoDepth * 0.01f;

    // --- Function generator → Volume ---
    if (params_.fgTarget == FgTarget::Volume)
        level *= 1.0f + fgVal * params_.fgDepth * 0.01f;

    // --- Master volume with gain smoothing ---
    level *= params_.volume * gain;

    // --- Soft clip: avoid hard discontinuity from resonant filter peaks ---
    // PeakLimiter on master handles final brickwall.
    return { Saturation::tanhDrive(left * level, 1.0f),
             Saturation::tanhDrive(right * level, 1.0f) };
}

}} // namespace ideath::repl
