cmake_minimum_required(VERSION 3.22)

project(ideath VERSION 0.1.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# --- Library -----------------------------------------------------------
add_library(ideath STATIC
    src/Biquad.cpp
    src/Oscillator.cpp
    src/Envelope.cpp
    src/Noise.cpp
    src/BandlimitedNoise.cpp
    src/Saturation.cpp
    src/Antialiasing.cpp
    src/Wavetable.cpp
    src/BitCrusher.cpp
    src/DelayLine.cpp
    src/LFO.cpp
    src/Portamento.cpp
    src/Voice.cpp
    src/Polyphony.cpp
    src/FMSynth.cpp
    src/Reverb.cpp
    src/HallReverb.cpp
    src/ReverbTank.cpp
    src/ShimmerReverb.cpp
    src/SpringReverb.cpp
    src/PeakLimiter.cpp
    src/Compressor.cpp
    src/Wavefolder.cpp
    src/UnisonOscillator.cpp
    src/FeedbackBuffer.cpp
    src/SVFilter.cpp
    src/CombFilter.cpp
    src/TapeDelay.cpp
    src/FormantFilter.cpp
    src/HarmonicWavetable.cpp
    src/FunctionGenerator.cpp
    src/KarplusStrong.cpp
    src/ModalResonator.cpp
    src/GranularProcessor.cpp
    src/HarmonicOscillator.cpp
    src/BowedString.cpp
    src/LowPassGate.cpp
    src/LowPassGateVoice.cpp
    src/MultiShapeWavetable.cpp
    src/WavetableBank.cpp
    src/PolyBlep.cpp
    src/DXFMSynth.cpp
    src/MatrixFM.cpp
    src/MatrixSynth.cpp
    src/AllpassFilter.cpp
    src/Chorus.cpp
    src/Phaser.cpp
    src/Waveshaper.cpp
    src/Distortion.cpp
    src/Crossover.cpp
    src/MultibandDynamics.cpp
)

add_library(ideath::ideath ALIAS ideath)

set_target_properties(ideath PROPERTIES
    EXPORT_NAME ideath
)

target_include_directories(ideath
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

install(TARGETS ideath
    EXPORT ideathTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/ideathConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ideathConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/ideathConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ideath"
)

install(EXPORT ideathTargets
    FILE ideathTargets.cmake
    NAMESPACE ideath::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ideath
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/ideathConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/ideathConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ideath
)

option(TN_DSP_BUILD_TESTS "Build unit tests" ON)
option(TN_DSP_BUILD_BENCH "Build benchmarks" OFF)

if(TN_DSP_BUILD_TESTS OR TN_DSP_BUILD_BENCH)
    include(FetchContent)
    FetchContent_Declare(
        Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG        v3.7.1
    )
    FetchContent_MakeAvailable(Catch2)
endif()

# --- Tests (opt-in) ----------------------------------------------------
if(TN_DSP_BUILD_TESTS)
    enable_testing()

    add_executable(ideath_tests
        tests/main.cpp
        tests/test_Biquad.cpp
        tests/test_Oscillator.cpp
        tests/test_Envelope.cpp
        tests/test_Noise.cpp
        tests/test_NonFinite.cpp
        tests/test_BandlimitedNoise.cpp
        tests/test_Saturation.cpp
        tests/test_Wavetable.cpp
        tests/test_BitCrusher.cpp
        tests/test_DelayLine.cpp
        tests/test_LFO.cpp
        tests/test_Portamento.cpp
        tests/test_Voice.cpp
        tests/test_Polyphony.cpp
        tests/test_FMSynth.cpp
        tests/test_Reverb.cpp
        tests/test_HallReverb.cpp
        tests/test_ReverbTank.cpp
        tests/test_ShimmerReverb.cpp
        tests/test_SpringReverb.cpp
        tests/test_PeakLimiter.cpp
        tests/test_Compressor.cpp
        tests/test_Wavefolder.cpp
        tests/test_UnisonOscillator.cpp
        tests/test_FeedbackBuffer.cpp
        tests/test_SVFilter.cpp
        tests/test_CombFilter.cpp
        tests/test_TapeDelay.cpp
        tests/test_AudioSafety.cpp
        tests/test_SeqClick.cpp
        tests/test_FormantFilter.cpp
        tests/test_HarmonicWavetable.cpp
        tests/test_FunctionGenerator.cpp
        tests/test_KarplusStrong.cpp
        tests/test_ModalResonator.cpp
        tests/test_GranularProcessor.cpp
        tests/test_HarmonicOscillator.cpp
        tests/test_BowedString.cpp
        tests/test_LowPassGate.cpp
        tests/test_MultiShapeWavetable.cpp
        tests/test_WavetableBank.cpp
        tests/test_PolyBlep.cpp
        tests/test_DXFMSynth.cpp
        tests/test_MatrixFM.cpp
        tests/test_MatrixSynth.cpp
        tests/test_AllpassFilter.cpp
        tests/test_Chorus.cpp
        tests/test_Phaser.cpp
        tests/test_Waveshaper.cpp
        tests/test_Distortion.cpp
        tests/test_Crossover.cpp
        tests/test_MultibandDynamics.cpp
        tests/test_ReplEngine.cpp
        tests/test_ReplServers.cpp
        # The REPL's engine, parser and servers, without its audio device.
        tools/repl/AudioEngine.cpp
        tools/repl/TrackManager.cpp
        tools/repl/CommandParser.cpp
        tools/repl/NoteUtils.cpp
        tools/repl/Presets.cpp
        tools/repl/TcpServer.cpp
        tools/repl/WsServer.cpp
    )

    find_package(Threads REQUIRED)
    target_include_directories(ideath_tests PRIVATE tools/repl)
    target_link_libraries(ideath_tests PRIVATE ideath Catch2::Catch2WithMain Threads::Threads)

    include(Catch)
    catch_discover_tests(ideath_tests)
endif()

# --- Benchmarks (opt-in) -----------------------------------------------
if(TN_DSP_BUILD_BENCH)
    add_executable(ideath_bench benchmarks/bench_primitives.cpp)
    target_link_libraries(ideath_bench PRIVATE ideath Catch2::Catch2WithMain)
endif()

# --- REPL tool (opt-in) ------------------------------------------------
option(TN_DSP_BUILD_REPL "Build interactive REPL tool" OFF)

if(TN_DSP_BUILD_REPL)
    add_subdirectory(tools/repl)
endif()
