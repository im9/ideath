#define MINIAUDIO_IMPLEMENTATION
#include "../../third_party/miniaudio/miniaudio.h"

#include "TrackManager.h"
#include "CommandParser.h"
#include "SharedState.h"
#include "TcpServer.h"
#include "WsServer.h"
#include "SpectrumRenderer.h"

#include <atomic>
#include <functional>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <mutex>
#include <thread>
#include <chrono>

static ideath::repl::TrackManager g_tracks;
static ideath::repl::WsServer g_wsServer(7778);
static int g_activeTrack = 0; // command-thread only, protected by cmdMutex

// --- Scope / spectrum views ---------------------------------------------

constexpr int kViewWidth = 72;  // characters
constexpr int kViewHeight = 14; // rows of the plot, without borders and labels

static std::string renderScope()
{
    float buf[1024];
    const size_t n = g_tracks.getScope().snapshot(buf, std::size(buf));
    return ideath::repl::ScopeBuffer::render(buf, n, kViewWidth, kViewHeight,
                                             g_tracks.getLimiter().getGainReductionDb());
}

static std::string renderSpectrum()
{
    float buf[ideath::repl::SpectrumRenderer::kFFTSize];
    const size_t n = g_tracks.getScope().snapshot(buf, std::size(buf));
    return ideath::repl::SpectrumRenderer::render(buf, n, ideath::repl::kReplSampleRate,
                                                  kViewWidth, kViewHeight);
}

/// A plot of the captured output: drawn once, or redrawn in place on its own
/// thread until stopped.
struct View
{
    const char* command;
    const char* title;
    std::string (*render)();
    int lines; // lines render() draws, for the ANSI cursor-up

    std::atomic<bool> running{false};
    std::thread thread;
};

static View g_scopeView{ "scope", "Scope", renderScope,
                         ideath::repl::ScopeBuffer::totalLines(kViewHeight) };
static View g_spectrumView{ "spectrum", "Spectrum", renderSpectrum,
                            ideath::repl::SpectrumRenderer::totalLines(kViewHeight) };

/// Both views read one capture buffer: it stays on while either is running.
static void stopCaptureIfUnused()
{
    if (!g_scopeView.running.load(std::memory_order_relaxed)
        && !g_spectrumView.running.load(std::memory_order_relaxed))
        g_tracks.getScope().setEnabled(false);
}

static void viewLoop(View& view)
{
    g_tracks.getScope().setEnabled(true);

    // Let the buffer fill before first render
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    bool firstDraw = true;
    while (view.running.load(std::memory_order_relaxed))
    {
        const std::string rendered = view.render();

        // Move cursor up to overwrite previous frame (except first)
        if (!firstDraw)
            std::cout << "\033[" << view.lines << "A";
        std::cout << rendered << std::flush;
        firstDraw = false;

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

static void startView(View& view)
{
    if (view.running.load(std::memory_order_relaxed))
        return;
    view.running.store(true, std::memory_order_relaxed);
    view.thread = std::thread(viewLoop, std::ref(view));
}

static void stopView(View& view)
{
    if (!view.running.load(std::memory_order_relaxed))
        return;
    view.running.store(false, std::memory_order_relaxed);
    if (view.thread.joinable())
        view.thread.join();
    stopCaptureIfUnused();
}

static void audioCallback(ma_device* /*device*/, void* output, const void* /*input*/, ma_uint32 frameCount)
{
    g_tracks.applyPendingState();

    auto* out = static_cast<float*>(output);
    for (ma_uint32 i = 0; i < frameCount; ++i)
    {
        auto [l, r] = g_tracks.process();
        out[2 * i] = l;
        out[2 * i + 1] = r;
        g_wsServer.pushSample(0.5f * (l + r));
    }
}

static void printTrackStatus()
{
    using namespace ideath::repl;
    for (int i = 0; i < kMaxTracks; ++i)
    {
        auto& mix = g_tracks.getMix(i);
        bool m = mix.muted.load(std::memory_order_relaxed);
        bool s = mix.solo.load(std::memory_order_relaxed);
        float v = mix.volume.load(std::memory_order_relaxed);

        // Only show tracks that are active or modified
        auto& sh = g_tracks.getShared(i);
        bool hasSource = sh.staging.source != SourceType::None;
        bool hasSeq = sh.seqStaging.running;
        if (!hasSource && !hasSeq && !m && !s && i != g_activeTrack)
            continue;

        std::cout << "  [" << (i + 1) << "]"
                  << (i == g_activeTrack ? "*" : " ")
                  << " vol=" << v
                  << (m ? " MUTE" : "")
                  << (s ? " SOLO" : "")
                  << (hasSeq ? " seq" : "")
                  << std::endl;
    }
}

/// Handle track command. Returns true if handled.
static bool handleTrackCommand(const std::string& line)
{
    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    if (cmd != "track") return false;

    std::string arg1;
    if (!(iss >> arg1))
    {
        // Just "track" — show status
        printTrackStatus();
        return true;
    }

    // Parse track number (1-indexed)
    int trackNum = 0;
    try { trackNum = std::stoi(arg1); }
    catch (...) { trackNum = 0; }

    if (trackNum < 1 || trackNum > ideath::repl::kMaxTracks)
    {
        std::cout << "Track number must be 1-" << ideath::repl::kMaxTracks << std::endl;
        return true;
    }

    int trackIdx = trackNum - 1;

    std::string subcmd;
    if (!(iss >> subcmd))
    {
        // "track N" — switch active track
        g_activeTrack = trackIdx;
        std::cout << "Active track: " << trackNum << std::endl;
        return true;
    }

    if (subcmd == "mute")
    {
        auto& mix = g_tracks.getMix(trackIdx);
        bool curr = mix.muted.load(std::memory_order_relaxed);
        mix.muted.store(!curr, std::memory_order_relaxed);
        std::cout << "Track " << trackNum << (curr ? " unmuted" : " muted") << std::endl;
    }
    else if (subcmd == "solo")
    {
        auto& mix = g_tracks.getMix(trackIdx);
        bool curr = mix.solo.load(std::memory_order_relaxed);
        mix.solo.store(!curr, std::memory_order_relaxed);
        std::cout << "Track " << trackNum << (curr ? " unsolo" : " solo") << std::endl;
    }
    else if (subcmd == "vol")
    {
        std::string vstr;
        if (iss >> vstr)
        {
            float v = ideath::repl::parseFloat(vstr, 1.0f);
            g_tracks.getMix(trackIdx).volume.store(v, std::memory_order_relaxed);
            std::cout << "Track " << trackNum << " volume: " << v << std::endl;
        }
    }
    else
    {
        std::cout << "Unknown track subcommand: " << subcmd << std::endl;
    }
    return true;
}

/// Handle limiter command. Returns true if handled.
static bool handleLimiterCommand(const std::string& line)
{
    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    if (cmd != "limiter") return false;

    std::string arg;
    if (!(iss >> arg))
    {
        // Just "limiter" — show status
        bool on = g_tracks.limiterEnabled.load(std::memory_order_relaxed);
        float gr = g_tracks.getLimiter().getGainReductionDb();
        std::cout << "Limiter: " << (on ? "ON" : "OFF")
                  << "  GR: " << gr << " dB" << std::endl;
        return true;
    }

    if (arg == "off")
    {
        g_tracks.limiterEnabled.store(false, std::memory_order_relaxed);
        std::cout << "Limiter OFF" << std::endl;
    }
    else if (arg == "on")
    {
        g_tracks.limiterEnabled.store(true, std::memory_order_relaxed);
        std::cout << "Limiter ON" << std::endl;
    }
    else
    {
        // Treat as threshold in dB
        float dB = ideath::repl::parseFloat(arg, 0.0f);
        g_tracks.setLimiterThreshold(dB);
        g_tracks.limiterEnabled.store(true, std::memory_order_relaxed);
        std::cout << "Limiter threshold: " << dB << " dB" << std::endl;
    }
    return true;
}

/// Handle "<view> [on|off]". Returns true if handled.
static bool handleViewCommand(const std::string& line, View& view)
{
    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    if (cmd != view.command) return false;

    std::string arg;
    iss >> arg;
    if (arg == "off")
    {
        stopView(view);
        std::cout << view.title << " OFF" << std::endl;
        return true;
    }
    if (arg == "on")
    {
        std::cout << view.title << " ON (auto-refresh, '" << view.command
                  << " off' to stop)" << std::endl;
        startView(view);
        return true;
    }

    // No argument — one-shot snapshot
    g_tracks.getScope().setEnabled(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::cout << view.render();
    stopCaptureIfUnused();
    return true;
}

static void processLine(const std::string& line)
{
    if (handleTrackCommand(line))
        return;
    if (handleLimiterCommand(line))
        return;
    if (handleViewCommand(line, g_scopeView))
        return;
    if (handleViewCommand(line, g_spectrumView))
        return;
    ideath::repl::parseCommand(line, g_tracks.getShared(g_activeTrack));
}

static std::string prompt()
{
    return "ideath[" + std::to_string(g_activeTrack + 1) + "]> ";
}

int main()
{
    constexpr float kSampleRate = ideath::repl::kReplSampleRate;

    g_tracks.prepare(kSampleRate);

    // --- WebSocket server for viewer ---
    g_wsServer.setSampleRate(kSampleRate);
    g_wsServer.start();

    // --- miniaudio setup ---
    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format   = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate        = static_cast<ma_uint32>(kSampleRate);
    config.periodSizeInFrames = 1024;
    config.dataCallback      = audioCallback;

    ma_device device;
    if (ma_device_init(nullptr, &config, &device) != MA_SUCCESS)
    {
        std::cerr << "Failed to initialize audio device." << std::endl;
        return 1;
    }

    if (ma_device_start(&device) != MA_SUCCESS)
    {
        std::cerr << "Failed to start audio device." << std::endl;
        ma_device_uninit(&device);
        return 1;
    }

    // --- TCP server for editor integration (Cmd+Enter) ---
    std::mutex cmdMutex;

    ideath::repl::TcpServer tcpServer(7777);
    tcpServer.start([&](const std::string& line) {
        std::lock_guard<std::mutex> lock(cmdMutex);
        std::cout << "[tcp] " << line << std::endl;
        processLine(line);
    });

    // --- REPL ---
    std::cout << "iDEATH REPL — type 'help' for commands, 'quit' to exit." << std::endl;
    std::cout << "       TCP listening on 127.0.0.1:7777" << std::endl;
    std::cout << "       WS  listening on 127.0.0.1:7778 (viewer)" << std::endl;
    std::cout << "       8 tracks available (track 1-8)" << std::endl;
    std::cout << prompt() << std::flush;

    std::string line;
    while (std::getline(std::cin, line))
    {
        std::lock_guard<std::mutex> lock(cmdMutex);
        if (line == "quit" || line == "exit")
            break;
        processLine(line);
        std::cout << prompt() << std::flush;
    }

    const auto stopViews = [] {
        stopView(g_scopeView);
        stopView(g_spectrumView);
    };
    {
        // Before the server, whose stop() can wait for a connected client.
        std::lock_guard<std::mutex> lock(cmdMutex);
        stopViews();
    }
    tcpServer.stop();
    stopViews(); // one a client started in between
    g_wsServer.stop();

    // --- Cleanup ---
    ma_device_uninit(&device);
    std::cout << "Bye." << std::endl;

    return 0;
}
