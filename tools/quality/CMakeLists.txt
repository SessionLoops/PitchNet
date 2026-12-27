# Headless sound-quality harness for PitchNet's DSP engines (no GUI, no ONNX, no ARA).
#   cmake -S tools/quality -B /tmp/pnq -DJUCE_DIR=/path/to/JUCE -DCMAKE_BUILD_TYPE=Release && cmake --build /tmp/pnq -j2 && /tmp/pnq/pitchnet_quality
# The engine sources are copied unchanged into the build folder next to a small JuceHeader.h that pulls in only the JUCE
# modules the engines use, so the harness does not need the GUI libraries.
cmake_minimum_required(VERSION 3.22)
project(pitchnet_quality C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT JUCE_DIR)
    set(JUCE_DIR ${CMAKE_CURRENT_LIST_DIR}/../../third_party/JUCE)
endif()
add_subdirectory(${JUCE_DIR} juce EXCLUDE_FROM_ALL)
set(SRC ${CMAKE_CURRENT_LIST_DIR}/../../Source)
set(GEN ${CMAKE_BINARY_DIR}/gen/Source)
file(MAKE_DIRECTORY ${GEN}/Audio/Synthesis)
configure_file(${CMAKE_CURRENT_LIST_DIR}/JuceHeader.h ${GEN}/JuceHeader.h COPYONLY)
foreach(f PsolaSynthesizer.cpp PsolaSynthesizer.h DspSynthesisRequest.h FormantShifter.h)
    configure_file(${SRC}/Audio/Synthesis/${f} ${GEN}/Audio/Synthesis/${f} COPYONLY)
endforeach()
add_executable(pitchnet_quality main.cpp ${GEN}/Audio/Synthesis/PsolaSynthesizer.cpp)
target_include_directories(pitchnet_quality PRIVATE ${GEN}/Audio/Synthesis)
target_compile_definitions(pitchnet_quality PRIVATE JUCE_STANDALONE_APPLICATION=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODULE_AVAILABLE_juce_core=1)
target_link_libraries(pitchnet_quality PRIVATE juce::juce_core juce::juce_audio_basics juce::juce_dsp juce::juce_recommended_config_flags)
