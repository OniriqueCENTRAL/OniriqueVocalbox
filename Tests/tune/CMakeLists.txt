cmake_minimum_required(VERSION 3.22)

# Banc de test du moteur du TUNER de VOCALBOX, sans JUCE (repris d'ONIRIQUE TUNER).
#   cmake -S Tests/tune -B build-tune-tests -G "Visual Studio 17 2022" -A x64
#   cmake --build build-tune-tests --config Release
#   build-tune-tests/Release/engine_test.exe [groupe]
project(VocalBoxTuneEngineTest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(engine_test
    engine_test.cpp
    ../../Source/DSP/tune/PitchDetector.cpp
    ../../Source/DSP/tune/PitchCorrector.cpp
    ../../Source/DSP/tune/TuneEngine.cpp
    ../../Source/DSP/tune/Vocoder.cpp)

target_include_directories(engine_test PRIVATE ../../Source .)

if(MSVC)
    target_compile_options(engine_test PRIVATE /utf-8 /W4)
endif()
