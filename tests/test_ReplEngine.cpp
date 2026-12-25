#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <AudioEngine.h>
#include <CommandParser.h>
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <memory>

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
