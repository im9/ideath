#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <AudioEngine.h>
#include <CommandParser.h>
#include <TrackManager.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <memory>
#include <string>
#include <thread>

using Catch::Matchers::WithinAbs;
using ideath::repl::AudioEngine;
using ideath::repl::SharedState;

namespace {

constexpr float kSampleRate = 44100.0f;
constexpr int kBlock = 128;

// One track driven by command lines, rendered block by block as the audio
// callback does.
struct Track
{
    std::unique_ptr<SharedState> shared = std::make_unique<SharedState>();
    std::unique_ptr<AudioEngine> engine = std::make_unique<AudioEngine>();

    Track() { engine->prepare(kSampleRate); }

    void send(std::initializer_list<const char*> lines)
    {
        for (const char* line : lines)
            REQUIRE(ideath::repl::parseCommand(line, *shared));
    }

    struct Level { float peak = 0.0f; double rms = 0.0; float step = 0.0f; };
    float last = 0.0f;

    Level render(float seconds)
    {
        const int blocks = static_cast<int>(seconds * kSampleRate) / kBlock;
        Level level;
        double sum = 0.0;
        for (int b = 0; b < blocks; ++b)
        {
            engine->applyPendingState(*shared);
            for (int i = 0; i < kBlock; ++i)
            {
                const float x = engine->process().first;
                level.peak = std::max(level.peak, std::fabs(x));
                level.step = std::max(level.step, std::fabs(x - last));
                last = x;
                sum += static_cast<double>(x) * x;
            }
        }
        level.rms = std::sqrt(sum / (blocks * kBlock));
        return level;
    }
};

} // namespace

TEST_CASE("REPL: fm and dxfm sound on a note and stop on release", "[repl][fm]")
{
    // One sine carrier at level 1.  FMSynth scales by 0.85, DXFMSynth by
    // 0.85 / 6 on algorithm 32 (six carriers); the track applies its default
    // volume 0.5 and then the tanh output stage.
    struct Case { const char* line; float carrier; };
    const Case c = GENERATE(Case{"fm 0 1:1 1:0 1:0 1:0", 0.85f},
                            Case{"dxfm 32 1:1", 0.85f / 6.0f});
    INFO(c.line);

    Track track;
    track.send({c.line, "note A3"});
    // The operators rise linearly over 5 ms = 220.5 samples (faster, the
    // onset itself clicks), so the first block (3 ms holds one) stays under
    // 128 / 220.5 of full level.
    CHECK(track.render(0.003f).peak
          <= std::tanh(0.5f * c.carrier * 128.0f / 220.5f));
    track.render(0.1f);
    const float expected = std::tanh(0.5f * c.carrier);
    // The largest sample of a 220 Hz sine is within (π·220/44100)²/2 = 1.2e-4
    // of its peak.
    CHECK_THAT(track.render(0.2f).peak, WithinAbs(expected, 1.3e-4f));

    // Without a track envelope the operators' own release ends the note:
    // −60 dB after 0.2 s, flushed at −100 dB after 0.33 s.
    track.send({"release"});
    track.render(0.4f);
    CHECK(track.render(0.1f).peak == 0.0f);
}

TEST_CASE("REPL: the track envelope alone shapes fm and dxfm", "[repl][fm]")
{
    const char* line = GENERATE("fm 0 1:1 1:0 1:0 1:0", "dxfm 32 1:1");
    INFO(line);

    Track track;
    track.send({line, "env 0.01 0.1 1 1", "note A3"});
    track.render(0.5f);
    track.send({"release"});
    track.render(0.2f);
    const double early = track.render(0.1f).rms;
    track.render(0.2f);
    const double late = track.render(0.1f).rms;
    // Release falls 60 dB in 1 s, so windows 0.3 s apart differ by 18 dB.
    // Rendering whole blocks shifts them by ≤ 2 × 128 samples = 5.8 ms
    // (0.35 dB); the tanh at ≤ −12 dB of 0.425 changes levels by < 0.04 dB.
    CHECK_THAT(20.0 * std::log10(early / late), WithinAbs(18.0, 0.4));
}

TEST_CASE("REPL: changing the fm or dxfm patch on a sounding note does not click", "[repl][fm]")
{
    // Every patch is at most a full-level carrier sum (0.85) at 220 Hz times
    // the volume 0.5; the tanh only makes steps smaller.  Sine slope
    // 2π·220/44100 = 0.0313, plus a linear 1 ms = 44.1-sample fade or a
    // 5 ms attack: at most 1/44.1 = 0.0227 a sample.
    constexpr float kMaxStep = 0.5f * 0.85f * (0.0313f + 0.0227f) + 1e-6f;
    struct Case { const char* first; const char* second; bool replay; };
    const Case c = GENERATE(
        Case{"fm 0 1:1 1:0 1:0 1:0", "fm 0 1:0.2", true},
        Case{"fm 0 1:1 1:0 1:0 1:0", "fm 7 1:1 1:1 1:1 1:1", true},
        Case{"dxfm 32 1:1 1:1 1:1 1:1 1:1 1:1", "dxfm 32 1:0 1:0 1:0 1:0 1:0 1:0", false},
        Case{"dxfm 32 1:1 1:1 1:1 1:1 1:1 1:1", "dxfm 32 1:0.2 1:1 1:1 1:1 1:1 1:1", true});
    INFO(c.first << " -> " << c.second);
    for (int blocks = 40; blocks < 52; ++blocks) // 12 phases of the cycle
    {
        Track track;
        track.send({c.first, "note A3"});
        track.render(static_cast<float>(blocks * kBlock + 1) / kSampleRate);
        track.send({c.second});
        if (c.replay) track.send({"note A3"});
        CHECK(track.render(0.05f).step <= kMaxStep);
    }
}

TEST_CASE("REPL: a finished fm or dxfm note stays silent", "[repl][fm]")
{
    const char* line = GENERATE("fm 0 1:1 1:0 1:0 1:0", "dxfm 32 1:1", "mfm 220");
    INFO(line);
    SECTION("env off after the release")
    {
        Track track;
        track.send({line, "env 0.01 0.1 1 0.05", "note A3"});
        track.render(0.1f);
        track.send({"release"});
        track.render(0.5f); // −60 dB in 50 ms: idle
        track.send({"env off"});
        CHECK(track.render(0.2f).peak == 0.0f);
    }
    SECTION("stop, then the source again")
    {
        const bool env = GENERATE(false, true);
        Track track;
        track.send({line});
        if (env) track.send({"env 0.01 0.1 1 0.05"});
        track.send({"note A3"});
        track.render(0.1f);
        track.send({"stop"});
        track.render(0.5f);
        track.send({"env off", line});
        CHECK(track.render(0.2f).peak == 0.0f);
    }
}

TEST_CASE("REPL: env off during the release does not bring fm or dxfm back", "[repl][fm]")
{
    const char* line = GENERATE("fm 0 1:1 1:0 1:0 1:0", "dxfm 32 1:1");
    INFO(line);
    Track track;
    track.send({line, "env 0.01 0.1 1 1", "note A3"});
    track.render(0.1f);
    track.send({"release"});
    track.render(0.5f);
    const float tail = track.render(0.01f).peak;
    REQUIRE(tail > 0.0f);
    track.send({"env off"});
    CHECK(track.render(0.01f).peak <= tail); // fades from where it stood
    CHECK(track.render(0.2f).peak == 0.0f);
}

TEST_CASE("REPL: under env every fm and dxfm note starts alike", "[repl][fm]")
{
    // The envelope alone sets the onset, 1 ms here, and a note after its
    // release repeats the first bit for bit.
    const char* line = GENERATE("fm 0 1:1 2:0.5 1:0 1:0", "dxfm 32 1:1");
    INFO(line);
    Track track;
    track.send({line, "env 0.001 0.1 1 0.01"});
    float first[2 * kBlock];
    for (int note = 0; note < 2; ++note)
    {
        track.send({"note A3"});
        for (int i = 0; i < 2 * kBlock; ++i)
        {
            if (i % kBlock == 0) track.engine->applyPendingState(*track.shared);
            const float x = track.engine->process().first;
            if (note == 0) first[i] = x;
            else REQUIRE(x == first[i]);
        }
        track.send({"release"});
        track.render(0.2f);
    }
    // 220 Hz peaks after 50 samples, past the 44-sample attack, so the first
    // block reaches full level.  The sample nearest the peak is within
    // (slope / 2)² / 2 of it, the slope being at most twice the carrier's
    // 0.0313 (modulator ratio 2, index 0.5): 4.9e-4.
    float peak = 0.0f;
    for (int i = 0; i < kBlock; ++i) peak = std::max(peak, std::fabs(first[i]));
    const float full = std::tanh(0.5f * 0.85f / (line[0] == 'd' ? 6.0f : 1.0f));
    CHECK(peak >= (1.0f - 5e-4f) * full);
}

TEST_CASE("REPL: the sequencer plays the fm patch that was typed", "[repl][fm]")
{
    // Carrier level 0.2 without any `note` before, accented steps (velocity
    // 1): tanh(0.5·0.85·0.2).
    Track track;
    track.send({"fm 0 1:0.2 1:0 1:0 1:0", "seq A3! A3! 120"});
    track.render(0.1f);
    CHECK_THAT(track.render(0.2f).peak, WithinAbs(std::tanh(0.5f * 0.85f * 0.2f), 1.3e-4f));
}

namespace {

// Two tracks get the same loop commands; the second also gets another
// command, one that changes nothing, after each of them.  Their outputs must
// not differ.
void requireLoopUndisturbed(std::initializer_list<const char*> loopLines)
{
    Track plain;
    Track disturbed;
    for (Track* t : { &plain, &disturbed })
        t->send({"osc saw 220", "vol 0.5"});
    for (const char* line : loopLines)
    {
        plain.send({line});
        disturbed.send({line});
        for (int block = 0; block < 60; ++block) // 0.17 s
        {
            if (block == 25) disturbed.send({"vol 0.5"});
            for (Track* t : { &plain, &disturbed })
                t->engine->applyPendingState(*t->shared);
            INFO("after " << line << ", block " << block);
            for (int i = 0; i < kBlock; ++i)
                REQUIRE(plain.engine->process().first == disturbed.engine->process().first);
        }
    }
}

} // namespace

TEST_CASE("REPL: a loop command runs once", "[repl][loop]")
{
    SECTION("play") { requireLoopUndisturbed({"loop rec", "loop stop", "loop play"}); }
    SECTION("record") { requireLoopUndisturbed({"loop rec", "loop play", "loop stop", "loop play"}); }
    SECTION("overdub") { requireLoopUndisturbed({"loop rec", "loop stop", "loop dub", "loop play"}); }
}

TEST_CASE("REPL: commands in one audio block take effect in order", "[repl]")
{
    // Each pair ends on a sounding note, so the level is that of the same
    // note alone.  Over 0.2 s (≥ 44 cycles) a window that cuts a cycle
    // anywhere moves the mean square by at most one cycle in 44, 2.3 %, and
    // the rms by half of it.
    // The sequence holds its first step for 1.6 s (80 % of a beat at 30 BPM)
    // at velocity 0.7, so a step in place of the note is 3 dB too low.
    struct Case { const char* setup; const char* before; const char* first; const char* second; };
    const char* env = "env 0.001 0.01 1 0.01";
    const char* seq = "seq A3 A3 30";
    const Case c = GENERATE_COPY(Case{"osc saw 220", "note A3", "stop", "osc saw 330"},
                                 Case{env, "note A3", "release", "note A4"},
                                 Case{env, seq, "seq stop", "note A4"},
                                 Case{env, "note A3", seq, "note A4"});
    INFO(c.before << ", " << c.first << ", " << c.second);

    Track alone;
    Track track;
    for (Track* t : { &alone, &track })
        t->send({"osc saw 220", c.setup});
    track.send({c.before});
    track.render(0.2f);
    track.send({c.first, c.second});
    alone.send({c.second});
    for (Track* t : { &alone, &track })
        t->render(0.1f); // fades and envelopes, 10 ms, long settled
    const double expected = alone.render(0.2f).rms;
    REQUIRE(expected > 0.1); // a saw at volume 0.5: 0.5 / √3 = 0.29 before the tanh
    CHECK_THAT(track.render(0.2f).rms, WithinAbs(expected, 0.012 * expected));
}

TEST_CASE("REPL: a note released in the same audio block ends", "[repl]")
{
    // Releases flush at −100 dB, 5/3 of their time to −60 dB: 0.33 s for the
    // operators' 0.2 s, sooner for the envelope's 10 ms.
    struct Case { const char* source; const char* env; };
    const Case c = GENERATE(Case{"osc saw 220", "env 0.001 0.01 1 0.01"},
                            Case{"fm 0 1:1 1:0 1:0 1:0", "env off"},
                            Case{"mfm 220", "env off"});
    INFO(c.source);
    Track track;
    track.send({c.source, c.env, "note A3", "release"});
    track.render(0.4f);
    CHECK(track.render(0.1f).peak == 0.0f);
}

TEST_CASE("REPL: stop lifts the bow", "[repl][bowed]")
{
    // At damping 1 the string rings 1 s to −60 dB, so 2 s after the stop it
    // is 120 dB down, under −80 dB of the bowed level with room for the bow
    // to settle; a bow still down keeps it there.
    Track track;
    track.send({"bowed 220 0.6 0.1 1", "note A3"});
    track.render(0.5f);
    const double bowed = track.render(0.2f).rms;
    REQUIRE(bowed > 0.01); // it speaks
    track.send({"stop"});
    track.render(0.1f);
    track.send({"bowed 220 0.6 0.1 1"});
    track.render(2.0f);
    CHECK(track.render(0.2f).rms < 1e-4 * bowed);
}

TEST_CASE("REPL: loop commands in one audio block all run, in order", "[repl][loop]")
{
    // The stop must survive the commands after it: a loop at mix 1 hides the
    // source, a recording that goes on lets it through.
    Track saw;
    Track noise;
    for (Track* t : { &saw, &noise })
    {
        t->send({"osc saw 220", "loop mix 1", "loop rec"});
        t->render(0.2f);
        t->send({"loop stop"});
        for (int i = 0; i < 100; ++i) t->send({"loop play"});
        t->render(0.01f);
    }
    noise.send({"noise"});
    saw.engine->applyPendingState(*saw.shared);
    noise.engine->applyPendingState(*noise.shared);
    for (int i = 0; i < 8820; ++i) // 0.2 s, a whole loop
        REQUIRE(saw.engine->process().first == noise.engine->process().first);
}

TEST_CASE("REPL: bank rebuilds after a preset", "[repl][bank]")
{
    // Whatever bank was built before, `bank harm` plays the harmonic one.
    // Both tracks get their commands in the same blocks, so their phases
    // agree; the filter's memory of the old bank and the 10 ms swap fade are
    // gone after 1 s, up to rounding (1e-5 = −100 dB).
    Track same;
    Track other;
    same.send({"bank harm 220"});
    other.send({"bank drawn 220"});
    for (Track* t : { &same, &other })
    {
        t->render(0.5f);
        t->send({"preset acid", "env off", "bankpos 7", "bank harm 220"});
        t->render(1.0f);
        t->engine->applyPendingState(*t->shared);
    }
    float peak = 0.0f;
    for (int i = 0; i < 4410; ++i)
    {
        const float x = same.engine->process().first;
        peak = std::max(peak, std::fabs(x));
        REQUIRE_THAT(other.engine->process().first, WithinAbs(x, 1e-5f));
    }
    CHECK(peak > 0.01f); // −40 dB: something was compared
}

TEST_CASE("REPL: settings changed while a sequence plays leave its notes alone", "[repl][seq]")
{
    // A command that sets a value to what it already is must not be heard at
    // all: not in the pitch, the level or the gate, with a track envelope or
    // without.
    const char* env = GENERATE("env off", "env 0.001 0.01 1 0.01");
    INFO(env);
    Track plain;
    Track disturbed;
    for (Track* t : { &plain, &disturbed })
        t->send({"osc saw 440", env, "vol 0.5", "seq gate 50", "seq A2 E3 - 300"});
    // 300 BPM: 8820 samples a step, gate 4410.
    for (int block = 0; block < 400; ++block) // 1.2 s, two rounds
    {
        if (block % 7 == 3) disturbed.send({"vol 0.5"});
        if (block % 11 == 5) disturbed.send({"osc saw 440"}); // the steps' pitch stays
        for (Track* t : { &plain, &disturbed })
            t->engine->applyPendingState(*t->shared);
        INFO("block " << block);
        for (int i = 0; i < kBlock; ++i)
            REQUIRE(plain.engine->process().first == disturbed.engine->process().first);
    }
}

TEST_CASE("REPL: a stopped sequence stays silent until the next note or source", "[repl][seq]")
{
    // The gain fades to 99.3 % in 5 ms, so to 0 (snapped at 1e-5) within
    // 12 ms, whether the gate was open or closed at the stop.
    const float stopAt = GENERATE(0.05f, 0.15f); // of a 0.2 s step, gate 50 %
    INFO("stopped at " << stopAt);
    Track track;
    track.send({"osc saw 440", "seq gate 50", "seq A2 E3 300"});
    track.render(stopAt);
    track.send({"seq stop"});
    track.render(0.05f);
    CHECK(track.render(0.1f).peak == 0.0f);
    track.send({"vol 0.5"});
    CHECK(track.render(0.1f).peak == 0.0f);
    track.send({"osc saw 440"});
    CHECK(track.render(0.1f).peak > 0.2f); // tanh(0.5) = 0.46 once faded in
}

namespace {

// Rising zero crossings of the rendered signal, as a frequency.
double crossingRate(Track& track, float seconds)
{
    const int blocks = static_cast<int>(seconds * kSampleRate) / kBlock;
    int count = 0;
    double first = 0.0;
    double lastAt = 0.0;
    float prev = 0.0f;
    for (int b = 0; b < blocks; ++b)
    {
        track.engine->applyPendingState(*track.shared);
        for (int i = 0; i < kBlock; ++i)
        {
            const float x = track.engine->process().first;
            if (prev < 0.0f && x >= 0.0f)
            {
                lastAt = b * kBlock + i - x / (x - prev);
                if (count++ == 0) first = lastAt;
            }
            prev = x;
        }
    }
    return count < 2 ? 0.0 : (count - 1) * kSampleRate / (lastAt - first);
}

} // namespace

TEST_CASE("REPL: fm and dxfm follow the pitch envelope and portamento", "[repl][fm]")
{
    const char* source = GENERATE("fm 0 1:1 1:0 1:0 1:0", "dxfm 32 1:1");
    INFO(source);

    // penv: 24 semitones up, −60 dB in 1 s.  The pitch averaged over the
    // first 50 ms: the envelope is there between 1 and 10^(−3·0.05) = 0.71,
    // so 24 to 17 semitones up, a factor of 2.66 to 4.
    Track sweep;
    sweep.send({source, "penv 24 1", "note A3"});
    const double start = crossingRate(sweep, 0.05f);
    CHECK(start > 220.0 * 2.66);
    CHECK(start < 220.0 * 4.0);
    sweep.render(2.0f); // −120 dB of 24 semitones: 2.4e-5 st
    // What is left of the envelope: 1.4e-6 of the pitch, 3e-4 Hz.  The float
    // phase rounds by up to 3e-8 of a cycle per step of 5e-3 cycles: 6e-6 of
    // the pitch, 1.3e-3 Hz.  The two end crossings add 1e-4 samples in 8820.
    CHECK_THAT(crossingRate(sweep, 0.2f), WithinAbs(220.0, 0.002));

    // porta: 99.3 % of the way in the set time.  The first 50 ms of a 0.5 s
    // glide from 220 to 440 Hz cover 1 − e^(−5·0.1) = 39 % at most.
    Track glide;
    glide.send({source, "porta 0.5", "note A3"});
    glide.render(1.0f);
    glide.send({"note A4"});
    const double early = crossingRate(glide, 0.05f);
    CHECK(early > 220.0);
    CHECK(early < 220.0 * 1.4);
}

TEST_CASE("REPL: effects switched on again start empty", "[repl][effects]")
{
    // One track had the effect on a loud saw before, the other never: from
    // the moment it is switched on (again) both must sound the same.
    struct Case { const char* on; const char* off; };
    const Case c = GENERATE(Case{"delay 0.1 0.8", "delay off"},
                            Case{"tape 0.1 0.8", "tape off"},
                            Case{"comb 0.05 0.95", "comb off"},
                            Case{"allpass 0.05 0.9", "allpass off"},
                            Case{"chorus 0.5 3", "chorus off"},
                            Case{"phaser 0.5 1", "phaser off"},
                            Case{"granular 40 0.1", "granular off"},
                            Case{"filter bp 300 20", "filter off"},
                            Case{"formant 2.5", "formant off"},
                            Case{"comp -30 8 0.001 1", "comp off"},
                            Case{"mbd on", "mbd off"},
                            Case{"crush 8 5", "crush off"},
                            Case{"sat 3 2x", "sat off"},
                            Case{"fold 3 2x", "fold off"},
                            Case{"shape asym 4 0.5", "shape off"},
                            Case{"dist fuzz", "dist off"},
                            Case{"xover low", "xover off"},
                            Case{"reverb room 0.9 0.2 0.5", "reverb off"},
                            Case{"reverb hall 0.9 0.2 0.5", "reverb off"},
                            Case{"reverb shimmer 0.9 0.2 0.5", "reverb off"},
                            Case{"reverb spring 0.9 0.2 0.5", "reverb off"});
    INFO(c.on);
    Track before;
    Track never;
    for (Track* t : { &before, &never })
        t->send({"osc saw 220"});
    before.send({c.on});
    before.render(0.3f);
    never.render(0.3f);
    CHECK(before.last != never.last); // the effect did something
    before.send({c.off});
    before.render(0.05f);
    never.render(0.05f);
    for (int block = 0; block < 100; ++block) // 0.3 s
    {
        for (Track* t : { &before, &never })
        {
            if (block == 0) t->send({c.on});
            t->engine->applyPendingState(*t->shared);
        }
        INFO("block " << block);
        for (int i = 0; i < kBlock; ++i)
            REQUIRE(before.engine->process() == never.engine->process());
    }
}

TEST_CASE("REPL: reverbs and echoes ring on however the sound ends", "[repl][effects]")
{
    struct Case { const char* on; float t60; };
    // T60: the tank reverbs 0.5 x 60^0.5 s; the echoes 0.1 s x 60 dB / 1.94 dB
    // a repeat (tape: feedback x its default drive of 2, once the saturation
    // is over).  (room has no formula in its interface; 1 s is under it.)
    const Case c = GENERATE(Case{"reverb hall 0.5 0.2 0.5", 3.9f},
                            Case{"reverb shimmer 0.5 0.2 0.5", 3.9f},
                            Case{"reverb spring 0.5 0.2 0.5", 3.9f},
                            Case{"reverb room 0.9 0.2 0.5", 1.0f},
                            Case{"delay 0.1 0.8", 3.1f},
                            Case{"tape 0.1 0.4", 3.1f});
    const char* env = GENERATE("env off", "env 0.001 0.01 1 0.01");
    const char* end = GENERATE("stop", "seq stop", "rest");
    INFO(c.on << ", " << env << ", " << end);
    Track track;
    track.send({"osc saw 220", c.on, env, "seq gate 50"});
    if (end == std::string("rest"))
        track.send({"seq A3 - - - 60"}); // the gate closes at 0.5 s
    else
        track.send({"seq A3 A3 60"});
    track.render(0.45f);
    const double playing = track.render(0.05f).rms;
    if (end != std::string("rest"))
        track.send({end});
    track.render(0.02f); // the end itself: 9.2 ms
    // Within 0.12 s the tail falls by 60 x 0.12 / T60 dB at most, the source
    // (dry and wet mixed half and half) was no louder than the wet at that
    // level: 20 dB on top leave room for a tail not yet built up.
    const double tail = track.render(0.1f).rms;
    CHECK(tail > playing * std::pow(10.0, -(60.0 * 0.12 / c.t60 + 20.0) / 20.0));
    // And it does die away: by 20 dB at the least in the time for 30.
    track.render(0.5f * c.t60 * (c.t60 > 1.0f ? 1.0f : 4.0f));
    CHECK(track.render(0.1f).rms < 0.1 * tail);
}

TEST_CASE("REPL: stop lets a self-sustaining tail go", "[repl][effects]")
{
    // Tape: feedback x drive of 1.8 holds the echoes at the saturation's
    // level; let go at 0.8 a repeat, 40 repeats take 77 dB off.  Granular:
    // sound-on-sound at 1 keeps the 2 s buffer; written over, it is empty
    // after 2 s and the last grain (0.1 s).
    const char* effect = GENERATE("tape 0.1 0.9", "tape 0.1 -0.9", "granular 20 0.1");
    const bool granular = effect[0] == 'g';
    INFO(effect);
    Track track;
    track.send({"osc saw 220", effect});
    track.render(2.5f);
    if (granular) track.send({"granular sos 1", "granular mix 1"});
    track.render(0.1f);
    track.send({"seq A3 60", "seq stop"}); // the source alone ends: held
    track.render(4.0f);
    const double held = track.render(0.2f).rms;
    CHECK(held > 1e-2);
    track.send({"stop"});
    track.render(4.0f);
    CHECK(track.render(0.2f).rms < 1e-3 * held);

    // Played again, the tape holds again; the buffer, whose hold `stop` ended
    // as it does a freeze, takes the new sound.
    track.send({"osc saw 220"});
    track.render(2.5f);
    if (!granular)
    {
        track.send({"seq A3 60", "seq stop"});
        track.render(4.0f);
    }
    CHECK(track.render(0.2f).rms > 0.5 * held);
}

TEST_CASE("REPL: a tremolo runs on over the tail", "[repl][effects]")
{
    // 1 Hz on the level at full depth: 1.2 s in, 0.7 s after the stop, it is
    // at its top, within 1 - cos(2 pi x 0.05) = 5 % of twice the level (tanh
    // takes under 1 % off a tail below 0.1).  Started over at the stop it
    // would be at the bottom, 0.
    double rms[2];
    for (const bool tremolo : { false, true })
    {
        Track track;
        track.send({"osc saw 220", "reverb hall 0.5 0.2 0.5"});
        if (tremolo) track.send({"lfo sine 1 vol 100"});
        track.render(0.5f);
        track.send({"stop"});
        track.render(0.7f);
        rms[tremolo] = track.render(0.1f).rms;
    }
    CHECK_THAT(rms[1] / rms[0], WithinAbs(2.0, 0.12));
}

TEST_CASE("REPL: the next note plays into the old tail", "[repl][effects]")
{
    // The tail does not depend on whether another source is picked meanwhile:
    // with the envelope keeping that one silent, both tracks sound the same.
    const char* effect = GENERATE("reverb hall 0.9 0.2 1", "delay 0.1 0.8", "chorus 0.5 3");
    INFO(effect);
    Track rest;
    Track next;
    for (Track* t : { &rest, &next })
    {
        t->send({"osc saw 220", "env 0.001 0.01 1 0.01", effect, "note A3"});
        t->render(0.5f);
        t->send({"stop"});
    }
    next.send({"osc square 330"});
    for (int block = 0; block < 100; ++block)
    {
        rest.engine->applyPendingState(*rest.shared);
        next.engine->applyPendingState(*next.shared);
        INFO("block " << block);
        for (int i = 0; i < kBlock; ++i)
            REQUIRE(rest.engine->process() == next.engine->process());
    }
}

TEST_CASE("REPL: nothing of the old source comes back after stop", "[repl][effects]")
{
    // Whatever shapes the source keeps a remainder of it, behind a note with a
    // release of 1 s.
    const char* effect = GENERATE("vol 0.5", "filter bp 300 20", "formant 2.5",
                                  "comp -30 8 0.001 1", "mbd on", "crush 8 5", "sat 3 2x",
                                  "fold 3 2x", "shape asym 4 0.5", "dist od", "dist fuzz",
                                  "xover low");
    // The next source in a later block, or right behind the stop.
    const bool together = GENERATE(false, true);
    INFO(effect << (together ? ", together" : ", later"));
    Track track;
    track.send({"osc saw 220", "env 0.001 0.01 1 1", "note A3", effect});
    track.render(0.5f);
    // -60 dB: there is something to leave behind, far above the bound below.
    CHECK(track.render(0.3f).peak > 1e-3f);
    track.send({"stop"});
    if (!together) track.render(0.1f);
    track.send({"osc saw 220"}); // no note: the envelope keeps it silent
    // The fade-out is over once the gain, e^(-t/1 ms), is under 1e-4: 9.2 ms.
    track.render(0.015f);
    // Only denormal guards of 1e-25 per sample may remain.
    CHECK(track.render(0.5f).peak < 1e-15f);
}

TEST_CASE("REPL: a string, a bell or a sweep does not outlive stop", "[repl][effects]")
{
    const char* source = GENERATE("pluck 110 5 0", "modal 220 8 5", "bowed 110", "ping 110",
                                  "fm 0 1:1 1:0 1:0 1:0", "dxfm 32 1:1");
    INFO(source);
    Track track;
    track.send({source, "note A2"});
    CHECK(track.render(0.1f).peak > 1e-3f); // as above
    track.send({"stop", source});
    track.render(0.015f);
    CHECK(track.render(0.2f).peak < 1e-15f);
}

TEST_CASE("REPL: modulation starts over after stop", "[repl][effects]")
{
    // A pitch envelope or a one-shot function of 24 semitones, still near its
    // top at the stop.
    const char* mod = GENERATE("penv 24 10", "fg 0.001 10 0 oneshot pitch 2400");
    INFO(mod);
    Track sweep;
    sweep.send({"multiwt sine 220", mod, "note A3"});
    sweep.render(0.1f);
    sweep.send({"stop", "multiwt sine 220"});
    sweep.render(0.05f);
    // One crossing more or less in 0.2 s would be 5 Hz.
    CHECK_THAT(crossingRate(sweep, 0.2f), WithinAbs(220.0, 5.0));

    // A square LFO of 0.5 Hz on the pitch: an octave up for 1 s, then down.
    Track lfo;
    lfo.send({"multiwt sine 220", "lfo square 0.5 pitch 1200"});
    lfo.render(1.2f);
    CHECK_THAT(crossingRate(lfo, 0.2f), WithinAbs(110.0, 5.0));
    lfo.send({"stop", "multiwt sine 220"});
    lfo.render(0.05f);
    CHECK_THAT(crossingRate(lfo, 0.2f), WithinAbs(440.0, 5.0));
}

TEST_CASE("REPL: a frozen reverb or granular does not come back empty", "[repl][effects]")
{
    struct Case { const char* on; const char* freeze; const char* off; };
    const Case c = GENERATE(Case{"reverb room 0.9 0.2 1", "reverb freeze", "reverb off"},
                            Case{"reverb hall 0.9 0.2 1", "reverb freeze", "reverb off"},
                            Case{"reverb shimmer 0.9 0.2 1", "reverb freeze", "reverb off"},
                            Case{"reverb spring 0.9 0.2 1", "reverb freeze", "reverb off"},
                            Case{"granular 40 0.1 0 0.5 1", "granular freeze on", "granular off"});
    const bool stop = GENERATE(false, true);
    INFO(c.on << (stop ? ", stop" : ", off"));
    Track track;
    track.send({"osc saw 220", c.on});
    track.render(0.3f);
    track.send({c.freeze});
    track.render(0.1f);
    track.send({stop ? "stop" : c.off});
    track.render(0.02f); // the fade-out of a stop: 9.2 ms
    track.send({stop ? "osc saw 220" : c.on});
    track.render(0.1f);
    // Fully wet: an empty tank or buffer with its input shut gives 1e-25.
    // Anything above -60 dB can only have come in since, or be what the stop
    // left to ring.
    CHECK(track.render(0.5f).peak > 1e-3f);

    // Off and on, it sounds as if it had never been there, let alone frozen.
    if (!stop)
    {
        Track again;
        Track never;
        for (Track* t : { &again, &never })
            t->send({"osc saw 220"});
        again.send({c.on, c.freeze});
        again.render(0.1f);
        never.render(0.1f);
        again.send({c.off});
        again.render(0.02f);
        never.render(0.02f);
        again.send({c.on});
        never.send({c.on});
        for (int block = 0; block < 40; ++block)
        {
            again.engine->applyPendingState(*again.shared);
            never.engine->applyPendingState(*never.shared);
            for (int i = 0; i < kBlock; ++i)
                REQUIRE(again.engine->process() == never.engine->process());
        }
    }

    // Another reverb is not entered frozen either.
    if (!stop && c.off == std::string("reverb off"))
    {
        track.send({"reverb freeze", c.on == std::string("reverb hall 0.9 0.2 1")
                                         ? "reverb room 0.9 0.2 1" : "reverb hall 0.9 0.2 1"});
        track.render(0.1f);
        CHECK(track.render(0.5f).peak > 1e-3f);
    }
}

TEST_CASE("REPL: stop fades the source out", "[repl]")
{
    // A sine of amplitude 0.5 at 100 Hz moves by up to 0.5 * 2 pi 100 / sr =
    // 0.0071 a sample; the gain, e^(-t/1 ms), by up to 1 - e^(-1/44.1) =
    // 2.24 % of 0.5 = 0.0112.  tanh only makes it less.
    Track track;
    track.send({"multiwt sine 100"});
    track.render(0.1025f); // stops near a peak
    track.send({"stop"});
    CHECK(track.render(0.05f).step < 0.0071f + 0.0112f);
    CHECK(track.last == 0.0f);
}

TEST_CASE("REPL: a note right after stop is kept", "[repl]")
{
    // It comes while the old source still fades, before the new one.
    Track track;
    track.send({"env 0.001 0.1 1 0.3", "osc saw 440", "note A3"});
    track.render(0.1f);
    track.send({"stop"});
    track.render(0.003f);
    track.send({"note A3"});
    track.render(0.05f);
    track.send({"osc saw 440"});
    track.render(0.02f);
    CHECK(track.render(0.1f).peak > 0.4f); // a saw of 0.5: tanh(0.5) = 0.46
}

TEST_CASE("REPL: a sequence stopped in the same block does not take notes with it", "[repl][seq]")
{
    const bool note = GENERATE(false, true);
    INFO((note ? "note" : "source"));
    Track track;
    track.send({"osc saw 440", "seq A2 E3 60"});
    track.render(0.2f);
    if (note)
        track.send({"seq stop", "note C4", "seq stop"});
    else
        track.send({"stop", "osc saw 440", "seq stop"});
    track.render(0.05f);
    CHECK(track.render(0.1f).peak > 0.4f); // tanh(0.5) = 0.46

    // Started and stopped at once: nothing is left running.
    Track none;
    none.send({"osc saw 440", "seq A2 E3 300", "seq stop"});
    none.render(0.05f);
    CHECK(none.render(0.5f).peak == 0.0f);
}

TEST_CASE("REPL: env off does not bring back what the sequence silenced", "[repl][seq]")
{
    const bool stopped = GENERATE(false, true);
    INFO((stopped ? "after seq stop" : "in a rest"));
    Track track;
    track.send({"osc saw 440", "env 0.01 0.1 0.7 0.3", "seq gate 50", "seq A2 - - - 60"});
    track.render(0.2f);
    if (stopped) track.send({"seq stop"});
    else track.render(0.4f); // the gate closes at 0.5 s
    track.render(0.05f);     // into the release of 0.3 s
    const float before = track.last;
    track.send({"env off"});
    // On from the level of the envelope: a saw's flank (at most its height,
    // 2 x 0.5 x the envelope <= 0.7 x velocity 0.7) and no more.
    const auto level = track.render(0.02f);
    CHECK(level.peak <= 0.5f * 0.7f * 0.7f);
    CHECK(std::fabs(before) <= 0.5f * 0.7f * 0.7f);
    CHECK(track.render(0.5f).peak == 0.0f); // 5 ms fade, as above
}

TEST_CASE("REPL: a sequence that starts with a rest is silent there", "[repl][seq]")
{
    const char* env = GENERATE("env off", "env 0.001 0.01 1 0.01");
    const bool playing = GENERATE(false, true); // else a drone
    INFO(env << (playing ? ", over a step" : ", over a drone"));
    Track track;
    track.send({"osc saw 440", env});
    if (playing) track.send({"seq A2 E3 60"});
    track.render(0.2f);
    track.send({"seq - C3 60"});
    track.render(0.05f); // 5 ms gain fade or 10 ms release
    CHECK(track.render(0.5f).peak == 0.0f);
    track.send({"seq stop"});
    CHECK(track.render(1.0f).peak == 0.0f);
}

TEST_CASE("REPL: a new fm or dxfm note does not bend the one it fades out", "[repl][fm]")
{
    // For 1 ms the old note goes on; it must not matter which note follows.
    const char* source = GENERATE("fm 0 1:1 1:0 1:0 1:0", "dxfm 32 1:1");
    INFO(source);
    Track low;
    Track high;
    for (Track* t : { &low, &high })
    {
        t->send({source, "note A3"});
        t->render(0.1f);
    }
    low.send({"note A2"});
    high.send({"note A6"});
    low.engine->applyPendingState(*low.shared);
    high.engine->applyPendingState(*high.shared);
    for (int i = 0; i < 43; ++i) // of 44.1 samples
        REQUIRE(low.engine->process() == high.engine->process());
}

TEST_CASE("REPL: a source picked after env off stays out of a rest", "[repl][seq][fm]")
{
    const char* source = GENERATE("fm 0 1:1 1:0 1:0 1:0", "dxfm 32 1:1", "mfm 220", "multiwt sine 220");
    const bool together = GENERATE(false, true);
    INFO(source << (together ? ", together" : ", one after the other"));
    Track track;
    track.send({source, "env 0.01 0.1 0.7 0.3", "seq gate 50", "seq A2 - - - 60"});
    track.render(0.55f); // the gate closed at 0.5 s
    track.send({"env off"});
    if (!together) track.render(0.003f);
    track.send({"osc saw 440"});
    track.render(0.05f); // 5 ms gain fade
    CHECK(track.render(0.2f).peak == 0.0f); // the next step comes at 1 s
}

TEST_CASE("REPL: env off in a step's release goes on from its level", "[repl][seq][fm]")
{
    // At several points of the 401-sample period, so that some are near a
    // peak.  The sine of 0.5 x 0.85 x velocity 0.7 = 0.2975, under an envelope
    // of at most 0.7, moves by its slope (2 pi 110 / sr = 0.0157), the gain's
    // 5 ms fade (1 - e^(-1/44.1) = 0.0224) and the operators' linear 1 ms
    // fade (1/44.1 = 0.0227 of full level).
    const int extra = GENERATE(0, 1, 2, 3, 4, 5, 6, 7);
    INFO("after " << extra << " more blocks");
    Track track;
    track.send({"fm 0 1:1 1:0 1:0 1:0", "env 0.01 0.1 0.7 0.3", "seq gate 50", "seq A2 - - - 60"});
    track.render(0.52f); // the gate closed at 0.5 s
    for (int i = 0; i < extra; ++i)
        track.render(1.01f * kBlock / kSampleRate);
    track.send({"env off"});
    CHECK(track.render(0.02f).step <= 0.2975f * (0.7f * (0.0157f + 0.0224f) + 0.0227f));

    // Another source at the same moment starts at that level too: a saw of
    // 0.5 x velocity 0.7 x envelope 0.7.
    Track other;
    other.send({"fm 0 1:1 1:0 1:0 1:0", "env 0.01 0.1 0.7 0.3", "seq gate 50", "seq A2 - - - 60"});
    other.render(0.52f);
    other.send({"env off", "osc saw 440"});
    CHECK(other.render(0.02f).peak <= 0.5f * 0.7f * 0.7f);
}

TEST_CASE("REPL: env off keeps what was asked for since the sequence stopped", "[repl][seq]")
{
    const char* line = GENERATE("osc saw 440", "note A4");
    INFO(line);
    Track track;
    track.send({"osc saw 440", "env 0.001 0.01 1 0.01", "seq A2 E3 300"});
    track.render(0.1f);
    track.send({"seq stop"});
    track.render(0.1f);
    track.send({line});
    track.render(0.05f);
    track.send({"env off"});
    track.render(0.05f);
    CHECK(track.render(0.1f).peak > 0.4f); // tanh(0.5) = 0.46
}

TEST_CASE("REPL: stop ends a freeze and fades the loop", "[repl][effects][loop]")
{
    // A frozen reverb would sound for ever: 30 dB down after half its T60 of
    // 3.9 s once it is let go, with 10 dB of room for beating partials.
    Track frozen;
    frozen.send({"osc saw 220", "reverb hall 0.5 0.2 1"});
    frozen.render(0.5f);
    frozen.send({"reverb freeze"});
    frozen.render(0.3f);
    frozen.send({"stop"});
    const double held = frozen.render(0.1f).rms;
    CHECK(held > 1e-3);
    frozen.render(1.95f);
    CHECK(frozen.render(0.1f).rms < 0.1 * held);

    // A loop of a sine, alone: slope and fade as for a stopped source, though
    // the source's gain is down already.
    Track loop;
    loop.send({"multiwt sine 100", "loop rec"});
    loop.render(0.4f);
    loop.send({"loop stop", "loop mix 1", "loop play", "seq A2 60", "seq stop"});
    loop.render(0.1025f);
    loop.send({"stop"});
    CHECK(loop.render(0.05f).step < 0.0071f + 0.0112f);
    CHECK(loop.last == 0.0f);
}

TEST_CASE("REPL: stop stops the loop", "[repl][loop]")
{
    // The envelope keeps the source silent, so only the loop could sound.
    const auto afterStop = [](std::initializer_list<const char*> stop) {
        auto track = std::make_unique<Track>();
        track->send({"osc saw 220", "loop rec"});
        track->render(0.2f);
        track->send({"loop stop", "loop mix 1", "loop play"});
        CHECK(track->render(0.1f).peak > 0.4f); // tanh(0.5) = 0.46
        track->send(stop);
        track->send({"env 0.001 0.01 1 0.01", "osc saw 440"});
        track->render(0.05f);
        CHECK(track->render(0.4f).peak < 1e-15f); // denormal guards
        track->send({"loop play"});
        return track;
    };
    CHECK(afterStop({"stop"})->render(0.4f).peak > 0.4f); // the recording is kept
    CHECK(afterStop({"loop off", "stop"})->render(0.4f).peak < 1e-15f); // unless cleared
}

TEST_CASE("REPL: granular frozen before it is switched on takes sound in", "[repl][effects]")
{
    Track track;
    track.send({"osc saw 220", "granular freeze on", "granular 40 0.08 0 0.5 1"});
    track.render(0.1f);
    CHECK(track.render(0.5f).peak > 1e-3f); // an empty buffer gives 0
}

TEST_CASE("REPL: a note keeps its pitch when a source follows at once", "[repl][seq]")
{
    // While the sequence runs the source's pitch is for later.
    Track track;
    track.send({"multiwt sine 440", "seq A2 20"}); // 3 s a step
    track.render(0.2f);
    track.send({"note A3", "multiwt sine 1000"});
    track.render(0.05f);
    // One crossing more or less in 0.2 s would be 5 Hz.
    CHECK_THAT(crossingRate(track, 0.2f), WithinAbs(220.0, 5.0));
}

namespace {

// Posts an event alone, as the audio thread sees it when a block starts
// between the two halves of a command.
void postAlone(SharedState& shared, ideath::repl::TrackEvent event)
{
    const unsigned n = shared.eventCount.load();
    shared.events[n % SharedState::kEventQueueSize] = event;
    shared.eventCount = n + 1;
}

} // namespace

TEST_CASE("REPL: a stop seen before its settings clears the track", "[repl][effects]")
{
    // The gain is down already, the source still set.
    Track track;
    track.send({"osc saw 220", "dist od", "seq A2 E3 300"});
    track.render(0.5f);
    track.send({"seq stop"});
    track.render(0.1f);
    postAlone(*track.shared, ideath::repl::TrackEvent::Stop);
    track.render(0.02f);
    track.send({"env 0.001 0.01 1 0.01", "osc saw 220"});
    CHECK(track.render(0.5f).peak < 1e-15f); // denormal guards
}

TEST_CASE("REPL: a sequence seen before its event starts once", "[repl][seq]")
{
    // The block takes the new steps on the event of the old ones; the event
    // of the new ones must not start them over, unless they were stopped.
    const bool stopped = GENERATE(false, true);
    INFO((stopped ? "stopped between" : "running"));
    Track early;
    Track plain;
    early.send({"osc saw 440", "seq A2 E3 300"});
    plain.send({"osc saw 440", "seq C3 G3 300"});
    early.shared->seqStaging = plain.shared->seqStaging;
    early.shared->sequence.publish(early.shared->seqStaging);
    early.render(0.1f);
    plain.render(0.1f);
    if (stopped)
        for (Track* t : { &early, &plain })
            postAlone(*t->shared, ideath::repl::TrackEvent::SequenceStop);
    postAlone(*early.shared, ideath::repl::TrackEvent::SequenceStart);
    if (stopped) plain.send({"seq C3 G3 300"});
    float peak = 0.0f;
    for (int block = 0; block < 100; ++block)
    {
        early.engine->applyPendingState(*early.shared);
        plain.engine->applyPendingState(*plain.shared);
        for (int i = 0; i < kBlock; ++i)
        {
            const float x = plain.engine->process().first;
            REQUIRE(early.engine->process().first == x);
            peak = std::max(peak, std::fabs(x));
        }
    }
    CHECK(peak > 0.3f); // 0.5 x velocity 0.7: tanh(0.35) = 0.34
}

TEST_CASE("REPL: fm and dxfm steps start on their pitch", "[repl][seq][fm]")
{
    // Without portamento a step must not glide in from the one before: after
    // steps of different pitch the same step plays bit for bit the same.
    const char* source = GENERATE("fm 0 1:1 1:0 1:0 1:0", "dxfm 32 1:1");
    INFO(source);
    Track low;
    Track high;
    low.send({source, "seq gate 50", "seq A1 A4 300"});
    high.send({source, "seq gate 50", "seq A5 A4 300"});
    const int second = 8820; // samples in a step
    float peak = 0.0f;
    for (int i = 0; i < 2 * second; ++i)
    {
        if (i % kBlock == 0)
            for (Track* t : { &low, &high })
                t->engine->applyPendingState(*t->shared);
        const float a = low.engine->process().first;
        const float b = high.engine->process().first;
        // The old note, long faded out, has 1 ms to give way.
        if (i < second + 50) continue;
        REQUIRE(a == b);
        peak = std::max(peak, std::fabs(a));
    }
    CHECK(peak > 0.03f); // dxfm: tanh(0.5 x 0.85 / 6 x velocity 0.7) = 0.05
}

TEST_CASE("REPL: solo overrides mute", "[repl]")
{
    auto tracks = std::make_unique<ideath::repl::TrackManager>();
    tracks->prepare(kSampleRate);
    REQUIRE(ideath::repl::parseCommand("osc saw 220", tracks->getShared(0)));
    tracks->getMix(0).muted = true;
    const auto peak = [&] {
        float p = 0.0f;
        for (int block = 0; block < 40; ++block)
        {
            tracks->applyPendingState();
            for (int i = 0; i < kBlock; ++i)
                p = std::max(p, std::fabs(tracks->process().first));
        }
        return p;
    };
    CHECK(peak() == 0.0f);
    tracks->getMix(0).solo = true;
    CHECK(peak() > 0.4f); // tanh(0.5) = 0.46
}

TEST_CASE("REPL: a muted track stays in step", "[repl][seq]")
{
    // Silenced for 0.3 s by its own mute or another track's solo, the track
    // then goes on where it would have been.  Without the limiter, which
    // remembers what it heard.
    const bool solo = GENERATE(false, true);
    INFO((solo ? "solo" : "mute"));
    auto plain = std::make_unique<ideath::repl::TrackManager>();
    auto muted = std::make_unique<ideath::repl::TrackManager>();
    for (auto* m : { plain.get(), muted.get() })
    {
        m->prepare(kSampleRate);
        m->limiterEnabled = false;
        REQUIRE(ideath::repl::parseCommand("osc saw 220", m->getShared(0)));
        REQUIRE(ideath::repl::parseCommand("seq A2 E3 A3 300", m->getShared(0)));
    }
    auto& silence = solo ? muted->getMix(1).solo : muted->getMix(0).muted;
    const int from = 50;
    const int to = from + static_cast<int>(0.3f * kSampleRate) / kBlock;
    float peak = 0.0f;
    for (int block = 0; block < 300; ++block)
    {
        silence = block >= from && block < to;
        plain->applyPendingState();
        muted->applyPendingState();
        INFO("block " << block);
        for (int i = 0; i < kBlock; ++i)
        {
            const float a = plain->process().first;
            const float b = muted->process().first;
            REQUIRE(b == (silence ? 0.0f : a));
            peak = std::max(peak, std::fabs(b));
        }
    }
    CHECK(peak > 0.3f); // a saw of 0.5 x velocity 0.7: tanh(0.35) = 0.34
}

TEST_CASE("REPL: a mailbox never hands over a half-written value", "[repl]")
{
    // The writer fills every element with the same number.  The reader must
    // see one number throughout, never an older one, and the last at the end.
    using Value = std::array<int, 512>;
    auto box = std::make_unique<ideath::repl::Mailbox<Value>>();
    CHECK(box->take() == nullptr);
    constexpr int kLast = 20000;
    std::thread writer([&] {
        Value v;
        for (int n = 1; n <= kLast; ++n)
        {
            v.fill(n);
            box->publish(v);
        }
    });
    int seen = 0;
    bool whole = true;
    bool ordered = true;
    while (seen < kLast && whole && ordered)
    {
        const Value* v = box->take();
        if (!v) continue;
        whole = std::all_of(v->begin(), v->end(), [&](int x) { return x == v->front(); });
        ordered = v->front() > seen;
        seen = v->front();
    }
    writer.join();
    CHECK(whole);
    CHECK(ordered);
    CHECK(box->take() == nullptr);
}

TEST_CASE("REPL: a note without a source does not open the gain", "[repl]")
{
    // The source selected next starts from silence, over the gain fade.
    Track track;
    track.send({"note A3"});
    track.render(0.05f);
    track.send({"osc square 220"});
    track.engine->applyPendingState(*track.shared);
    float peak = 0.0f;
    for (int i = 0; i < 4410; ++i)
    {
        const float x = track.engine->process().first;
        // The gain covers 99.3 % in 5 ms, so 1 - e^(-5/220.5) = 2.2 % on the
        // first sample; a square of +-0.5 (the default volume) stays below
        // 1.1 % then.
        if (i == 0) CHECK(std::fabs(x) <= 0.0113f);
        peak = std::max(peak, std::fabs(x));
    }
    CHECK(peak > 0.4f); // it does sound: tanh(0.5) = 0.46
}
