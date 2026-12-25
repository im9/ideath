#include "CommandParser.h"
#include "NoteUtils.h"
#include "Presets.h"
#include <ideath/Waveshaper.h>
#include <ideath/Distortion.h>
#include <ideath/FormantFilter.h>
#include <sstream>
#include <vector>
#include <iostream>
#include <cctype>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <random>

namespace ideath { namespace repl {

static std::vector<std::string> tokenize(const std::string& line)
{
    std::vector<std::string> tokens;
    std::istringstream iss(line);
    std::string token;
    while (iss >> token)
        tokens.push_back(token);
    return tokens;
}

/// A number, or `fallback` for anything else.  "nan" and "inf" parse as
/// floats but are not settings: they get the fallback too.
static float parseFloat(const std::string& s, float fallback)
{
    try
    {
        const float v = std::stof(s);
        return std::isfinite(v) ? v : fallback;
    }
    catch (...) { return fallback; }
}

/// "a/b" as a ratio (e.g. 1/16), else a plain float.
static float parseRatio(const std::string& s, float fallback)
{
    const auto slash = s.find('/');
    if (slash == std::string::npos) return parseFloat(s, fallback);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float num = parseFloat(s.substr(0, slash), nan);
    const float den = parseFloat(s.substr(slash + 1), nan);
    const float ratio = num / den;
    return den > 0.0f && std::isfinite(ratio) ? ratio : fallback;
}

// Sequencer tempo range.  20 BPM is the floor `seq <notes> [bpm]` already
// used to tell a tempo from a note; 999 BPM (a step every 60 ms, 2649
// samples at 44.1 kHz) is past any musical tempo.  Unclamped, `seq bpm 0`
// made the engine's samples-per-step sr·60/0 = inf, converted to int.
static constexpr float kMinBpm = 20.0f;
static constexpr float kMaxBpm = 999.0f;

static int parseInt(const std::string& s, int fallback)
{
    try { return std::stoi(s); }
    catch (...) { return fallback; }
}

void printHelp()
{
    std::cout << R"(
ideath REPL commands:
  osc <saw|square> <freq>       Oscillator source
  wt <square|saw|tri|sine> <freq>  Wavetable source (Game Boy 4-bit, chiptune)
  multiwt <shape|pos> <freq>    MultiShapeWavetable source (multi-
                                shape band-limited engine, mipmap anti-aliased).
                                Shape names: sine, square, saw, tri, pulse, super,
                                metal, spec, formA, formO. Numeric arg = morph
                                position 0-9 (fractional crossfades between shapes).
  multiwt xfade <on|off>        Crossfade between mipmap levels (no spectral
                                step when the pitch sweeps across a level).
  harmwt <morph> <freq>         HarmonicWavetable source: 128 tables with 1-128
                                harmonics at 1/h. Morph 0-1: sine -> saw-like.
                                Not band-limited by pitch: harmonics above
                                Nyquist alias (high morph on high notes).
  bank <harm|drawn> [freq]      WavetableBank source, 8 frames. harm: harmonic
                                frames, sine-like -> saw; drawn: 2048-sample
                                frames, phase-distorted sine (smooth -> sharp).
                                Re-sending rebuilds on the audio thread while
                                the old bank plays, then crossfades (10 ms).
  bankpos <pos>                 Frame position 0-7 (fractional = crossfade).
  tpm <index> [ratio]           Phase modulation of the table sources (multiwt,
                                bank): sine at ratio x note freq (default 1),
                                peak deviation <index> radians (0 = off; above
                                1 at ratio 1 the read runs through zero).
  tsync <ratio|off>             Hard sync of the table sources (0 = off): table at
                                ratio (1-16) x the note freq, reset by a master
                                at the note freq; resets corrected (PolyBLEP
                                step + PolyBLAMP slope).
  noise                         Noise source
  fm <algo> [ratios] [levels]   FM synth source (YM2612 chiptune, algo 0-7)
  dxfm <algo 1-32> [r1:l1 ... r6:l6]
                                DXFMSynth source (DX7-style, 32 algorithms,
                                6 operators). Left-to-right: OP1, OP2, ... OP6.
  dxfb <amount>                 Feedback amount for dxfm (algorithm's FB op only)
  mfm [freq] [r1 ... r6]        Matrix source (MatrixSynth6): 6 operators,
                                routing is a modulation matrix (any wiring,
                                loops too). Operators 1-6; op 1 is the only
                                carrier until mfout says otherwise; all are
                                sines (= MatrixFM) until mfkind / mfshape.
                                Matrix / outputs / levels glide 10 ms
                                (mfglide).
  mfmod <src> <dst> <amount>    Edge amount 0-1, mapped by dst's kind: tone
                                phase (1 = 4pi rad), noise centre deviation,
                                ring depth, fold / filter input gain.
                                src = dst is self-feedback (tone/ring/fold).
  mfmod clear                   Zero the whole matrix
  mfkind <op|all> <tone|noise|ring|fold|filter>
                                Operator kind (a sounding note keeps its
                                kinds; the change lands on the next note)
  mfshape <op|all> <0-1>        Wave shape: 0 sine, .33 tri, .67 saw, 1 square
  mfnoise <op> <width>          Noise band width / centre (0.01-4)
  mffold <op> <gain> [bias]     Fold gain 1-16, bias -1..1
  mffilt <op> <low|band|high> [res]
                                Filter mode and resonance 0-1 (Q 0.5-20);
                                cutoff = op ratio x base frequency
  mfloop <op|all> <on|off>      Loop the op envelope (A->D) while held: an LFO
  mfpenv <op|all> <ratio> [fall_s]
                                Op pitch envelope: start ratio (1 = off,
                                1/16-16), 60 dB fall time (default 0.05 s)
  mfout <o1> [o2 ... o6]        How much of each op is heard (0-1; 0 =
                                modulator only)
  mfop <op> <ratio> [cents] [level]
                                Op frequency ratio (0.5-32), detune, level 0-1
  mfenv <op|all> <A> <D> <S> <R>  Op ADSR (seconds, each ≤ 30; sustain 0-1)
  mfvel <op|all> <sens>         Op velocity sensitivity 0-1 (next note)
  mfglide <seconds>             Glide time of live changes (0-30 s, default
                                0.01): matrix, outputs, levels, shape, fold,
                                filter; ratios / detunes with mfglide ratio on
  mfglide ratio <on|off>        Ratio / detune changes glide in octaves
  mfglide freq <seconds>        Base frequency glide in octaves (0 = at once)
  mfreset <on|off>              Reset op phases on every note (default on)
  mfos <on|off>                 2x oversampling (less alias for high index /
                                ratio; 11-sample delay; taken when silent)
  unison <saw|square> <freq> [voices] [detune_cents]
                                Unison oscillator source
  pluck [freq] [decay] [damp] [exciter] [tone]
                                Karplus-Strong plucked string source
                                (tone 0 soft finger, 0.5 raw, 1 hard pick)
  modal <fund> [partials] [decay] [inharm]
                                Bell engine (struck on note-on / seq step).
                                fund Hz, partials 1-16, decay sec, inharm 0-1.
  partialgain <idx> <value>     Modal per-partial output gain (Rings-style
                                Position knob). idx 0-15, value 0-4.
                                Default 1.0. gain=0 mutes idx audibly but
                                preserves its BP state.
  harmonic <fund> [low] [mid] [high] [shape] [partials]
                                Additive engine (Plaits-style sum of sines).
                                fund Hz, band levels 0-1 (LOW=harm 1-3,
                                MID=4-7, HIGH=8-32), shape 0-1 within-band
                                taper, partials 1-32 (CPU cap).
  bowed <fund> [pressure] [position] [damping]
                                Bowed-string physical model (continuous-
                                excitation, sibling of pluck). fund Hz,
                                pressure 0-1 (relative to bow speed; prints
                                the minimum that speaks), position 0.02-0.45
                                (bow distance from the bridge), damping 0-1
                                (ring-out 10 s at 0, 1 s at 1; darker).
                                Bow engages on note-on, releases on note-off.
  ping <fund> [tone] [damping] [brightness]
                                West Coast Low-Pass Gate (Buchla 292-style)
                                + saw/square carrier. fund Hz, tone 0-1
                                (0=square, 1=saw), damping 0-1 (LPG fall
                                80 ms → 600 ms), brightness 0-1 (peak
                                cutoff 50 Hz → 6 kHz). Re-pinged on every
                                note-on / sequencer step.
  filter <lp|hp|bp> <freq> <Q>  SVFilter (or "filter off")
  formant <morph> [shift] [res] [mix]
                                Formant filter: morph 0-10 (A E I O U ʊ ʌ æ ɛ
                                ɪ ɝ, fractions interpolate neighbours), shift
                                -12..12 st (all formants × 2^(s/12)), res 0-1,
                                mix 0-1. "formant shift <st>" alone keeps the
                                rest. (or "formant off")
  crush <bits> <rate>           BitCrusher (or "crush off")
  sat <drive> [off|adaa|2x]     Saturation, optional anti-aliasing (or "sat off")
  fold <drive> [mix] [off|adaa|2x]  Wavefolder, optional anti-aliasing (or "fold off")
  shape <hard|asym> [drive] [bias] [deadzone] [off|adaa|2x]
                                Waveshaper: hard clip or asymmetric soft clip
                                (drive 1-64, bias -1..1 = per-side ceilings,
                                even harmonics; dead zone 0-1; 5 Hz DC
                                blocker on asym and on a biased hard clip).
                                (or "shape off")
  dist <od|fuzz>                Distortion preset (voiced: tight, tone, bloom,
                                sag, starve). "dist off" to disable
  dist <param> <value...>       drive <dB 0-36> | bias <-1..1> |
                                tight <Hz> <dB 0-24> | tone <Hz> |
                                bloom <0-1> [recovery_s] | sag <dB 0-12> |
                                starve <0-1> | level <dB> | mix <0-1> |
                                aa <off|adaa|2x>
  xover <low|mid|high|sum> [lowHz] [highHz]
                                LR4 crossover, hear one band (sum = allpass,
                                flat). "xover bands <2|3>", "xover off"
  delay <time> <feedback>       Delay line (or "delay off")
  tape <time> <feedback> [wowDepth] [wowRate] [flutterDepth] [flutterRate] [lp] [hp] [drive]
                                Tape delay (or "tape off")
  tape stereo <mono|offset|pingpong> [offset_sec]
                                Stereo repeats: offset = right side later
                                (0-0.05 s), pingpong = echoes alternate L/R
  tape diffusion <0-1>          Smear each repeat (in-loop allpasses)
  tape sat <on|off>             off = clean digital repeats (no tanh)
  comb <time> <feedback> [damp] [mix]
                                Comb filter / resonator (or "comb off")
  allpass <time> <g>            Schroeder allpass diffusor (or "allpass off")
  chorus <rate> <depth_ms> [voices] [spread] [feedback] [mix]
                                Multi-voice bucket-brigade chorus. voices 1-8,
                                spread/feedback/mix 0-1 (feedback bipolar).
                                Negative feedback + tiny depth = flanger tone.
                                (or "chorus off")
  phaser <rate> <depth> [stages] [center_hz] [feedback] [mix]
                                Serial first-order allpass phaser. stages 2-8
                                (even preferred), depth 0-1 (± octaves around
                                centre), feedback ±0.95 (tanh-limited). Notches
                                sit at ~0.414·centre and ~2.414·centre for the
                                default 4-stage cascade. (or "phaser off")
  granular <rate> <size> [pitchSpread] [scatter] [mix] [pitchOffset]
                                Granular cloud (or "granular off")
  granular freeze [on|off]      Freeze granular ring buffer
  granular sos <0-1>            Overdub amount (0 overwrite, 1 keep buffer)
  granular reverse [on|off]     Launch grains reading backwards
  granular seed <n>             Grain RNG seed (32-bit unsigned)
  granular keepphase [on|off]   Rate changes keep the spawn phase
  loop <rec|stop|play|dub|off>  Looper (record, overdub, play)
  comp <thresh> <ratio> [attack] [release] [makeup]  Compressor (or "comp off")
  mbd <on|off>                  Multiband upward/downward compression
  mbd depth <0-1>               Wet/dry (dry = the crossover's band sum)
  mbd time <0.1-10>             Scales RMS window, attack and release
  mbd xover <lowHz> <highHz>    Split frequencies (default 200 / 2000)
  mbd <low|mid|high|all> down <thresh> [ratio]
                                Downward above thresh (default -12 dB, 4:1)
  mbd <low|mid|high|all> up <thresh> [ratio] [cap] [floor]
                                Upward below thresh (default -40 dB, 4:1,
                                cap 21.4 dB, no boost under -90 dBFS)
  mbd <low|mid|high|all> ar <attack> <release>   Gain attack / release (s)
  mbd <low|mid|high|all> gain <dB>               Band output gain
  reverb <room|hall|shimmer|spring> [params]  Reverb (or "reverb off")
  reverb predelay <sec>         Hall/shimmer/spring pre-delay (0-0.12)
  reverb mod <depth> [rate]     Hall/shimmer/spring modulation (depth 0-1,
                                rate 0.05-5 Hz); depth also detunes the
                                shimmer voices
  reverb voice <1|2> <st> [lvl] Shimmer voice interval (-24..+24) and level
  reverb mode <feedback|input>  Shimmer: regenerate in the tank, or shift once
  lfo <sine|tri|square|saw|sh> <rate> <pitch|filter|vol> <depth>
                                LFO modulation (or "lfo off")
  fg <rise> <fall> <curve> <oneshot|cycle> <pitch|filter|vol> <depth>
                                West Coast function generator (or "fg off").
                                Depth in cents for pitch/filter, percent for vol.
  env <A> <D> <S> <R>          Set ADSR envelope (or "env off")
  penv <semitones> <decay>    Pitch envelope (or "penv off")
  note <C4|freq>               Trigger note (with envelope if set)
  release                      Release note
  seq <notes...> [bpm]         Step sequencer (e.g. seq C4 E4 G4! 120)
  seq bpm <bpm>                Change sequencer tempo
  seq gate <percent>           Gate length (1-100, default 80)
  seq reverse                  Reverse pattern
  seq shuffle                  Shuffle pattern
  seq rotate [n]               Rotate pattern by n steps (default 1)
  seq stop                     Stop sequencer
  preset <name>                Load voice preset (or "preset list")
  limiter <threshold_dB>       Set limiter threshold (or "limiter off")
  scope                        Show oscilloscope snapshot (Braille)
  scope on                     Auto-refresh scope (every 500ms)
  scope off                    Stop scope
  track <n>                    Switch active track (1-8)
  track <n> mute|solo|vol <v>  Track mixing controls
  porta <time>                 Portamento time in seconds
  vol <0.0-1.0>                Master volume
  stop                         Silence and reset
  help                         Show this message
  quit / exit                  Exit
)" << std::endl;
}

namespace {
// "off" → 0, "adaa" → 1, "2x" → 2, anything else → −1.
int parseAntialias(const std::string& word)
{
    if (word == "off")  return 0;
    if (word == "adaa") return 1;
    if (word == "2x")   return 2;
    return -1;
}
} // namespace

bool parseCommand(const std::string& line, SharedState& shared)
{
    auto tokens = tokenize(line);
    if (tokens.empty()) return true;

    const auto& cmd = tokens[0];

    if (cmd == "quit" || cmd == "exit")
        return false;

    if (cmd == "help")
    {
        printHelp();
        return true;
    }

    if (cmd == "osc")
    {
        shared.staging.source = SourceType::Oscillator;
        if (tokens.size() > 1)
        {
            if (tokens[1] == "saw") shared.staging.oscWaveform = OscWaveform::Saw;
            else if (tokens[1] == "square") shared.staging.oscWaveform = OscWaveform::Square;
        }
        if (tokens.size() > 2)
            shared.staging.frequency = parseFloat(tokens[2], 440.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "wt")
    {
        shared.staging.source = SourceType::Wavetable;
        if (tokens.size() > 1)
        {
            if (tokens[1] == "square") shared.staging.wtShape = WtShape::Square;
            else if (tokens[1] == "saw") shared.staging.wtShape = WtShape::Saw;
            else if (tokens[1] == "tri") shared.staging.wtShape = WtShape::Triangle;
            else if (tokens[1] == "sine") shared.staging.wtShape = WtShape::Sine;
        }
        if (tokens.size() > 2)
            shared.staging.frequency = parseFloat(tokens[2], 440.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "multiwt")
    {
        // multiwt <shape_name | position> [freq]
        // Shape names map to MultiShapeWavetable::Shape enum positions.
        // Numeric arg → morph position (fractional crossfade between shapes).
        if (tokens.size() > 1 && tokens[1] == "xfade")
        {
            // multiwt xfade <on|off>: changes nothing else (not the source).
            if (tokens.size() < 3)
            {
                std::cout << "usage: multiwt xfade <on|off>  (now "
                          << (shared.staging.multiwtXfade ? "on" : "off") << ")" << std::endl;
                return true;
            }
            shared.staging.multiwtXfade = (tokens[2] == "on" || tokens[2] == "1");
            shared.paramsReady.store(true, std::memory_order_release);
            return true;
        }
        shared.staging.source = SourceType::MultiShape;
        if (tokens.size() > 1)
        {
            const std::string& a = tokens[1];
            float pos = -1.0f;
            if      (a == "sine")     pos = 0.0f;
            else if (a == "square")   pos = 1.0f;
            else if (a == "saw")      pos = 2.0f;
            else if (a == "tri")      pos = 3.0f;
            else if (a == "pulse")    pos = 4.0f;
            else if (a == "super")    pos = 5.0f;
            else if (a == "metal")    pos = 6.0f;
            else if (a == "spec")     pos = 7.0f;
            else if (a == "formA")    pos = 8.0f;
            else if (a == "formO")    pos = 9.0f;
            else                      pos = parseFloat(a, 0.0f); // numeric morph
            shared.staging.multiwtPosition = pos;
        }
        if (tokens.size() > 2)
            shared.staging.frequency = parseFloat(tokens[2], 440.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "harmwt")
    {
        // harmwt <morph 0-1> [freq]
        shared.staging.source = SourceType::HarmonicWt;
        if (tokens.size() > 1)
            shared.staging.harmwtMorph = std::clamp(parseFloat(tokens[1], 0.0f), 0.0f, 1.0f);
        if (tokens.size() > 2)
            shared.staging.frequency = parseFloat(tokens[2], 440.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "bank")
    {
        // bank <harm|drawn> [freq]: every call requests a rebuild.
        shared.staging.source = SourceType::Bank;
        if (tokens.size() > 1)
            shared.staging.bankPreset = (tokens[1] == "drawn") ? 1 : 0;
        if (tokens.size() > 2)
            shared.staging.frequency = parseFloat(tokens[2], 440.0f);
        ++shared.staging.bankRequest;
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "bankpos")
    {
        if (tokens.size() > 1)
            shared.staging.bankPosition = std::clamp(parseFloat(tokens[1], 0.0f), 0.0f, 7.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "tpm")
    {
        // tpm <index radians> [ratio]
        if (tokens.size() > 1)
            shared.staging.tablePmIndex = std::clamp(parseFloat(tokens[1], 0.0f), 0.0f, 25.0f);
        if (tokens.size() > 2)
            shared.staging.tablePmRatio = std::clamp(parseFloat(tokens[2], 1.0f), 0.01f, 16.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "tsync")
    {
        // tsync <ratio 1-16 | off>; 0 (or anything that does not parse as a
        // positive number) also turns it off.
        if (tokens.size() > 1)
        {
            const float r = (tokens[1] == "off") ? 0.0f : parseFloat(tokens[1], 0.0f);
            shared.staging.tableSyncRatio = (r > 0.0f) ? std::clamp(r, 1.0f, 16.0f) : 0.0f;
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "noise")
    {
        shared.staging.source = SourceType::Noise;
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "fm")
    {
        shared.staging.source = SourceType::FM;
        if (tokens.size() > 1)
            shared.staging.fmAlgorithm = parseInt(tokens[1], 0);
        // fm <algo> <r1:l1> <r2:l2> <r3:l3> <r4:l4>
        // e.g. fm 0 1:1 2:0.5 3:0.3 4:0.2
        for (size_t i = 2; i < tokens.size() && (i - 2) < 4; ++i)
        {
            int op = static_cast<int>(i - 2);
            // Parse ratio:level or just ratio
            auto colonPos = tokens[i].find(':');
            if (colonPos != std::string::npos)
            {
                shared.staging.fmRatios[op] = parseFloat(tokens[i].substr(0, colonPos), 1.0f);
                shared.staging.fmLevels[op] = parseFloat(tokens[i].substr(colonPos + 1), 1.0f);
            }
            else
            {
                shared.staging.fmRatios[op] = parseFloat(tokens[i], 1.0f);
            }
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "dxfm")
    {
        // dxfm <algo 1-32> [r1:l1] [r2:l2] ... [r6:l6]
        // Algorithm uses DX7 numbering (1-32) externally; stored internally
        // 0-indexed.  Operator order matches DX7 lingo (OP1..OP6 = op[5]..op[0]),
        // i.e. the first ratio:level slot maps to op[5] (typically a carrier).
        shared.staging.source = SourceType::DXFM;
        if (tokens.size() > 1)
        {
            int algoOneBased = parseInt(tokens[1], 32);
            int idx = std::clamp(algoOneBased - 1, 0, 31);
            shared.staging.dxfmAlgorithm = idx;
        }
        for (size_t i = 2; i < tokens.size() && (i - 2) < 6; ++i)
        {
            // op[5] corresponds to DX7 OP1, op[4] to OP2, ... — but the
            // command surfaces it left-to-right as the user types.  We map
            // tokens[i] for i=2 → op[5], i=3 → op[4], ..., i=7 → op[0].
            int op = 5 - static_cast<int>(i - 2);
            auto colonPos = tokens[i].find(':');
            if (colonPos != std::string::npos)
            {
                shared.staging.dxfmRatios[op] = parseFloat(tokens[i].substr(0, colonPos), 1.0f);
                shared.staging.dxfmLevels[op] = parseFloat(tokens[i].substr(colonPos + 1), 1.0f);
            }
            else
            {
                shared.staging.dxfmRatios[op] = parseFloat(tokens[i], 1.0f);
            }
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "dxfb")
    {
        // dxfb <amount 0-1>  — feedback for the DXFMSynth's algorithm-defined
        // feedback operator (only the FB op responds; others ignore it).
        if (tokens.size() > 1)
        {
            shared.staging.dxfmFeedback = std::clamp(parseFloat(tokens[1], 0.0f), 0.0f, 1.0f);
            shared.paramsReady.store(true, std::memory_order_release);
        }
        else
        {
            std::cout << "Usage: dxfb <amount 0-1>" << std::endl;
        }
        return true;
    }

    // --- MatrixFM ---------------------------------------------------------
    // Operators are 1-6 on the command line, 0-5 in VoiceParams.
    constexpr int kMfmOps = VoiceParams::kMfmOps;
    auto parseOp = [](const std::string& s) {
        const int op = parseInt(s, 0);
        return op >= 1 && op <= kMfmOps ? op - 1 : -1;
    };

    if (cmd == "mfm")
    {
        // mfm [freq] [r1 ... r6]
        shared.staging.source = SourceType::MatrixFM;
        if (tokens.size() > 1)
            shared.staging.frequency = parseFloat(tokens[1], shared.staging.frequency);
        for (size_t i = 2; i < tokens.size() && i - 2 < kMfmOps; ++i)
            shared.staging.mfmRatio[i - 2] = std::clamp(parseFloat(tokens[i], 1.0f),
                                                        MatrixSynth6::kMinRatio, MatrixSynth6::kMaxRatio);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfmod")
    {
        if (tokens.size() == 2 && tokens[1] == "clear")
        {
            for (auto& row : shared.staging.mfmMod)
                for (auto& m : row) m = 0.0f;
            shared.paramsReady.store(true, std::memory_order_release);
            return true;
        }
        const int src = tokens.size() > 3 ? parseOp(tokens[1]) : -1;
        const int dst = tokens.size() > 3 ? parseOp(tokens[2]) : -1;
        if (src < 0 || dst < 0)
        {
            std::cout << "Usage: mfmod <src 1-6> <dst 1-6> <amount 0-1>  |  mfmod clear" << std::endl;
            return true;
        }
        const float amount = parseFloat(tokens[3], 0.0f);
        if (amount > 1.0f)
            std::cout << "mfmod: amount is 0-1 (1 = 4pi rad on a tone), clamped to 1" << std::endl;
        shared.staging.mfmMod[src][dst] = std::clamp(amount, 0.0f, 1.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfout")
    {
        if (tokens.size() < 2)
        {
            std::cout << "Usage: mfout <o1> [o2 ... o6]  (0-1 each)" << std::endl;
            return true;
        }
        for (size_t i = 1; i < tokens.size() && i - 1 < kMfmOps; ++i)
            shared.staging.mfmOut[i - 1] = std::clamp(parseFloat(tokens[i], 0.0f), 0.0f, 1.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfop")
    {
        const int op = tokens.size() > 2 ? parseOp(tokens[1]) : -1;
        if (op < 0)
        {
            std::cout << "Usage: mfop <op 1-6> <ratio 0.5-32> [cents] [level 0-1]" << std::endl;
            return true;
        }
        shared.staging.mfmRatio[op] = std::clamp(parseFloat(tokens[2], 1.0f),
                                                 MatrixSynth6::kMinRatio, MatrixSynth6::kMaxRatio);
        if (tokens.size() > 3)
            shared.staging.mfmDetune[op] = std::clamp(parseFloat(tokens[3], 0.0f),
                                                      -MatrixSynth6::kMaxDetuneCents,
                                                      MatrixSynth6::kMaxDetuneCents);
        if (tokens.size() > 4)
            shared.staging.mfmLevel[op] = std::clamp(parseFloat(tokens[4], 1.0f), 0.0f, 1.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfenv" || cmd == "mfvel")
    {
        const bool all = tokens.size() > 1 && tokens[1] == "all";
        const int op = all ? 0 : (tokens.size() > 1 ? parseOp(tokens[1]) : -1);
        const size_t need = cmd == "mfenv" ? 6 : 3;
        if (op < 0 || tokens.size() < need)
        {
            std::cout << (cmd == "mfenv" ? "Usage: mfenv <op 1-6|all> <A> <D> <S> <R>"
                                         : "Usage: mfvel <op 1-6|all> <sens 0-1>")
                      << std::endl;
            return true;
        }
        for (int o = all ? 0 : op; o <= (all ? kMfmOps - 1 : op); ++o)
        {
            auto& p = shared.staging;
            if (cmd == "mfvel")
            {
                p.mfmVelSens[o] = std::clamp(parseFloat(tokens[2], 1.0f), 0.0f, 1.0f);
                continue;
            }
            const float maxT = MatrixSynth6::kMaxEnvelopeSeconds;
            p.mfmAttack[o] = std::clamp(parseFloat(tokens[2], 0.001f), 0.0f, maxT);
            p.mfmDecay[o] = std::clamp(parseFloat(tokens[3], 0.2f), 0.0f, maxT);
            p.mfmSustain[o] = std::clamp(parseFloat(tokens[4], 1.0f), 0.0f, 1.0f);
            p.mfmRelease[o] = std::clamp(parseFloat(tokens[5], 0.2f), 0.0f, maxT);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    // Operator selector for the commands below: "all" or 1-6 → [first, last].
    auto opRange = [&](const std::string& s, int& first, int& last) {
        if (s == "all")
        {
            first = 0;
            last = kMfmOps - 1;
            return true;
        }
        first = last = parseOp(s);
        return first >= 0;
    };

    if (cmd == "mfkind")
    {
        int first = 0, last = -1;
        MatrixKind kind = MatrixKind::Tone;
        bool ok = tokens.size() > 2 && opRange(tokens[1], first, last);
        if (ok)
        {
            const std::string& k = tokens[2];
            if (k == "tone") kind = MatrixKind::Tone;
            else if (k == "noise") kind = MatrixKind::Noise;
            else if (k == "ring") kind = MatrixKind::Ring;
            else if (k == "fold") kind = MatrixKind::Fold;
            else if (k == "filter") kind = MatrixKind::Filter;
            else ok = false;
        }
        if (!ok)
        {
            std::cout << "Usage: mfkind <op 1-6|all> <tone|noise|ring|fold|filter>" << std::endl;
            return true;
        }
        for (int o = first; o <= last; ++o) shared.staging.mfmKind[o] = kind;
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfshape")
    {
        int first = 0, last = -1;
        if (tokens.size() < 3 || !opRange(tokens[1], first, last))
        {
            std::cout << "Usage: mfshape <op 1-6|all> <0-1>  (0 sine, .33 tri, .67 saw, 1 square)" << std::endl;
            return true;
        }
        for (int o = first; o <= last; ++o)
            shared.staging.mfmShape[o] = std::clamp(parseFloat(tokens[2], 0.0f), 0.0f, 1.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfnoise")
    {
        const int op = tokens.size() > 2 ? parseOp(tokens[1]) : -1;
        if (op < 0)
        {
            std::cout << "Usage: mfnoise <op 1-6> <width 0.01-4>  (band width / centre)" << std::endl;
            return true;
        }
        shared.staging.mfmNoiseWidth[op] = std::clamp(parseFloat(tokens[2], 0.5f), MatrixSynth6::kMinNoiseWidth,
                                                      MatrixSynth6::kMaxNoiseWidth);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mffold")
    {
        const int op = tokens.size() > 2 ? parseOp(tokens[1]) : -1;
        if (op < 0)
        {
            std::cout << "Usage: mffold <op 1-6> <gain 1-16> [bias -1..1]" << std::endl;
            return true;
        }
        shared.staging.mfmFoldGain[op] = std::clamp(parseFloat(tokens[2], 1.0f), MatrixSynth6::kMinFoldGain,
                                                    MatrixSynth6::kMaxFoldGain);
        if (tokens.size() > 3)
            shared.staging.mfmFoldBias[op] = std::clamp(parseFloat(tokens[3], 0.0f), -1.0f, 1.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mffilt")
    {
        const int op = tokens.size() > 2 ? parseOp(tokens[1]) : -1;
        const std::string mode = tokens.size() > 2 ? tokens[2] : "";
        if (op < 0 || (mode != "low" && mode != "band" && mode != "high"))
        {
            std::cout << "Usage: mffilt <op 1-6> <low|band|high> [resonance 0-1]" << std::endl;
            return true;
        }
        shared.staging.mfmFilterMode[op] = mode == "low"    ? MatrixFilterMode::Low
                                           : mode == "band" ? MatrixFilterMode::Band
                                                            : MatrixFilterMode::High;
        if (tokens.size() > 3)
            shared.staging.mfmFilterRes[op] = std::clamp(parseFloat(tokens[3], 0.0f), 0.0f, 1.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfloop")
    {
        int first = 0, last = -1;
        if (tokens.size() < 3 || !opRange(tokens[1], first, last) || (tokens[2] != "on" && tokens[2] != "off"))
        {
            std::cout << "Usage: mfloop <op 1-6|all> <on|off>" << std::endl;
            return true;
        }
        for (int o = first; o <= last; ++o) shared.staging.mfmLoop[o] = tokens[2] == "on";
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfpenv")
    {
        int first = 0, last = -1;
        if (tokens.size() < 3 || !opRange(tokens[1], first, last))
        {
            std::cout << "Usage: mfpenv <op 1-6|all> <start ratio 1/16-16, 1 = off> [fall seconds]" << std::endl;
            return true;
        }
        for (int o = first; o <= last; ++o)
        {
            shared.staging.mfmPitchStart[o] = std::clamp(parseRatio(tokens[2], 1.0f), MatrixSynth6::kMinPitchStart,
                                                         MatrixSynth6::kMaxPitchStart);
            if (tokens.size() > 3)
                shared.staging.mfmPitchFall[o] =
                    std::clamp(parseFloat(tokens[3], 0.05f), 0.0f, MatrixSynth6::kMaxPitchFall);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfglide")
    {
        // mfglide <seconds> | mfglide ratio <on|off> | mfglide freq <seconds>
        auto& st = shared.staging;
        if (tokens.size() == 2 && tokens[1] != "ratio" && tokens[1] != "freq")
            st.mfmGlide = std::clamp(parseFloat(tokens[1], MatrixSynth6::kSmoothingSeconds), 0.0f,
                                     MatrixSynth6::kMaxGlideSeconds);
        else if (tokens.size() == 3 && tokens[1] == "ratio" && (tokens[2] == "on" || tokens[2] == "off"))
            st.mfmRatioGlide = tokens[2] == "on";
        else if (tokens.size() == 3 && tokens[1] == "freq")
            st.mfmFreqGlide = std::clamp(parseFloat(tokens[2], 0.0f), 0.0f, MatrixSynth6::kMaxGlideSeconds);
        else
        {
            std::cout << "Usage: mfglide <seconds 0-30>  |  mfglide ratio <on|off>  |  mfglide freq <seconds 0-30>"
                      << std::endl;
            return true;
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "mfreset" || cmd == "mfos")
    {
        if (tokens.size() < 2 || (tokens[1] != "on" && tokens[1] != "off"))
        {
            std::cout << "Usage: " << cmd << " <on|off>" << std::endl;
            return true;
        }
        (cmd == "mfreset" ? shared.staging.mfmPhaseReset : shared.staging.mfmOversample) =
            tokens[1] == "on";
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "fmfb")
    {
        // Set per-operator feedback: fmfb <op> <amount>
        if (tokens.size() > 2)
        {
            int op = parseInt(tokens[1], 0);
            if (op >= 0 && op < 4)
            {
                shared.staging.fmFeedback[op] = parseFloat(tokens[2], 0.0f);
                shared.paramsReady.store(true, std::memory_order_release);
            }
        }
        else
        {
            std::cout << "Usage: fmfb <op 0-3> <amount 0-1>" << std::endl;
        }
        return true;
    }

    if (cmd == "comp")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.compEnabled = false;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Compressor OFF" << std::endl;
            return true;
        }

        shared.staging.compEnabled = true;
        // comp <threshold> <ratio> [attack] [release] [makeup]
        if (tokens.size() > 1)
            shared.staging.compThreshold = parseFloat(tokens[1], -20.0f);
        if (tokens.size() > 2)
            shared.staging.compRatio = parseFloat(tokens[2], 4.0f);
        if (tokens.size() > 3)
            shared.staging.compAttack = parseFloat(tokens[3], 0.01f);
        if (tokens.size() > 4)
            shared.staging.compRelease = parseFloat(tokens[4], 0.1f);
        if (tokens.size() > 5)
            shared.staging.compMakeup = parseFloat(tokens[5], 0.0f);

        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Compressor: thresh=" << shared.staging.compThreshold
                  << "dB ratio=" << shared.staging.compRatio
                  << " A=" << shared.staging.compAttack
                  << " R=" << shared.staging.compRelease
                  << " makeup=" << shared.staging.compMakeup << "dB"
                  << std::endl;
        return true;
    }

    if (cmd == "reverb")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.reverbType = ReverbType::Off;
            shared.paramsReady.store(true, std::memory_order_release);
            return true;
        }

        if (tokens.size() > 1 && tokens[1] == "freeze")
        {
            shared.staging.reverbFreeze = !shared.staging.reverbFreeze;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Reverb freeze: " << (shared.staging.reverbFreeze ? "ON" : "OFF") << std::endl;
            return true;
        }

        // Hall / shimmer / spring settings: reverb predelay <sec>,
        // reverb mod <depth> [rate]
        if (tokens.size() > 1
            && (tokens[1] == "predelay" || tokens[1] == "mod" || tokens[1] == "voice" || tokens[1] == "mode"))
        {
            const bool ok = (tokens[1] == "voice")
                ? tokens.size() > 3 && (tokens[2] == "1" || tokens[2] == "2")
                : tokens.size() > 2;
            if (!ok)
            {
                std::cout << "Usage: reverb predelay <sec> | reverb mod <depth> [rate] | "
                             "reverb voice <1|2> <semitones> [level] | reverb mode <feedback|input>"
                          << std::endl;
                return true;
            }
        }
        if (tokens.size() > 2 && tokens[1] == "predelay")
        {
            shared.staging.reverbPreDelay = parseFloat(tokens[2], 0.03f);
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Reverb predelay=" << shared.staging.reverbPreDelay << "s" << std::endl;
            return true;
        }
        if (tokens.size() > 2 && tokens[1] == "mod")
        {
            shared.staging.reverbModDepth = parseFloat(tokens[2], 0.5f);
            if (tokens.size() > 3)
                shared.staging.reverbModRate = parseFloat(tokens[3], 0.6f);
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Reverb mod depth=" << shared.staging.reverbModDepth
                      << " rate=" << shared.staging.reverbModRate << "Hz" << std::endl;
            return true;
        }

        // Shimmer voices / mode: reverb voice <1|2> <semitones> [level],
        // reverb mode <feedback|input>
        if (tokens.size() > 3 && tokens[1] == "voice")
        {
            const int v = (tokens[2] == "2") ? 1 : 0;
            shared.staging.reverbVoicePitch[v] = parseFloat(tokens[3], v == 0 ? 12.0f : 19.0f);
            if (tokens.size() > 4)
                shared.staging.reverbVoiceLevel[v] = parseFloat(tokens[4], 1.0f);
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Shimmer voice " << (v + 1) << ": " << shared.staging.reverbVoicePitch[v]
                      << " st, level " << shared.staging.reverbVoiceLevel[v] << std::endl;
            return true;
        }
        if (tokens.size() > 2 && tokens[1] == "mode")
        {
            shared.staging.reverbShimmerMode =
                tokens[2] == "input" ? ShimmerMode::Input : ShimmerMode::Feedback;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Shimmer mode: "
                      << (shared.staging.reverbShimmerMode == ShimmerMode::Input ? "input" : "feedback")
                      << std::endl;
            return true;
        }

        if (tokens.size() > 1)
        {
            if (tokens[1] == "room") shared.staging.reverbType = ReverbType::Room;
            else if (tokens[1] == "hall") shared.staging.reverbType = ReverbType::Hall;
            else if (tokens[1] == "shimmer") shared.staging.reverbType = ReverbType::Shimmer;
            else if (tokens[1] == "spring") shared.staging.reverbType = ReverbType::Spring;
        }

        // Common params: reverb <type> [size] [damp] [mix]
        if (tokens.size() > 2)
            shared.staging.reverbSize = parseFloat(tokens[2], 0.5f);
        if (tokens.size() > 3)
            shared.staging.reverbDamp = parseFloat(tokens[3], 0.3f);
        if (tokens.size() > 4)
            shared.staging.reverbMix = parseFloat(tokens[4], 0.3f);

        // Hall / spring: reverb <hall|spring> <size> <damp> <mix> <predelay> <moddepth> [modrate]
        if (shared.staging.reverbType == ReverbType::Hall
            || shared.staging.reverbType == ReverbType::Spring)
        {
            if (tokens.size() > 5)
                shared.staging.reverbPreDelay = parseFloat(tokens[5], 0.03f);
            if (tokens.size() > 6)
                shared.staging.reverbModDepth = parseFloat(tokens[6], 0.5f);
            if (tokens.size() > 7)
                shared.staging.reverbModRate = parseFloat(tokens[7], 0.6f);
        }

        // Shimmer-specific: reverb shimmer <size> <damp> <mix> <shimmer_amount>
        if (shared.staging.reverbType == ReverbType::Shimmer)
        {
            if (tokens.size() > 5)
                shared.staging.reverbShimmer = parseFloat(tokens[5], 0.5f);
        }

        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Reverb: ";
        switch (shared.staging.reverbType)
        {
            case ReverbType::Room:    std::cout << "room"; break;
            case ReverbType::Hall:    std::cout << "hall"; break;
            case ReverbType::Shimmer: std::cout << "shimmer"; break;
            case ReverbType::Spring:  std::cout << "spring"; break;
            default: break;
        }
        std::cout << " size=" << shared.staging.reverbSize
                  << " damp=" << shared.staging.reverbDamp
                  << " mix=" << shared.staging.reverbMix;
        if (shared.staging.reverbType == ReverbType::Shimmer)
            std::cout << " amount=" << shared.staging.reverbShimmer
                      << " mode=" << (shared.staging.reverbShimmerMode == ShimmerMode::Input ? "input" : "feedback")
                      << " voices=" << shared.staging.reverbVoicePitch[0] << "st@" << shared.staging.reverbVoiceLevel[0]
                      << "," << shared.staging.reverbVoicePitch[1] << "st@" << shared.staging.reverbVoiceLevel[1];
        std::cout << std::endl;
        return true;
    }

    if (cmd == "filter")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.filterType = FilterType::Off;
        }
        else
        {
            if (tokens.size() > 1)
            {
                if (tokens[1] == "lp") shared.staging.filterType = FilterType::Lowpass;
                else if (tokens[1] == "hp") shared.staging.filterType = FilterType::Highpass;
                else if (tokens[1] == "bp") shared.staging.filterType = FilterType::Bandpass;
            }
            if (tokens.size() > 2)
                shared.staging.filterFreq = parseFloat(tokens[2], 1000.0f);
            if (tokens.size() > 3)
                shared.staging.filterQ = parseFloat(tokens[3], 0.707f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "formant")
    {
        // formant off                          → disable
        // formant shift <semitones>             → shift only
        // formant <morph> [shift] [res] [mix]
        auto& st = shared.staging;
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            st.formantEnabled = false;
        }
        else if (tokens.size() > 1 && tokens[1] == "shift")
        {
            if (tokens.size() < 3)
            {
                std::cout << "Usage: formant shift <semitones>" << std::endl;
                return true;
            }
            st.formantEnabled = true;
            st.formantShift = parseFloat(tokens[2], 0.0f);
        }
        else
        {
            st.formantEnabled = true;
            if (tokens.size() > 1)
                st.formantMorph = parseFloat(tokens[1], 0.0f);
            if (tokens.size() > 2)
                st.formantShift = parseFloat(tokens[2], 0.0f);
            if (tokens.size() > 3)
                st.formantResonance = parseFloat(tokens[3], 0.5f);
            if (tokens.size() > 4)
                st.formantMix = parseFloat(tokens[4], 1.0f);
        }
        // Echo the values in effect (the filter clamps them the same way).
        // "nan" / "inf" parse as numbers; NaN would pass through std::clamp
        // and index the vowel names below, so non-finite words fall back.
        auto finiteOr = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
        st.formantMorph = finiteOr(st.formantMorph, 0.0f);
        st.formantShift = finiteOr(st.formantShift, 0.0f);
        st.formantResonance = finiteOr(st.formantResonance, 0.5f);
        st.formantMix = finiteOr(st.formantMix, 1.0f);
        st.formantMorph = std::clamp(st.formantMorph, 0.0f, ideath::FormantFilter::kMaxMorph);
        st.formantShift = std::clamp(st.formantShift, -ideath::FormantFilter::kMaxShiftSemitones,
                                     ideath::FormantFilter::kMaxShiftSemitones);
        st.formantResonance = std::clamp(st.formantResonance, 0.0f, 1.0f);
        st.formantMix = std::clamp(st.formantMix, 0.0f, 1.0f);
        static const char* const kVowelNames[ideath::FormantFilter::kNumVowels] = {
            "A", "E", "I", "O", "U", "ʊ (book)", "ʌ (but)", "æ (bat)", "ɛ (bet)", "ɪ (bit)", "ɝ (bird)"
        };
        const int lower = static_cast<int>(st.formantMorph);
        std::cout << "Formant: " << (st.formantEnabled ? "ON" : "OFF")
                  << " morph=" << st.formantMorph << " [" << kVowelNames[lower];
        if (st.formantMorph > static_cast<float>(lower)) // between two vowels
            std::cout << " → " << kVowelNames[lower + 1];
        std::cout << "]"
                  << " shift=" << st.formantShift << "st"
                  << " res=" << st.formantResonance
                  << " mix=" << st.formantMix << std::endl;
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "crush")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.crushEnabled = false;
        }
        else
        {
            shared.staging.crushEnabled = true;
            if (tokens.size() > 1)
                shared.staging.crushBits = parseInt(tokens[1], 8);
            if (tokens.size() > 2)
                shared.staging.crushRate = parseFloat(tokens[2], 22050.0f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "sat")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.satEnabled = false;
        }
        else
        {
            shared.staging.satEnabled = true;
            if (tokens.size() > 1)
                shared.staging.satDrive = parseFloat(tokens[1], 1.0f);
            for (size_t t = 2; t < tokens.size(); ++t)
            {
                const int aa = parseAntialias(tokens[t]);
                if (aa < 0)
                {
                    std::cout << "sat: unknown word '" << tokens[t]
                              << "' (expected off|adaa|2x)" << std::endl;
                    return true;
                }
                shared.staging.satAntialias = aa;
            }
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "delay")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.delayEnabled = false;
        }
        else
        {
            shared.staging.delayEnabled = true;
            if (tokens.size() > 1)
                shared.staging.delayTime = parseFloat(tokens[1], 0.3f);
            if (tokens.size() > 2)
                shared.staging.delayFeedback = parseFloat(tokens[2], 0.3f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "tape")
    {
        if (tokens.size() == 2
            && (tokens[1] == "stereo" || tokens[1] == "diffusion" || tokens[1] == "sat"))
        {
            std::cout << "Usage: tape stereo <mono|offset|pingpong> [offset_sec] | "
                         "tape diffusion <0-1> | tape sat <on|off>" << std::endl;
            return true;
        }
        // tape stereo <mono|offset|pingpong> [offset_sec]
        if (tokens.size() > 2 && tokens[1] == "stereo")
        {
            if (tokens[2] == "pingpong") shared.staging.tapeDelayStereo = TapeStereo::PingPong;
            else if (tokens[2] == "offset") shared.staging.tapeDelayStereo = TapeStereo::Offset;
            else shared.staging.tapeDelayStereo = TapeStereo::Mono;
            if (tokens.size() > 3)
                shared.staging.tapeDelayOffset = parseFloat(tokens[3], 0.012f);
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Tape stereo: " << tokens[2] << " offset=" << shared.staging.tapeDelayOffset
                      << "s" << std::endl;
            return true;
        }
        // tape diffusion <0-1>
        if (tokens.size() > 2 && tokens[1] == "diffusion")
        {
            shared.staging.tapeDelayDiffusion = parseFloat(tokens[2], 0.0f);
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Tape diffusion=" << shared.staging.tapeDelayDiffusion << std::endl;
            return true;
        }
        // tape sat <on|off>
        if (tokens.size() > 2 && tokens[1] == "sat")
        {
            shared.staging.tapeDelaySaturation = tokens[2] != "off";
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Tape saturation: " << (shared.staging.tapeDelaySaturation ? "on" : "off (clean)")
                      << std::endl;
            return true;
        }

        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.tapeDelayEnabled = false;
        }
        else
        {
            shared.staging.tapeDelayEnabled = true;
            if (tokens.size() > 1)
                shared.staging.tapeDelayTime = parseFloat(tokens[1], 0.35f);
            if (tokens.size() > 2)
                shared.staging.tapeDelayFeedback = parseFloat(tokens[2], 0.45f);
            if (tokens.size() > 3)
                shared.staging.tapeDelayWowDepth = parseFloat(tokens[3], 0.002f);
            if (tokens.size() > 4)
                shared.staging.tapeDelayWowRate = parseFloat(tokens[4], 0.3f);
            if (tokens.size() > 5)
                shared.staging.tapeDelayFlutterDepth = parseFloat(tokens[5], 0.0007f);
            if (tokens.size() > 6)
                shared.staging.tapeDelayFlutterRate = parseFloat(tokens[6], 4.0f);
            if (tokens.size() > 7)
                shared.staging.tapeDelayLowpass = parseFloat(tokens[7], 6000.0f);
            if (tokens.size() > 8)
                shared.staging.tapeDelayHighpass = parseFloat(tokens[8], 80.0f);
            if (tokens.size() > 9)
                shared.staging.tapeDelayDrive = parseFloat(tokens[9], 2.0f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "comb")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.combEnabled = false;
        }
        else
        {
            shared.staging.combEnabled = true;
            if (tokens.size() > 1)
                shared.staging.combDelay = parseFloat(tokens[1], 0.01f);
            if (tokens.size() > 2)
                shared.staging.combFeedback = parseFloat(tokens[2], 0.8f);
            if (tokens.size() > 3)
                shared.staging.combDamp = parseFloat(tokens[3], 0.3f);
            if (tokens.size() > 4)
                shared.staging.combMix = parseFloat(tokens[4], 1.0f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "allpass")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.allpassEnabled = false;
        }
        else
        {
            shared.staging.allpassEnabled = true;
            if (tokens.size() > 1)
                shared.staging.allpassDelay = parseFloat(tokens[1], 0.005f);
            if (tokens.size() > 2)
                shared.staging.allpassFeedback = parseFloat(tokens[2], 0.6f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "chorus")
    {
        // chorus off                                     → disable
        // chorus <rate> <depth_ms> [voices] [spread] [feedback] [mix]
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.chorusEnabled = false;
        }
        else
        {
            shared.staging.chorusEnabled = true;
            if (tokens.size() > 1)
                shared.staging.chorusRate = parseFloat(tokens[1], 0.5f);
            if (tokens.size() > 2)
                shared.staging.chorusDepth = parseFloat(tokens[2], 3.0f);
            if (tokens.size() > 3)
                shared.staging.chorusVoices = parseInt(tokens[3], 3);
            if (tokens.size() > 4)
                shared.staging.chorusSpread = parseFloat(tokens[4], 0.5f);
            if (tokens.size() > 5)
                shared.staging.chorusFeedback = parseFloat(tokens[5], 0.0f);
            if (tokens.size() > 6)
                shared.staging.chorusMix = parseFloat(tokens[6], 0.5f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Chorus: " << (shared.staging.chorusEnabled ? "ON" : "OFF")
                  << " rate=" << shared.staging.chorusRate
                  << "Hz depth=" << shared.staging.chorusDepth
                  << "ms voices=" << shared.staging.chorusVoices
                  << " spread=" << shared.staging.chorusSpread
                  << " fb=" << shared.staging.chorusFeedback
                  << " mix=" << shared.staging.chorusMix
                  << std::endl;
        return true;
    }

    if (cmd == "phaser")
    {
        // phaser off                                     → disable
        // phaser <rate> <depth> [stages] [center_hz] [feedback] [mix]
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.phaserEnabled = false;
        }
        else
        {
            shared.staging.phaserEnabled = true;
            if (tokens.size() > 1)
                shared.staging.phaserRate = parseFloat(tokens[1], 0.5f);
            if (tokens.size() > 2)
                shared.staging.phaserDepth = parseFloat(tokens[2], 0.5f);
            if (tokens.size() > 3)
                shared.staging.phaserStages = parseInt(tokens[3], 4);
            if (tokens.size() > 4)
                shared.staging.phaserCenter = parseFloat(tokens[4], 800.0f);
            if (tokens.size() > 5)
                shared.staging.phaserFeedback = parseFloat(tokens[5], 0.0f);
            if (tokens.size() > 6)
                shared.staging.phaserMix = parseFloat(tokens[6], 0.5f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Phaser: " << (shared.staging.phaserEnabled ? "ON" : "OFF")
                  << " rate=" << shared.staging.phaserRate
                  << "Hz depth=" << shared.staging.phaserDepth
                  << " stages=" << shared.staging.phaserStages
                  << " centre=" << shared.staging.phaserCenter
                  << "Hz fb=" << shared.staging.phaserFeedback
                  << " mix=" << shared.staging.phaserMix
                  << std::endl;
        return true;
    }

    if (cmd == "granular")
    {
        // granular off                                  → disable
        // granular freeze [on|off]                      → toggle / set freeze
        // granular sos <0-1>                            → overdub amount
        // granular reverse [on|off]                     → toggle / set direction
        // granular seed <n>                             → RNG seed
        // granular keepphase [on|off]                   → rate changes keep spawn phase
        // granular <rate> <size> [pitchSpread] [scatter] [mix] [pitchOffset]
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.granularEnabled = false;
        }
        else if (tokens.size() > 1 && tokens[1] == "freeze")
        {
            if (tokens.size() > 2 && tokens[2] == "off")
                shared.staging.granularFreeze = false;
            else if (tokens.size() > 2 && tokens[2] == "on")
                shared.staging.granularFreeze = true;
            else
                shared.staging.granularFreeze = !shared.staging.granularFreeze;
        }
        else if (tokens.size() > 1 && tokens[1] == "sos")
        {
            if (tokens.size() > 2)
                shared.staging.granularSos = parseFloat(tokens[2], 0.0f);
        }
        else if (tokens.size() > 1 && tokens[1] == "reverse")
        {
            if (tokens.size() > 2 && tokens[2] == "off")
                shared.staging.granularReverse = false;
            else if (tokens.size() > 2 && tokens[2] == "on")
                shared.staging.granularReverse = true;
            else
                shared.staging.granularReverse = !shared.staging.granularReverse;
        }
        else if (tokens.size() > 1 && tokens[1] == "keepphase")
        {
            if (tokens.size() > 2 && tokens[2] == "off")
                shared.staging.granularKeepPhase = false;
            else if (tokens.size() > 2 && tokens[2] == "on")
                shared.staging.granularKeepPhase = true;
            else
                shared.staging.granularKeepPhase = !shared.staging.granularKeepPhase;
        }
        else if (tokens.size() > 1 && tokens[1] == "seed")
        {
            if (tokens.size() > 2)
            {
                const int base = tokens[2].rfind("0x", 0) == 0 ? 16 : 10;
                char* end = nullptr;
                const unsigned long seed = std::strtoul(tokens[2].c_str(), &end, base);
                if (end != tokens[2].c_str() && *end == '\0')
                    shared.staging.granularSeed = static_cast<uint32_t>(seed);
                else
                    std::cout << "Invalid seed: " << tokens[2] << std::endl;
            }
        }
        else
        {
            shared.staging.granularEnabled = true;
            if (tokens.size() > 1)
                shared.staging.granularRate = parseFloat(tokens[1], 40.0f);
            if (tokens.size() > 2)
                shared.staging.granularSize = parseFloat(tokens[2], 0.08f);
            if (tokens.size() > 3)
                shared.staging.granularPitchSpread = parseFloat(tokens[3], 0.0f);
            if (tokens.size() > 4)
                shared.staging.granularScatter = parseFloat(tokens[4], 0.5f);
            if (tokens.size() > 5)
                shared.staging.granularMix = parseFloat(tokens[5], 0.5f);
            if (tokens.size() > 6)
                shared.staging.granularPitchOffset = parseFloat(tokens[6], 0.0f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "lfo")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.lfoTarget = LfoTarget::Off;
        }
        else
        {
            if (tokens.size() > 1)
            {
                if (tokens[1] == "sine") shared.staging.lfoWaveform = LfoWaveform::Sine;
                else if (tokens[1] == "tri") shared.staging.lfoWaveform = LfoWaveform::Triangle;
                else if (tokens[1] == "square") shared.staging.lfoWaveform = LfoWaveform::Square;
                else if (tokens[1] == "saw") shared.staging.lfoWaveform = LfoWaveform::Saw;
                else if (tokens[1] == "sh") shared.staging.lfoWaveform = LfoWaveform::SampleAndHold;
            }
            if (tokens.size() > 2)
                shared.staging.lfoRate = parseFloat(tokens[2], 5.0f);
            if (tokens.size() > 3)
            {
                if (tokens[3] == "pitch") shared.staging.lfoTarget = LfoTarget::Pitch;
                else if (tokens[3] == "filter") shared.staging.lfoTarget = LfoTarget::Filter;
                else if (tokens[3] == "vol") shared.staging.lfoTarget = LfoTarget::Volume;
            }
            if (tokens.size() > 4)
                shared.staging.lfoDepth = parseFloat(tokens[4], 50.0f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "fg")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.fgTarget = FgTarget::Off;
        }
        else if (tokens.size() >= 7)
        {
            // fg <rise> <fall> <curve> <oneshot|cycle> <target> <depth>
            shared.staging.fgRise  = parseFloat(tokens[1], 0.1f);
            shared.staging.fgFall  = parseFloat(tokens[2], 0.5f);
            shared.staging.fgCurve = parseFloat(tokens[3], 0.0f);
            shared.staging.fgCycle = (tokens[4] == "cycle");
            if      (tokens[5] == "pitch")  shared.staging.fgTarget = FgTarget::Pitch;
            else if (tokens[5] == "filter") shared.staging.fgTarget = FgTarget::Filter;
            else if (tokens[5] == "vol")    shared.staging.fgTarget = FgTarget::Volume;
            else                            shared.staging.fgTarget = FgTarget::Off;
            shared.staging.fgDepth = parseFloat(tokens[6], 1200.0f);
        }
        else
        {
            std::cout << "fg: usage 'fg <rise> <fall> <curve> <oneshot|cycle> <pitch|filter|vol> <depth>' or 'fg off'" << std::endl;
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "env")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.envelopeEnabled = false;
        }
        else
        {
            shared.staging.envelopeEnabled = true;
            if (tokens.size() > 1)
                shared.staging.attack = parseFloat(tokens[1], 0.01f);
            if (tokens.size() > 2)
                shared.staging.decay = parseFloat(tokens[2], 0.1f);
            if (tokens.size() > 3)
                shared.staging.sustain = parseFloat(tokens[3], 0.7f);
            if (tokens.size() > 4)
                shared.staging.release = parseFloat(tokens[4], 0.3f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "note")
    {
        if (tokens.size() > 1)
        {
            // Try as note name first, then as frequency
            float freq = noteToFreq(tokens[1]);
            if (freq <= 0.0f)
                freq = parseFloat(tokens[1], 440.0f);
            shared.staging.frequency = freq;
        }
        shared.paramsReady.store(true, std::memory_order_release);
        shared.noteOnCounter.fetch_add(1, std::memory_order_release);
        return true;
    }

    if (cmd == "release")
    {
        shared.noteOffCounter.fetch_add(1, std::memory_order_release);
        return true;
    }

    if (cmd == "penv")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.pitchEnvEnabled = false;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Pitch envelope OFF" << std::endl;
            return true;
        }

        shared.staging.pitchEnvEnabled = true;
        if (tokens.size() > 1)
            shared.staging.pitchEnvAmount = parseFloat(tokens[1], 24.0f);
        if (tokens.size() > 2)
            shared.staging.pitchEnvDecay = parseFloat(tokens[2], 0.05f);
        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Pitch envelope: " << shared.staging.pitchEnvAmount
                  << " semitones, decay=" << shared.staging.pitchEnvDecay << "s" << std::endl;
        return true;
    }

    if (cmd == "porta")
    {
        if (tokens.size() > 1)
            shared.staging.portaTime = parseFloat(tokens[1], 0.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "vol")
    {
        if (tokens.size() > 1)
            shared.staging.volume = parseFloat(tokens[1], 0.5f);
        shared.paramsReady.store(true, std::memory_order_release);
        return true;
    }

    if (cmd == "preset")
    {
        if (tokens.size() < 2 || tokens[1] == "list")
        {
            std::cout << "Available presets:" << std::endl;
            for (const auto& entry : getAllPresets())
                std::cout << "  " << entry.name << "  — " << entry.description << std::endl;
            return true;
        }
        auto* entry = getPreset(tokens[1]);
        if (entry)
        {
            // Preserve current frequency and volume
            float freq = shared.staging.frequency;
            float vol = shared.staging.volume;
            shared.staging = entry->params;
            if (entry->params.frequency == 440.0f) // default; keep user's freq
                shared.staging.frequency = freq;
            shared.staging.volume = vol;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Preset: " << entry->name << " (" << entry->description << ")" << std::endl;
        }
        else
        {
            std::cout << "Unknown preset: " << tokens[1] << ". Type 'preset list' for options." << std::endl;
        }
        return true;
    }

    if (cmd == "seq")
    {
        if (tokens.size() > 1 && tokens[1] == "stop")
        {
            shared.seqStaging.running = false;
            shared.seqReady.store(true, std::memory_order_release);
            std::cout << "Sequencer stopped." << std::endl;
            return true;
        }

        if (tokens.size() > 1 && tokens[1] == "bpm")
        {
            if (tokens.size() > 2)
            {
                shared.seqStaging.bpm = std::clamp(parseFloat(tokens[2], 120.0f), kMinBpm, kMaxBpm);
                shared.seqStaging.running = true;
                shared.seqReady.store(true, std::memory_order_release);
                std::cout << "BPM: " << shared.seqStaging.bpm << std::endl;
            }
            return true;
        }

        if (tokens.size() > 1 && tokens[1] == "gate")
        {
            if (tokens.size() > 2)
            {
                shared.seqStaging.gatePercent = parseFloat(tokens[2], 80.0f);
                if (shared.seqStaging.gatePercent < 1.0f) shared.seqStaging.gatePercent = 1.0f;
                if (shared.seqStaging.gatePercent > 100.0f) shared.seqStaging.gatePercent = 100.0f;
                shared.seqStaging.running = true;
                shared.seqReady.store(true, std::memory_order_release);
                std::cout << "Gate: " << shared.seqStaging.gatePercent << "%" << std::endl;
            }
            return true;
        }

        if (tokens.size() > 1 && tokens[1] == "reverse")
        {
            int n = shared.seqStaging.numSteps;
            if (n > 1)
            {
                std::reverse(shared.seqStaging.frequencies, shared.seqStaging.frequencies + n);
                std::reverse(shared.seqStaging.velocities, shared.seqStaging.velocities + n);
                shared.seqStaging.running = true;
                shared.seqReady.store(true, std::memory_order_release);
                std::cout << "Sequence reversed." << std::endl;
            }
            return true;
        }

        if (tokens.size() > 1 && tokens[1] == "shuffle")
        {
            int n = shared.seqStaging.numSteps;
            if (n > 1)
            {
                static std::mt19937 rng{std::random_device{}()};
                // Fisher-Yates shuffle, keeping freq/vel pairs together
                for (int i = n - 1; i > 0; --i)
                {
                    std::uniform_int_distribution<int> dist(0, i);
                    int j = dist(rng);
                    std::swap(shared.seqStaging.frequencies[i], shared.seqStaging.frequencies[j]);
                    std::swap(shared.seqStaging.velocities[i], shared.seqStaging.velocities[j]);
                }
                shared.seqStaging.running = true;
                shared.seqReady.store(true, std::memory_order_release);
                std::cout << "Sequence shuffled." << std::endl;
            }
            return true;
        }

        if (tokens.size() > 1 && tokens[1] == "rotate")
        {
            int n = shared.seqStaging.numSteps;
            if (n > 1)
            {
                int amount = (tokens.size() > 2) ? parseInt(tokens[2], 1) : 1;
                amount = ((amount % n) + n) % n; // normalize
                std::rotate(shared.seqStaging.frequencies, shared.seqStaging.frequencies + amount, shared.seqStaging.frequencies + n);
                std::rotate(shared.seqStaging.velocities, shared.seqStaging.velocities + amount, shared.seqStaging.velocities + n);
                shared.seqStaging.running = true;
                shared.seqReady.store(true, std::memory_order_release);
                std::cout << "Sequence rotated by " << amount << "." << std::endl;
            }
            return true;
        }

        // seq <note1> <note2> ... [bpm]
        // Notes can end with ! for accent (velocity 1.0, normal = 0.7)
        if (tokens.size() < 2)
        {
            std::cout << "Usage: seq <note1> [note2!] ... [bpm]" << std::endl;
            return true;
        }

        // Collect notes and detect BPM (last token if purely numeric)
        float bpm = shared.seqStaging.bpm; // preserve current BPM
        size_t noteEnd = tokens.size();

        // Check if last token is a BPM value (purely numeric)
        const auto& lastTok = tokens.back();
        bool lastIsNumber = !lastTok.empty();
        for (char c : lastTok)
        {
            if (!std::isdigit(c) && c != '.')
            {
                lastIsNumber = false;
                break;
            }
        }
        // If last token is a number > 20, treat as BPM (notes like C4 contain letters)
        if (lastIsNumber)
        {
            float val = parseFloat(lastTok, 0.0f);
            if (val > kMinBpm)
            {
                bpm = std::min(val, kMaxBpm);
                noteEnd = tokens.size() - 1;
            }
        }

        int numSteps = 0;
        for (size_t i = 1; i < noteEnd && numSteps < kMaxSeqSteps; ++i)
        {
            if (tokens[i] == "-" || tokens[i] == ".")
            {
                shared.seqStaging.frequencies[numSteps] = 0.0f; // rest
                shared.seqStaging.velocities[numSteps] = 0.0f;
                ++numSteps;
            }
            else
            {
                // Check for accent suffix '!'
                std::string noteStr = tokens[i];
                float velocity = 0.7f;
                if (!noteStr.empty() && noteStr.back() == '!')
                {
                    velocity = 1.0f;
                    noteStr.pop_back();
                }

                float freq = noteToFreq(noteStr);
                if (freq <= 0.0f)
                    freq = parseFloat(noteStr, 0.0f);
                if (freq > 0.0f)
                {
                    shared.seqStaging.frequencies[numSteps] = freq;
                    shared.seqStaging.velocities[numSteps] = velocity;
                    ++numSteps;
                }
                else
                    std::cout << "Skipping unknown note: " << tokens[i] << std::endl;
            }
        }

        if (numSteps > 0)
        {
            shared.seqStaging.numSteps = numSteps;
            shared.seqStaging.bpm = bpm;
            shared.seqStaging.gatePercent = shared.seqStaging.gatePercent > 0.0f ? shared.seqStaging.gatePercent : 80.0f;
            shared.seqStaging.running = true;
            shared.seqReady.store(true, std::memory_order_release);
            std::cout << "Sequencer: " << numSteps << " steps @ " << bpm << " BPM" << std::endl;
        }
        else
        {
            std::cout << "No valid notes in sequence." << std::endl;
        }
        return true;
    }

    if (cmd == "unison")
    {
        shared.staging.source = SourceType::Unison;
        if (tokens.size() > 1)
        {
            if (tokens[1] == "saw") shared.staging.oscWaveform = OscWaveform::Saw;
            else if (tokens[1] == "square") shared.staging.oscWaveform = OscWaveform::Square;
        }
        if (tokens.size() > 2)
            shared.staging.frequency = parseFloat(tokens[2], 440.0f);
        if (tokens.size() > 3)
            shared.staging.unisonVoices = parseInt(tokens[3], 5);
        if (tokens.size() > 4)
            shared.staging.unisonDetune = parseFloat(tokens[4], 15.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Unison: " << shared.staging.unisonVoices
                  << " voices, detune=" << shared.staging.unisonDetune << " cents" << std::endl;
        return true;
    }

    if (cmd == "pluck")
    {
        // pluck [freq] [decay_sec] [damping 0-1] [exciter 0-1] [tone 0-1]
        // Selects the Karplus-Strong source. Defaults match a comfortable
        // mid-range nylon-string-ish pluck.
        shared.staging.source = SourceType::KarplusStrong;
        if (tokens.size() > 1)
            shared.staging.frequency = parseFloat(tokens[1], 220.0f);
        if (tokens.size() > 2)
            shared.staging.ksDecay = parseFloat(tokens[2], 1.0f);
        if (tokens.size() > 3)
            shared.staging.ksDamping = parseFloat(tokens[3], 0.3f);
        if (tokens.size() > 4)
            shared.staging.ksExciter = parseFloat(tokens[4], 1.0f);
        if (tokens.size() > 5)
            shared.staging.ksTone = parseFloat(tokens[5], 0.5f);
        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Pluck (Karplus-Strong): freq=" << shared.staging.frequency
                  << " decay=" << shared.staging.ksDecay
                  << " damp=" << shared.staging.ksDamping
                  << " exciter=" << shared.staging.ksExciter
                  << " tone=" << shared.staging.ksTone << std::endl;
        return true;
    }

    if (cmd == "modal")
    {
        // modal <fund> [partials] [decay] [inharmonicity]
        // Bell engine: each note-on / sequencer step fires a strike() that
        // excites the modes; partial ratios are the harmonic series, fund
        // tracks the standard `frequency` field, decay is applied uniformly
        // to all partials, inharmonicity stretches upper partials.
        shared.staging.source = SourceType::Modal;
        if (tokens.size() > 1)
            shared.staging.frequency = parseFloat(tokens[1], 220.0f);
        if (tokens.size() > 2)
            shared.staging.modalPartials = parseInt(tokens[2], 8);
        if (tokens.size() > 3)
            shared.staging.modalDecay = parseFloat(tokens[3], 0.7f);
        if (tokens.size() > 4)
            shared.staging.modalInharmonicity = parseFloat(tokens[4], 0.0f);
        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Modal: fund=" << shared.staging.frequency
                  << " partials=" << shared.staging.modalPartials
                  << " decay=" << shared.staging.modalDecay << "s"
                  << " inharm=" << shared.staging.modalInharmonicity << std::endl;
        return true;
    }

    if (cmd == "partialgain")
    {
        // partialgain <idx> <value>
        // Sets the modal-resonator per-partial output gain.  Rings-style
        // Position knob: shape which modes ring loudest without changing
        // pitch or decay.  idx in [0, kMaxPartials); value clamped to
        // [0, 4] by the primitive.  Out-of-range idx is silently ignored.
        if (tokens.size() < 3)
        {
            std::cout << "usage: partialgain <idx> <value>" << std::endl;
            return true;
        }
        const int   idx = parseInt(tokens[1], -1);
        const float val = parseFloat(tokens[2], 1.0f);
        if (idx < 0 || idx >= ideath::ModalResonator::kMaxPartials)
        {
            std::cout << "partialgain: idx out of range [0, "
                      << ideath::ModalResonator::kMaxPartials
                      << ")" << std::endl;
            return true;
        }
        shared.staging.modalPartialGain[idx] = val;
        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "partialgain[" << idx << "]=" << val << std::endl;
        return true;
    }

    if (cmd == "ping")
    {
        // ping <fund> [tone] [damping] [brightness]
        // West Coast LPG voice: carrier (saw/square morph) → LowPassGate.
        // LPG fires on every note-on / sequencer step automatically (see
        // AudioEngine note-on handler).
        shared.staging.source = SourceType::Ping;
        if (tokens.size() > 1)
            shared.staging.frequency = parseFloat(tokens[1], 220.0f);
        if (tokens.size() > 2)
            shared.staging.pingTone = parseFloat(tokens[2], 1.0f);
        if (tokens.size() > 3)
            shared.staging.pingDamping = parseFloat(tokens[3], 0.3f);
        if (tokens.size() > 4)
            shared.staging.pingBrightness = parseFloat(tokens[4], 0.7f);
        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Ping (LPG): fund=" << shared.staging.frequency
                  << " tone="       << shared.staging.pingTone
                  << " damping="    << shared.staging.pingDamping
                  << " brightness=" << shared.staging.pingBrightness
                  << std::endl;
        return true;
    }

    if (cmd == "bowed")
    {
        // bowed <fund> [pressure] [position] [damping]
        // Bowed-string source (two-segment waveguide).  Pitch tracks `frequency`;
        // pressure / position / damping are the voice's three controls.
        // Bow velocity is gated by note-on / note-off in the audio engine
        // (set to bowedVelocity on note-on, back to 0 on note-off).
        shared.staging.source = SourceType::Bowed;
        if (tokens.size() > 1)
            shared.staging.frequency = parseFloat(tokens[1], 220.0f);
        if (tokens.size() > 2)
            shared.staging.bowedPressure = parseFloat(tokens[2], 0.6f);
        if (tokens.size() > 3)
            shared.staging.bowedPosition = parseFloat(tokens[3], 0.1f);
        if (tokens.size() > 4)
            shared.staging.bowedDamping = parseFloat(tokens[4], 0.2f);
        shared.paramsReady.store(true, std::memory_order_release);
        // Schelleng threshold for these settings at the engine's rate:
        // below it the bow slides without sustaining the string.  Computed
        // at <fund>; a note at another pitch has its own threshold.
        // Position is shown clamped, as the engine applies it.
        const float minPressure = BowedString::minimumPressure(
            kReplSampleRate, shared.staging.frequency,
            shared.staging.bowedPosition, shared.staging.bowedDamping);
        std::cout << "Bowed: fund=" << shared.staging.frequency
                  << " pressure=" << shared.staging.bowedPressure
                  << " position=" << std::clamp(shared.staging.bowedPosition,
                                                BowedString::kMinPosition,
                                                BowedString::kMaxPosition)
                  << " damping="  << shared.staging.bowedDamping
                  << " (at " << shared.staging.frequency
                  << " Hz speaks above pressure " << minPressure << ")"
                  << std::endl;
        return true;
    }

    if (cmd == "harmonic")
    {
        // harmonic <fund> [low] [mid] [high] [shape] [partials]
        // Plaits-style additive: fund tracks `frequency`, low/mid/high are
        // band amplitudes (LOW=partials 1..3, MID=4..7, HIGH=8..32) in
        // [0, 1], shape is within-band linear taper in [0, 1], partials
        // caps the active partial count in [1, 32] as a CPU knob.
        shared.staging.source = SourceType::Harmonic;
        if (tokens.size() > 1)
            shared.staging.frequency = parseFloat(tokens[1], 220.0f);
        if (tokens.size() > 2)
            shared.staging.harmonicLow = parseFloat(tokens[2], 1.0f);
        if (tokens.size() > 3)
            shared.staging.harmonicMid = parseFloat(tokens[3], 0.5f);
        if (tokens.size() > 4)
            shared.staging.harmonicHigh = parseFloat(tokens[4], 0.25f);
        if (tokens.size() > 5)
            shared.staging.harmonicShape = parseFloat(tokens[5], 0.0f);
        if (tokens.size() > 6)
            shared.staging.harmonicPartials = parseInt(tokens[6],
                ideath::HarmonicOscillator::kMaxPartials);
        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Harmonic: fund=" << shared.staging.frequency
                  << " low="    << shared.staging.harmonicLow
                  << " mid="    << shared.staging.harmonicMid
                  << " high="   << shared.staging.harmonicHigh
                  << " shape="  << shared.staging.harmonicShape
                  << " partials=" << shared.staging.harmonicPartials
                  << std::endl;
        return true;
    }

    if (cmd == "fold")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.foldEnabled = false;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Wavefolder OFF" << std::endl;
            return true;
        }

        shared.staging.foldEnabled = true;
        if (tokens.size() > 1)
            shared.staging.foldDrive = parseFloat(tokens[1], 1.0f);
        // After the drive: an off|adaa|2x word sets the anti-aliasing, any
        // other word is the mix (so "fold 3 2x" keeps the mix).
        for (size_t t = 2; t < tokens.size(); ++t)
        {
            const int aa = parseAntialias(tokens[t]);
            if (aa >= 0)
                shared.staging.foldAntialias = aa;
            else
                shared.staging.foldMix = parseFloat(tokens[t], 1.0f);
        }
        shared.paramsReady.store(true, std::memory_order_release);
        static const char* kAaNames[] = { "off", "adaa", "2x" };
        std::cout << "Wavefolder: drive=" << shared.staging.foldDrive
                  << " mix=" << shared.staging.foldMix
                  << " aa=" << kAaNames[shared.staging.foldAntialias] << std::endl;
        return true;
    }

    if (cmd == "shape")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.shapeEnabled = false;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Waveshaper OFF" << std::endl;
            return true;
        }
        size_t t = 1;
        if (t < tokens.size() && (tokens[t] == "hard" || tokens[t] == "asym"))
        {
            shared.staging.shapeMode = tokens[t] == "asym" ? 1 : 0;
            ++t;
        }
        // Then numbers in order (drive, bias, dead zone); an off|adaa|2x
        // word anywhere.
        int number = 0;
        for (; t < tokens.size(); ++t)
        {
            const int aa = parseAntialias(tokens[t]);
            if (aa >= 0)
                shared.staging.shapeAntialias = aa;
            else if (number == 0)
            {
                shared.staging.shapeDrive = std::clamp(parseFloat(tokens[t], 4.0f), Waveshaper::kMinDrive,
                                                       Waveshaper::kMaxDrive);
                ++number;
            }
            else if (number == 1)
            {
                shared.staging.shapeBias = std::clamp(parseFloat(tokens[t], 0.0f), -1.0f, 1.0f);
                ++number;
            }
            else
                shared.staging.shapeDeadZone = std::clamp(parseFloat(tokens[t], 0.0f), 0.0f, 1.0f);
        }
        shared.staging.shapeEnabled = true;
        shared.paramsReady.store(true, std::memory_order_release);
        static const char* kAaNames[] = { "off", "adaa", "2x" };
        std::cout << "Waveshaper: " << (shared.staging.shapeMode == 1 ? "asym" : "hard")
                  << " drive=" << shared.staging.shapeDrive << " bias=" << shared.staging.shapeBias
                  << " deadzone=" << shared.staging.shapeDeadZone
                  << " aa=" << kAaNames[shared.staging.shapeAntialias] << std::endl;
        return true;
    }

    if (cmd == "dist")
    {
        auto& s = shared.staging;
        const char* usage = "Usage: dist <od|fuzz|off> | drive <dB> | bias <b> | tight <Hz> <dB> | tone <Hz> | "
                            "bloom <0-1> [recovery_s] | sag <dB> | starve <0-1> | level <dB> | mix <0-1> | "
                            "aa <off|adaa|2x>";
        if (tokens.size() < 2)
        {
            std::cout << usage << std::endl;
            return true;
        }
        const std::string& what = tokens[1];
        auto num = [&tokens](size_t i, float fallback) {
            return i < tokens.size() ? parseFloat(tokens[i], fallback) : fallback;
        };
        if (what == "off")
        {
            s.distEnabled = false;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Distortion OFF" << std::endl;
            return true;
        }
        if (what == "od")
        {
            // Initial voicing, to be confirmed by ear.  Drive 18 dB puts a
            // −18 dBFS (alignment) level at the knee: average passages at
            // the edge of breakup, peaks clipped.  Bias 0.25: 3 dB between
            // the ceilings, a tube stage's mild lopsidedness.  Tight 12 dB at
            // 200 Hz: bass and body reach the knee 12 dB later than the mids.
            // Tone 5 kHz: where a guitar speaker's response ends.  Bloom 0.5
            // over 100 ms, sag 3 dB: the dynamics are heard, not pumping.
            s.distMode = 0;
            s.distDrive = 18.0f;
            s.distBias = 0.25f;
            s.distTightHz = 200.0f;
            s.distTightDb = 12.0f;
            s.distTone = 5000.0f;
            s.distBloom = 0.5f;
            s.distBloomRecovery = 0.1f;
            s.distSag = 3.0f;
            s.distStarve = 0.0f;
            s.distLevel = 0.0f;
            s.distMix = 1.0f;
            s.distAntialias = 1;
        }
        else if (what == "fuzz")
        {
            // Initial voicing, to be confirmed by ear.  Drive 30 dB: anything
            // above −30 dBFS squares up.  Bias 0.5: 6 dB between the
            // ceilings, a single-transistor fuzz's lopsided square.  Starve
            // 0.2: with 30 dB of drive the tail gates below −44 dBFS, so the
            // last of a decay sputters.  Tone 6 kHz takes the fizz off the
            // square.  Bloom 0.3: the bias drifts with the playing.  Adaa2x:
            // at this drive the hard clip's alias is the loudest artefact in
            // the chain (2×: 24–26 dB less than Off; Adaa: 11–12).
            s.distMode = 1;
            s.distDrive = 30.0f;
            s.distBias = 0.5f;
            s.distTightHz = 200.0f;
            s.distTightDb = 0.0f;
            s.distTone = 6000.0f;
            s.distBloom = 0.3f;
            s.distBloomRecovery = 0.1f;
            s.distSag = 0.0f;
            s.distStarve = 0.2f;
            s.distLevel = 0.0f;
            s.distMix = 1.0f;
            s.distAntialias = 2;
        }
        // Values are stored as the library clamps them, so the echo is what plays.
        else if (what == "drive")
            s.distDrive = std::clamp(num(2, 12.0f), 0.0f, Distortion::kMaxDriveDb);
        else if (what == "bias")
            s.distBias = std::clamp(num(2, 0.0f), -1.0f, 1.0f);
        else if (what == "tight")
        {
            s.distTightHz = std::clamp(num(2, 200.0f), Distortion::kMinTightHz, Distortion::kMaxTightHz);
            s.distTightDb = std::clamp(num(3, 12.0f), 0.0f, Distortion::kMaxTightDb);
        }
        else if (what == "tone")
            s.distTone = std::clamp(num(2, 0.45f * kReplSampleRate), Distortion::kMinToneHz, 0.45f * kReplSampleRate);
        else if (what == "bloom")
        {
            s.distBloom = std::clamp(num(2, 0.5f), 0.0f, 1.0f);
            if (tokens.size() > 3)
                s.distBloomRecovery = std::clamp(num(3, 0.1f), Distortion::kMinBloomRecoverySec,
                                                 Distortion::kMaxBloomRecoverySec);
        }
        else if (what == "sag")
            s.distSag = std::clamp(num(2, 3.0f), 0.0f, Distortion::kMaxSagDb);
        else if (what == "starve")
            s.distStarve = std::clamp(num(2, 0.0f), 0.0f, 1.0f);
        else if (what == "level")
            s.distLevel = std::clamp(num(2, 0.0f), -Distortion::kMaxLevelDb, Distortion::kMaxLevelDb);
        else if (what == "mix")
            s.distMix = std::clamp(num(2, 1.0f), 0.0f, 1.0f);
        else if (what == "aa" && tokens.size() > 2 && parseAntialias(tokens[2]) >= 0)
            s.distAntialias = parseAntialias(tokens[2]);
        else
        {
            std::cout << usage << std::endl;
            return true;
        }
        s.distEnabled = true;
        shared.paramsReady.store(true, std::memory_order_release);
        static const char* kAaNames[] = { "off", "adaa", "2x" };
        std::cout << "Distortion: " << (s.distMode == 1 ? "fuzz" : "od") << " drive=" << s.distDrive
                  << "dB bias=" << s.distBias << " tight=" << s.distTightHz << "Hz/" << s.distTightDb
                  << "dB tone=" << s.distTone << "Hz bloom=" << s.distBloom << "/" << s.distBloomRecovery
                  << "s sag=" << s.distSag << "dB starve=" << s.distStarve
                  << (s.distMode == 1 ? "" : "(fuzz only)") << " level=" << s.distLevel
                  << "dB mix=" << s.distMix << " aa=" << kAaNames[s.distAntialias] << std::endl;
        return true;
    }

    if (cmd == "xover")
    {
        if (tokens.size() > 1 && tokens[1] == "off")
        {
            shared.staging.xoverEnabled = false;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "Crossover OFF" << std::endl;
            return true;
        }
        if (tokens.size() > 2 && tokens[1] == "bands")
        {
            shared.staging.xoverBands = std::clamp(parseInt(tokens[2], 3), 2, 3);
        }
        else if (tokens.size() > 1)
        {
            static const char* kSolo[] = { "low", "mid", "high", "sum" };
            int solo = -1;
            for (int i = 0; i < 4; ++i)
                if (tokens[1] == kSolo[i])
                    solo = i;
            if (solo < 0)
            {
                std::cout << "Usage: xover <low|mid|high|sum> [lowHz] [highHz] | xover bands <2|3> | xover off"
                          << std::endl;
                return true;
            }
            shared.staging.xoverSolo = solo;
            // Stored as the library clamps them, so the echo is what plays.
            if (tokens.size() > 2)
                shared.staging.xoverLow = std::clamp(parseFloat(tokens[2], 200.0f), Crossover::kMinFrequency, 0.45f * kReplSampleRate);
            if (tokens.size() > 3)
                shared.staging.xoverHigh = std::clamp(parseFloat(tokens[3], 2000.0f), Crossover::kMinFrequency, 0.45f * kReplSampleRate);
        }
        shared.staging.xoverEnabled = true;
        shared.paramsReady.store(true, std::memory_order_release);
        static const char* kSoloNames[] = { "low", "mid", "high", "sum" };
        std::cout << "Crossover: " << shared.staging.xoverBands << " bands, solo "
                  << kSoloNames[shared.staging.xoverSolo] << ", " << shared.staging.xoverLow << " / "
                  << std::max(shared.staging.xoverHigh, shared.staging.xoverLow) << " Hz in effect"
                  << (shared.staging.xoverBands == 2 && shared.staging.xoverSolo == 1 ? " (no mid in 2 bands: silent)" : "")
                  << std::endl;
        return true;
    }

    if (cmd == "mbd")
    {
        auto& st = shared.staging;
        const char* usage = "Usage: mbd <on|off> | depth <0-1> | time <scale> | xover <lo> <hi> | "
                            "<low|mid|high|all> <down thr [ratio] | up thr [ratio] [cap] [floor] | "
                            "ar atk rel | gain dB>";
        if (tokens.size() < 2)
        {
            std::cout << usage << std::endl;
            return true;
        }
        const std::string& a = tokens[1];
        int first = -1, last = -1;
        if (a == "low") first = last = 0;
        else if (a == "mid") first = last = 1;
        else if (a == "high") first = last = 2;
        else if (a == "all") { first = 0; last = 2; }

        if (a == "off")
        {
            st.mbdEnabled = false;
            shared.paramsReady.store(true, std::memory_order_release);
            std::cout << "MultibandDynamics OFF" << std::endl;
            return true;
        }
        else if (a == "on")
        {
        }
        else if (a == "depth" && tokens.size() > 2)
            st.mbdDepth = std::clamp(parseFloat(tokens[2], 1.0f), 0.0f, 1.0f);
        else if (a == "time" && tokens.size() > 2)
            st.mbdTimeScale = std::clamp(parseFloat(tokens[2], 1.0f), MultibandDynamics::kMinTimeScale,
                                         MultibandDynamics::kMaxTimeScale);
        else if (a == "xover" && tokens.size() > 3)
        {
            st.mbdXoverLow = std::clamp(parseFloat(tokens[2], 200.0f), Crossover::kMinFrequency, 0.45f * kReplSampleRate);
            st.mbdXoverHigh = std::clamp(parseFloat(tokens[3], 2000.0f), Crossover::kMinFrequency, 0.45f * kReplSampleRate);
        }
        else if (first >= 0 && tokens.size() > 3)
        {
            const std::string& what = tokens[2];
            for (int b = first; b <= last; ++b)
            {
                // Stored as the library clamps them, so the echo below is
                // what plays.
                if (what == "down")
                {
                    st.mbdUpper[b] = std::clamp(parseFloat(tokens[3], -12.0f), -120.0f, 0.0f);
                    if (tokens.size() > 4) st.mbdDownRatio[b] = std::max(parseFloat(tokens[4], 4.0f), 1.0f);
                }
                else if (what == "up")
                {
                    st.mbdLower[b] = std::clamp(parseFloat(tokens[3], -40.0f), -120.0f, 0.0f);
                    if (tokens.size() > 4) st.mbdUpRatio[b] = std::max(parseFloat(tokens[4], 4.0f), 1.0f);
                    if (tokens.size() > 5)
                        st.mbdCap[b] = std::clamp(parseFloat(tokens[5], MultibandDynamics::kDefaultCapDb), 0.0f,
                                                  MultibandDynamics::kMaxCapDb);
                    if (tokens.size() > 6)
                        st.mbdFloor[b] = std::clamp(parseFloat(tokens[6], -90.0f), MultibandDynamics::kLevelFloorDb,
                                                    0.0f);
                }
                else if (what == "ar" && tokens.size() > 4)
                {
                    st.mbdAttack[b] = std::clamp(parseFloat(tokens[3], 0.01f), 1e-4f, 10.0f);
                    st.mbdRelease[b] = std::clamp(parseFloat(tokens[4], 0.1f), 1e-3f, 10.0f);
                }
                else if (what == "gain")
                    st.mbdGain[b] = std::clamp(parseFloat(tokens[3], 0.0f), -40.0f, 40.0f);
                else
                {
                    std::cout << usage << std::endl;
                    return true;
                }
            }
        }
        else
        {
            std::cout << usage << std::endl;
            return true;
        }
        st.mbdEnabled = true;
        shared.paramsReady.store(true, std::memory_order_release);
        static const char* kBand[] = { "low", "mid", "high" };
        // Values in effect: the lower threshold acts as min(lower, upper),
        // the floor as min(floor, lower) (MultibandDynamics.h).
        std::cout << "MultibandDynamics: depth=" << st.mbdDepth << " time=" << st.mbdTimeScale
                  << " xover=" << st.mbdXoverLow << "/" << std::max(st.mbdXoverHigh, st.mbdXoverLow) << std::endl;
        for (int b = 0; b < 3; ++b)
        {
            const float lower = std::min(st.mbdLower[b], st.mbdUpper[b]);
            const float floorDb = std::min(st.mbdFloor[b], lower);
            std::cout << "  " << kBand[b] << ": down " << st.mbdUpper[b] << " dB " << st.mbdDownRatio[b]
                      << ":1, up " << lower << " dB " << st.mbdUpRatio[b] << ":1 cap " << st.mbdCap[b]
                      << " floor " << floorDb << ", A " << st.mbdAttack[b] << " R " << st.mbdRelease[b]
                      << ", gain " << st.mbdGain[b] << " dB" << std::endl;
        }
        return true;
    }

    if (cmd == "loop")
    {
        if (tokens.size() < 2)
        {
            std::cout << "Usage: loop <rec|stop|play|overdub|off> [feedback] [mix]" << std::endl;
            return true;
        }

        if (tokens[1] == "rec")
            shared.staging.loopAction = VoiceParams::LoopAction::Record;
        else if (tokens[1] == "stop")
            shared.staging.loopAction = VoiceParams::LoopAction::Stop;
        else if (tokens[1] == "play")
            shared.staging.loopAction = VoiceParams::LoopAction::Play;
        else if (tokens[1] == "overdub" || tokens[1] == "dub")
            shared.staging.loopAction = VoiceParams::LoopAction::Overdub;
        else if (tokens[1] == "off")
            shared.staging.loopAction = VoiceParams::LoopAction::Off;
        else if (tokens[1] == "feedback" && tokens.size() > 2)
        {
            shared.staging.loopFeedback = parseFloat(tokens[2], 0.8f);
            shared.staging.loopAction = VoiceParams::LoopAction::None;
        }
        else if (tokens[1] == "mix" && tokens.size() > 2)
        {
            shared.staging.loopMix = parseFloat(tokens[2], 1.0f);
            shared.staging.loopAction = VoiceParams::LoopAction::None;
        }

        shared.paramsReady.store(true, std::memory_order_release);
        std::cout << "Loop: " << tokens[1] << std::endl;
        return true;
    }

    if (cmd == "stop")
    {
        shared.staging.source = SourceType::None;
        shared.paramsReady.store(true, std::memory_order_release);
        shared.stopRequested.store(true, std::memory_order_release);
        // Also stop sequencer
        shared.seqStaging.running = false;
        shared.seqReady.store(true, std::memory_order_release);
        return true;
    }

    std::cout << "Unknown command: " << cmd << ". Type 'help' for commands." << std::endl;
    return true;
}

}} // namespace ideath::repl
