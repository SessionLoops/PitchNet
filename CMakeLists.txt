cmake_minimum_required(VERSION 3.22)
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS deployment target" FORCE)

# Ship universal macOS binaries by default. A caller can still request a
# single-architecture build with -DCMAKE_OSX_ARCHITECTURES=arm64 or x86_64.
if(CMAKE_HOST_APPLE AND NOT CMAKE_OSX_ARCHITECTURES)
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING
        "macOS target architectures" FORCE)
endif()

project(PitchNet VERSION 1.1.0)

# A plug-in lives inside someone else's process. Keep every symbol private
# except the plug-in entry points (JUCE marks those itself). Without this,
# macOS merges this plug-in's inline/template code (r8brain, ...) with a host
# that carries the same library, and a call from here can land in the host's
# differently-built copy and crash (seen as a SIGSEGV in
# r8b::CDSPFracInterpolator::convolve0 when Recorder 8 hosted the plug-in).
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

# Fail fast on a 32-bit toolchain. Every ONNX Runtime package selected below is
# x64/arm64 only, so a 32-bit build cannot link - it dies much later with a wall
# of unresolved _OrtGetApiBase@0 externals that says nothing about the real
# cause. On Windows this happens silently whenever a Ninja build is configured
# from a plain shell instead of an x64 developer environment, because cl.exe
# then defaults to x86.
if(CMAKE_SIZEOF_VOID_P AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR
        "PitchNet requires a 64-bit toolchain, but this one targets "
        "${CMAKE_SIZEOF_VOID_P}-byte pointers (32-bit).\n"
        "On Windows with the Ninja generator, configure from an x64 developer "
        "environment:\n"
        "  - Visual Studio: pick a configuration from the dropdown, or\n"
        "  - 'x64 Native Tools Command Prompt for VS', or\n"
        "  - Developer PowerShell:  Enter-VsDevShell -Arch amd64\n"
        "Then delete the build directory and configure again - the bad "
        "compiler is cached.")
endif()

# Link the C++ runtime statically on Windows. A plug-in shares its host's
# process, where an older msvcp140.dll may already be loaded; std::mutex from
# VS 2022 17.10 or later then crashes on its first lock (possible cause of #52).
# Set before any target is created: everything linked together must match.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
include(cmake/Asio.cmake)
include(cmake/FetchOnnxRuntimeNuGet.cmake)

# Ensure static libs are built with PIC for shared plugin targets (Linux).
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ONNX Runtime configuration
if(WIN32)
    set(PITCHNET_DEFAULT_USE_DIRECTML ON)
else()
    set(PITCHNET_DEFAULT_USE_DIRECTML OFF)
endif()

option(USE_GPU "Enable GPU acceleration for ONNX Runtime (not supported on macOS)" OFF)
option(USE_CUDA "Enable CUDA execution provider" OFF)
option(USE_DIRECTML "Enable DirectML execution provider (Windows only)" ${PITCHNET_DEFAULT_USE_DIRECTML})
option(USE_BUNDLED_CUDA_RUNTIME "Bundle minimal CUDA runtime DLLs (Windows only)" OFF)
option(USE_BUNDLED_DIRECTML_RUNTIME "Bundle DirectML runtime DLL (Windows only)" OFF)
option(USE_ASIO "Enable ASIO support (Windows only)" OFF)
option(PITCHNET_BUILD_TESTS "Build the unit tests in tests/ and register them with CTest" OFF)
set(CUDA_REDIST_URL "" CACHE STRING "Optional URL to download CUDA runtime redistributable zip")
set(DIRECTML_REDIST_URL "" CACHE STRING "Optional URL to download DirectML redistributable zip")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND USE_CUDA)
    # USE_CUDA targets CUDA 13. The 1.19.2 CUDA package is built for CUDA 12;
    # the 1.31.0 one links libcudart.so.13.
    set(ONNXRUNTIME_VERSION "1.31.0" CACHE STRING "ONNX Runtime version" FORCE)
else()
    set(ONNXRUNTIME_VERSION "1.19.2" CACHE STRING "ONNX Runtime version" FORCE)
endif()
set(GAME_MODELS_VERSION "v1.0.3" CACHE STRING "GAME release tag used to download model assets")
set(GAME_MODELS_URL "" CACHE STRING "Optional URL to download GAME model zip")

if(APPLE)
    list(FIND CMAKE_OSX_ARCHITECTURES "arm64" PITCHNET_ARM64_ARCH_INDEX)
    list(FIND CMAKE_OSX_ARCHITECTURES "x86_64" PITCHNET_X86_64_ARCH_INDEX)

    if(PITCHNET_ARM64_ARCH_INDEX GREATER_EQUAL 0 AND
       PITCHNET_X86_64_ARCH_INDEX GREATER_EQUAL 0)
        set(ONNXRUNTIME_MACOS_PACKAGE "universal2")
    elseif(PITCHNET_X86_64_ARCH_INDEX GREATER_EQUAL 0)
        set(ONNXRUNTIME_MACOS_PACKAGE "x86_64")
    elseif(PITCHNET_ARM64_ARCH_INDEX GREATER_EQUAL 0)
        set(ONNXRUNTIME_MACOS_PACKAGE "arm64")
    else()
        message(FATAL_ERROR
            "Unsupported macOS architecture list: ${CMAKE_OSX_ARCHITECTURES}. "
            "PitchNet supports arm64 and x86_64.")
    endif()

    message(STATUS
        "macOS architectures: ${CMAKE_OSX_ARCHITECTURES} "
        "(ONNX Runtime ${ONNXRUNTIME_MACOS_PACKAGE})")
endif()

# Check that CUDA and DirectML are not both enabled
if(USE_CUDA AND USE_DIRECTML)
    message(FATAL_ERROR "ERROR: USE_CUDA and USE_DIRECTML cannot be enabled at the same time. "
                        "DirectML requires a separate version of ONNX Runtime. "
                        "Please enable only one of them.")
endif()

# If CUDA is requested, force GPU pipeline on
if(USE_CUDA)
    set(USE_GPU ON)
    message(STATUS "USE_CUDA=ON -> enabling USE_GPU automatically")
endif()

# If DirectML is requested, force GPU pipeline on
if(USE_DIRECTML)
    set(USE_GPU ON)
    message(STATUS "USE_DIRECTML=ON -> enabling USE_GPU automatically")
endif()

set(PITCHNET_ASIO_ENABLED OFF)
if(USE_ASIO AND WIN32)
    pitchnet_setup_asio(ASIO_INCLUDE_DIR)
    set(PITCHNET_ASIO_ENABLED ON)
    message(STATUS "ASIO support: ENABLED")
elseif(USE_ASIO)
    message(WARNING "USE_ASIO is enabled but ASIO is only supported on Windows")
endif()

set(PITCHNET_JUCE_ASIO 0)
set(PITCHNET_JUCE_ASIO_EXTERNAL 0)
if(PITCHNET_ASIO_ENABLED)
    set(PITCHNET_JUCE_ASIO 1)
    set(PITCHNET_JUCE_ASIO_EXTERNAL 1)
endif()

# Check if ONNX Runtime already exists in build directory
if(APPLE)
    # Keep packages for different architecture selections separate so that
    # reconfiguring an existing build cannot accidentally reuse an ARM-only
    # runtime in an Intel or universal build.
    set(ONNXRUNTIME_CACHE_DIR
        "${CMAKE_BINARY_DIR}/_deps/onnxruntime-${ONNXRUNTIME_VERSION}-${ONNXRUNTIME_MACOS_PACKAGE}-src")
else()
    set(ONNXRUNTIME_CACHE_DIR
        "${CMAKE_BINARY_DIR}/_deps/onnxruntime-${ONNXRUNTIME_VERSION}-src")
endif()
if(WIN32 AND USE_DIRECTML)
    set(ONNXRUNTIME_CACHE_HEADER "${ONNXRUNTIME_CACHE_DIR}/build/native/include/onnxruntime_cxx_api.h")
else()
    set(ONNXRUNTIME_CACHE_HEADER "${ONNXRUNTIME_CACHE_DIR}/include/onnxruntime_cxx_api.h")
endif()
if(EXISTS "${ONNXRUNTIME_CACHE_HEADER}")
    message(STATUS "ONNX Runtime already downloaded, skipping download")
    set(ONNXRUNTIME_ROOT ${ONNXRUNTIME_CACHE_DIR})
else()
    if(WIN32 AND USE_DIRECTML)
        set(ONNXRUNTIME_URL "https://www.nuget.org/api/v2/package/Microsoft.ML.OnnxRuntime.DirectML/${ONNXRUNTIME_VERSION}")
        message(STATUS "Downloading ONNX Runtime DirectML package from NuGet: ${ONNXRUNTIME_URL}")

        FetchContent_Declare(
            onnxruntime
            URL ${ONNXRUNTIME_URL}
            SOURCE_DIR ${ONNXRUNTIME_CACHE_DIR}
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        )
        FetchContent_MakeAvailable(onnxruntime)
        set(ONNXRUNTIME_ROOT ${onnxruntime_SOURCE_DIR})
    else()
        # github.com/microsoft/onnxruntime (and its release downloads) has
        # returned 404 since 2026-11-18, so every other build gets ONNX Runtime
        # from NuGet. See cmake/FetchOnnxRuntimeNuGet.cmake.
        if(WIN32 AND USE_CUDA)
            message(FATAL_ERROR
                "USE_CUDA on Windows is not supported: the ONNX Runtime CUDA package "
                "it needs was only published on GitHub, which is no longer available.")
        endif()
        if(APPLE AND USE_GPU)
            message(WARNING "GPU acceleration is not supported on macOS, falling back to CPU")
        endif()

        set(PITCHNET_ORT_NUGET_ARGS DEST "${ONNXRUNTIME_CACHE_DIR}" VERSION "${ONNXRUNTIME_VERSION}")
        if(APPLE)
            list(APPEND PITCHNET_ORT_NUGET_ARGS MACOS_PACKAGE "${ONNXRUNTIME_MACOS_PACKAGE}")
        elseif(NOT WIN32 AND (USE_CUDA OR USE_GPU))
            list(APPEND PITCHNET_ORT_NUGET_ARGS GPU)
        endif()
        pitchnet_fetch_onnxruntime_nuget(${PITCHNET_ORT_NUGET_ARGS})
        set(ONNXRUNTIME_ROOT ${ONNXRUNTIME_CACHE_DIR})
    endif()
endif()

# Handle different directory structures for DirectML NuGet package vs regular packages
if(WIN32 AND USE_DIRECTML)
    # DirectML NuGet package has different structure: runtimes/win-x64/native/
    set(ONNXRUNTIME_INCLUDE_DIR ${ONNXRUNTIME_ROOT}/build/native/include)
    set(ONNXRUNTIME_LIBRARY ${ONNXRUNTIME_ROOT}/runtimes/win-x64/native/onnxruntime.lib)
    set(ONNXRUNTIME_DLL_DIR ${ONNXRUNTIME_ROOT}/runtimes/win-x64/native)
else()
    set(ONNXRUNTIME_INCLUDE_DIR ${ONNXRUNTIME_ROOT}/include)
    if(WIN32)
        set(ONNXRUNTIME_LIBRARY ${ONNXRUNTIME_ROOT}/lib/onnxruntime.lib)
        set(ONNXRUNTIME_DLL_DIR ${ONNXRUNTIME_ROOT}/lib)
    else()
        unset(ONNXRUNTIME_LIBRARY CACHE)
        find_library(ONNXRUNTIME_LIBRARY onnxruntime PATHS ${ONNXRUNTIME_ROOT}/lib NO_DEFAULT_PATH)
    endif()
endif()

if(EXISTS ${ONNXRUNTIME_INCLUDE_DIR} AND ONNXRUNTIME_LIBRARY)
    set(ONNXRUNTIME_FOUND TRUE)
    message(STATUS "ONNX Runtime configured:")
    message(STATUS "  Include: ${ONNXRUNTIME_INCLUDE_DIR}")
    message(STATUS "  Library: ${ONNXRUNTIME_LIBRARY}")
    if(USE_GPU AND NOT APPLE)
        message(STATUS "  GPU acceleration: ENABLED")
    else()
        message(STATUS "  GPU acceleration: DISABLED")
    endif()
else()
    set(ONNXRUNTIME_FOUND FALSE)
    message(WARNING "ONNX Runtime configuration failed")
endif()

# Add JUCE as a subdirectory (git submodule in third_party/)
add_subdirectory(third_party/JUCE)

set(R8BRAIN_INCLUDE_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/r8brain-free-src")
if(NOT EXISTS "${R8BRAIN_INCLUDE_DIR}/CDSPResampler.h")
    message(FATAL_ERROR
        "r8brain-free-src submodule is missing - run: git submodule update --init --recursive")
endif()

# Optional side-by-side development build:
#
#     cmake -B <build-dir> -DPITCHNET_DEV_BUILD=ON
#
# Gives the plugin its own product name, plugin code and bundle ID. JUCE derives
# the ARA factory ID and the ARA document archive ID from the bundle ID, so this
# also makes the dev build a distinct ARA plug-in: hosts will not confuse the two,
# and projects saved with a release build keep resolving to that release build.
option(PITCHNET_DEV_BUILD "Build with a separate development plugin identity" OFF)

# Diagnostic logging for the ARA model graph and render path. Writes through the
# existing AppLogger to %APPDATA%/PitchNet/Logs/debug_<session>.log. Model-graph
# events are low frequency; the render report is one line per region, once. Off
# by default - release builds contain none of it.
option(PITCHNET_ARA_DIAGNOSTICS "Log ARA model-graph and render diagnostics" OFF)

# Non-ARA capture lifecycle diagnostics (issue #19, Ableton freeze/undo).
# Logs host activation, offline-render switches, transport transitions, take
# finalize/analysis and state save/restore through AppLogger. Needs a config
# with PITCHNET_LOGGING_ENABLED (Debug/RelWithDebInfo). Off by default.
option(PITCHNET_CAPTURE_DIAGNOSTICS "Log non-ARA capture lifecycle diagnostics" OFF)

if(PITCHNET_DEV_BUILD)
    set(PITCHNET_PRODUCT_NAME "PitchNet Dev")
    set(PITCHNET_BUNDLE_ID "com.sessionloops.pitchnet.dev")
    set(PITCHNET_PLUGIN_CODE PTD1)
    message(STATUS
        "PitchNet: side-by-side DEV build "
        "(product '${PITCHNET_PRODUCT_NAME}', plugin code ${PITCHNET_PLUGIN_CODE}, "
        "bundle id ${PITCHNET_BUNDLE_ID})")
else()
    set(PITCHNET_PRODUCT_NAME "PitchNet")
    set(PITCHNET_BUNDLE_ID "com.sessionloops.pitchnet")
    set(PITCHNET_PLUGIN_CODE PTE1)
endif()

# Per-dirty-note synthesis diagnostics. synthesizeRegion() always logs a few
# fixed lines per pass, which is bounded and cheap. Underneath them it can also
# log one line per dirty note, and that scales: a bulk edit that dirties every
# note turns one pass into one log line per note. AppLogger::log() opens,
# appends and closes the file on every call, so the cost is a filesystem round
# trip each time, not just bytes. Opt-in, because it is only wanted when
# working on the commit-range logic itself.
option(PITCHNET_SYNTH_NOTE_DIAGNOSTICS "Log one line per dirty note on every synthesis pass" OFF)

# Create GUI application
juce_add_gui_app(PitchNet
    PRODUCT_NAME "${PITCHNET_PRODUCT_NAME}"
    COMPANY_NAME "Session Loops"
    COMPANY_WEBSITE "https://sessionloops.com"
    BUNDLE_ID "${PITCHNET_BUNDLE_ID}"
    COMPANY_COPYRIGHT "Copyright 2026"
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/Resources/images/icon.png"
    ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/Resources/images/icon.png"
    MICROPHONE_PERMISSION_ENABLED TRUE
    FILE_SHARING_ENABLED TRUE
    DOCUMENT_EXTENSIONS "wav;mp3;flac;ogg")

# AAX SDK configuration (bundled in third_party/, with env/cache override support)
set(PITCHNET_BUNDLED_AAX_SDK_PATH "${CMAKE_CURRENT_SOURCE_DIR}/third_party/AAX_SDK")
set(AAX_SDK_PATH "" CACHE PATH "Path to the Avid AAX SDK")
if(AAX_SDK_PATH AND EXISTS "${AAX_SDK_PATH}/Interfaces/AAX.h")
    juce_set_aax_sdk_path(${AAX_SDK_PATH})
    set(AAX_AVAILABLE TRUE)
    message(STATUS "AAX SDK found at: ${AAX_SDK_PATH}")
elseif(EXISTS "${PITCHNET_BUNDLED_AAX_SDK_PATH}/Interfaces/AAX.h")
    set(AAX_SDK_PATH "${PITCHNET_BUNDLED_AAX_SDK_PATH}" CACHE PATH "Path to the Avid AAX SDK" FORCE)
    juce_set_aax_sdk_path(${AAX_SDK_PATH})
    set(AAX_AVAILABLE TRUE)
    message(STATUS "AAX SDK found at: ${AAX_SDK_PATH}")
elseif(DEFINED ENV{AAX_SDK_PATH} AND EXISTS "$ENV{AAX_SDK_PATH}/Interfaces/AAX.h")
    set(AAX_SDK_PATH "$ENV{AAX_SDK_PATH}" CACHE PATH "Path to the Avid AAX SDK" FORCE)
    juce_set_aax_sdk_path(${AAX_SDK_PATH})
    set(AAX_AVAILABLE TRUE)
    message(STATUS "AAX SDK found at: ${AAX_SDK_PATH}")
else()
    set(AAX_AVAILABLE FALSE)
    message(STATUS "AAX SDK not found - AAX format will not be built")
endif()

# Plugin formats
set(PITCHNET_PLUGIN_FORMATS VST3 AU)
if(AAX_AVAILABLE)
    list(APPEND PITCHNET_PLUGIN_FORMATS AAX)
endif()

# ARA SDK configuration (bundled as submodule)
set(ARA_SDK_PATH "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ARA_SDK")
if(EXISTS "${ARA_SDK_PATH}/ARA_API")
    juce_set_ara_sdk_path(${ARA_SDK_PATH})
    set(ARA_AVAILABLE TRUE)
    message(STATUS "ARA SDK found at: ${ARA_SDK_PATH}")
else()
    set(ARA_AVAILABLE FALSE)
    message(STATUS "ARA SDK not found - run: git submodule update --init --recursive")
endif()

# Create VST3 plugin
juce_add_plugin(PitchNetPlugin
    PRODUCT_NAME "${PITCHNET_PRODUCT_NAME}"
    COMPANY_NAME "Session Loops"
    COMPANY_WEBSITE "https://sessionloops.com"
    BUNDLE_ID "${PITCHNET_BUNDLE_ID}"
    PLUGIN_MANUFACTURER_CODE SLPS
    PLUGIN_CODE ${PITCHNET_PLUGIN_CODE}
    FORMATS ${PITCHNET_PLUGIN_FORMATS}
    AAX_CATEGORY AAX_ePlugInCategory_PitchShift
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_ARA_EFFECT $<BOOL:${ARA_AVAILABLE}>
    ARA_ANALYSIS_TYPES kARAContentTypeNotes
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    MICROPHONE_PERMISSION_ENABLED TRUE
    FILE_SHARING_ENABLED TRUE)

# MSVC writes the incremental-link database (.ilk) beside whatever the linker
# outputs. For a VST3 that output path is inside the bundle payload folder, so
# a scratch file the size of the plug-in itself ends up in the thing users
# install - and installing a Windows VST3 is a copy of the whole folder, so it
# rides along every time. /ILK relocates the database without disabling
# incremental linking, which is worth keeping on a debug-capable build.
#
# Only Debug and RelWithDebInfo link incrementally; Release does not produce an
# .ilk at all, so the option is scoped to the configurations that do. The
# filename carries $<CONFIG> because a multi-configuration generator shares one
# binary directory across configurations - without it, building Debug would
# overwrite RelWithDebInfo's database and force a full relink on the next
# switch, which is the cost this change exists to avoid.
if(MSVC)
    set(PITCHNET_ILK_DIR "${CMAKE_BINARY_DIR}/ilk")
    file(MAKE_DIRECTORY "${PITCHNET_ILK_DIR}")
    foreach(_pn_ilk_target PitchNet PitchNetPlugin_VST3 PitchNetPlugin_AAX)
        if(TARGET ${_pn_ilk_target})
            target_link_options(${_pn_ilk_target} PRIVATE
                "$<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:/ILK:${PITCHNET_ILK_DIR}/${_pn_ilk_target}-$<CONFIG>.ilk>")
        endif()
    endforeach()
endif()

if(PITCHNET_CAPTURE_DIAGNOSTICS)
    target_compile_definitions(PitchNetPlugin PRIVATE
        PITCHNET_CAPTURE_DIAGNOSTICS=1)
    message(STATUS "PitchNet: non-ARA capture diagnostics ENABLED")
endif()

# ARA compile definitions
if(ARA_AVAILABLE)
    target_compile_definitions(PitchNetPlugin PRIVATE
        JucePlugin_Enable_ARA=1)
    if(PITCHNET_ARA_DIAGNOSTICS)
        target_compile_definitions(PitchNetPlugin PRIVATE
            PITCHNET_ARA_DIAGNOSTICS=1)
        message(STATUS "PitchNet: ARA diagnostics ENABLED "
                       "(logs to %APPDATA%/PitchNet/Logs/debug_<session>.log)")
    endif()
endif()
if(AAX_AVAILABLE)
    target_include_directories(PitchNetPlugin PRIVATE
        ${AAX_SDK_PATH}
        ${AAX_SDK_PATH}/Interfaces
        ${AAX_SDK_PATH}/Interfaces/ACF)
endif()

# Add source files using GLOB_RECURSE
file(GLOB_RECURSE PITCHNET_CORE_SOURCES CONFIGURE_DEPENDS
    "Source/Audio/*.cpp" "Source/Audio/*.h"
    "Source/Commands/*.cpp" "Source/Commands/*.h"
    "Source/Mcp/*.cpp" "Source/Mcp/*.h"
    "Source/Models/*.cpp" "Source/Models/*.h"
    "Source/Undo/*.cpp" "Source/Undo/*.h"
    "Source/Utils/*.cpp" "Source/Utils/*.h" "Source/Utils/*.mm"
    "Source/JuceHeader.h")

list(FILTER PITCHNET_CORE_SOURCES EXCLUDE REGEX "Source/Utils/UI/")
if(NOT APPLE)
    list(FILTER PITCHNET_CORE_SOURCES EXCLUDE REGEX "\\.mm$")
endif()
list(APPEND PITCHNET_CORE_SOURCES
    "Source/Utils/OnnxRuntimeLoader.cpp"
    "Source/Utils/OnnxRuntimeLoader.h"
    "Source/Utils/SHA256Utils.cpp"
    "Source/Utils/SHA256Utils.h")
if(APPLE)
    list(APPEND PITCHNET_CORE_SOURCES
        "Source/Audio/CoreMLVocoderBackend.mm")
endif()

file(GLOB_RECURSE PITCHNET_UI_SOURCES CONFIGURE_DEPENDS
    "Source/UI/*.cpp" "Source/UI/*.h" "Source/UI/*.mm"
    "Source/Utils/UI/*.cpp" "Source/Utils/UI/*.h")
list(APPEND PITCHNET_UI_SOURCES
    "Source/UI/PianoRoll/PianoRollInteractionContext.cpp"
    "Source/UI/PianoRoll/PianoRollInteractionContext.h"
    "Source/UI/PianoRoll/PianoRollViewState.h")
if(NOT APPLE)
    list(FILTER PITCHNET_UI_SOURCES EXCLUDE REGEX "\\.mm$")
endif()

file(GLOB PLUGIN_SOURCES
    "Source/Plugin/PluginProcessor.cpp" "Source/Plugin/PluginProcessor.h"
    "Source/Plugin/PluginEditor.cpp" "Source/Plugin/PluginEditor.h"
    "Source/Plugin/AAX_VARABinding.cpp"
    "Source/Plugin/ARADocumentController.cpp" "Source/Plugin/ARADocumentController.h"
    "Source/Plugin/AraTempoMap.h"
    "Source/Plugin/NonAraCaptureController.cpp" "Source/Plugin/NonAraCaptureController.h"
    "Source/Plugin/HostCompatibility.cpp" "Source/Plugin/HostCompatibility.h")

target_sources(PitchNet PRIVATE
    Source/Main.cpp
    )

target_sources(PitchNetPlugin PRIVATE
    ${PLUGIN_SOURCES}
    )

# Core/UI libraries (stage 1 modularization)
add_library(pitchnet_core STATIC ${PITCHNET_CORE_SOURCES})
add_library(pitchnet_ui STATIC ${PITCHNET_UI_SOURCES})

target_include_directories(pitchnet_core PRIVATE ${R8BRAIN_INCLUDE_DIR})

if(PITCHNET_SYNTH_NOTE_DIAGNOSTICS)
    target_compile_definitions(pitchnet_core PUBLIC PITCHNET_SYNTH_NOTE_DIAGNOSTICS=1)
    message(STATUS "PitchNet: per-note synthesis diagnostics ENABLED")
endif()

# Binary data for toolbar images/icons
file(GLOB IMAGE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Resources/images/*")
list(FILTER IMAGE_FILES EXCLUDE REGEX "/\\.DS_Store$")
set(BINARY_DATA_FILES ${IMAGE_FILES})
# Every translation is compiled in, so a language still works when the
# Resources folder did not ship alongside the binary. A file on disk with the
# same name still takes precedence at runtime (see Localization.h).
file(GLOB LANG_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Resources/lang/*.json")
list(SORT LANG_FILES)
if(LANG_FILES)
    list(APPEND BINARY_DATA_FILES ${LANG_FILES})
endif()
set(EMBED_NOTICES_FILE "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt")
if(EXISTS "${EMBED_NOTICES_FILE}")
    list(APPEND BINARY_DATA_FILES "${EMBED_NOTICES_FILE}")
endif()
juce_add_binary_data(BinaryData SOURCES ${BINARY_DATA_FILES})

target_link_libraries(pitchnet_core PUBLIC
    BinaryData
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags)

target_link_libraries(pitchnet_ui PUBLIC
    pitchnet_core
    BinaryData
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags)

# Enable fast-math for release builds on non-MSVC compilers, but not its
# assumption that no NaN or infinity ever turns up: with it every std::isfinite
# is compiled away.
if(NOT MSVC)
    target_compile_options(pitchnet_core PRIVATE $<$<CONFIG:Release>:-ffast-math;-fno-finite-math-only>)
    target_compile_options(pitchnet_ui PRIVATE $<$<CONFIG:Release>:-ffast-math;-fno-finite-math-only>)
endif()

# Link JUCE modules
target_link_libraries(PitchNet PRIVATE
    pitchnet_ui
    pitchnet_core
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)

target_link_libraries(PitchNetPlugin PRIVATE
    pitchnet_ui
    pitchnet_core
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_utils
    juce::juce_audio_processors
    juce::juce_audio_plugin_client
    juce::juce_dsp
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)

if(PITCHNET_ASIO_ENABLED)
    target_include_directories(pitchnet_core PUBLIC ${ASIO_INCLUDE_DIR})
endif()

# Link ONNX Runtime if found
if(ONNXRUNTIME_FOUND)
    target_include_directories(pitchnet_core PUBLIC ${ONNXRUNTIME_INCLUDE_DIR})
    target_link_libraries(pitchnet_core PUBLIC ${ONNXRUNTIME_LIBRARY})
    target_compile_definitions(pitchnet_core PUBLIC HAVE_ONNXRUNTIME=1)
    # OnnxRuntime::initialise() takes the API from PitchNet's own copy instead of
    # whichever ONNX Runtime the loader finds first.
    if(APPLE OR WIN32)
        target_compile_definitions(pitchnet_core PUBLIC ORT_API_MANUAL_INIT=1)
    endif()

    if(WIN32 AND MSVC)
        foreach(PITCHNET_TARGET PitchNet PitchNetPlugin_VST3 PitchNetPlugin_AAX)
            if(TARGET ${PITCHNET_TARGET})
                target_link_options(${PITCHNET_TARGET} PRIVATE "/DELAYLOAD:onnxruntime.dll")
                target_link_libraries(${PITCHNET_TARGET} PRIVATE delayimp)
            endif()
        endforeach()
    endif()

    # Pass GPU option to code (macOS always uses CPU)
    if(USE_GPU AND NOT APPLE)
        target_compile_definitions(pitchnet_core PUBLIC ONNXRUNTIME_USE_GPU=1)
    endif()

    # Enable CUDA if requested
    if(USE_CUDA)
        target_compile_definitions(pitchnet_core PUBLIC USE_CUDA=1)
        message(STATUS "CUDA execution provider: ENABLED")
    endif()

    # Enable DirectML if requested (Windows only)
    if(USE_DIRECTML AND WIN32)
        target_compile_definitions(pitchnet_core PUBLIC USE_DIRECTML=1)
        message(STATUS "DirectML execution provider: ENABLED")
    endif()

    # Copy ONNX Runtime DLLs to output directory on Windows
    if(WIN32)
        get_filename_component(ONNXRUNTIME_LIB_DIR ${ONNXRUNTIME_LIBRARY} DIRECTORY)
        # Try lib directory first (most common), then bin directory
        file(GLOB ONNXRUNTIME_DLLS "${ONNXRUNTIME_LIB_DIR}/*.dll")
        if(NOT ONNXRUNTIME_DLLS)
            file(GLOB ONNXRUNTIME_DLLS "${ONNXRUNTIME_LIB_DIR}/../bin/*.dll")
        endif()
        if(ONNXRUNTIME_DLLS)
            foreach(DLL ${ONNXRUNTIME_DLLS})
                message(STATUS "Will copy ONNX Runtime DLL: ${DLL}")
                add_custom_command(TARGET PitchNet POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DLL}"
                    "$<TARGET_FILE_DIR:PitchNet>")

                add_custom_command(TARGET PitchNetPlugin_VST3 POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DLL}"
                    "$<TARGET_FILE_DIR:PitchNetPlugin_VST3>")
                if(TARGET PitchNetPlugin_AAX)
                    add_custom_command(TARGET PitchNetPlugin_AAX POST_BUILD
                        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${DLL}"
                        "$<TARGET_FILE_DIR:PitchNetPlugin_AAX>")
                endif()
            endforeach()
        else()
            message(WARNING "No ONNX Runtime DLLs found to copy")
        endif()
        
        # Copy CUDA runtime DLLs if CUDA is enabled
        if(USE_CUDA)
            # Optional bundled CUDA runtime (redistributable) to avoid system dependency
            # If USE_BUNDLED_CUDA_RUNTIME is ON, we first look for a local redistributable dir,
            # otherwise try to download from CUDA_REDIST_URL (if provided).
            if(USE_BUNDLED_CUDA_RUNTIME)
                set(CUDA_REDIST_DIR "${CMAKE_SOURCE_DIR}/vendor/cuda/bin")
                if(NOT EXISTS "${CUDA_REDIST_DIR}")
                    set(CUDA_REDIST_DIR "${CMAKE_BINARY_DIR}/cuda_redist/bin")
                endif()

                # Download redistributable if URL is provided and dir not present
                if(NOT EXISTS "${CUDA_REDIST_DIR}" AND CUDA_REDIST_URL)
                    message(STATUS "Downloading CUDA runtime redistributable from ${CUDA_REDIST_URL}")
                    file(DOWNLOAD "${CUDA_REDIST_URL}"
                        "${CMAKE_BINARY_DIR}/cuda_redist.zip"
                        SHOW_PROGRESS)
                    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/cuda_redist")
                    execute_process(COMMAND ${CMAKE_COMMAND} -E tar xzf "${CMAKE_BINARY_DIR}/cuda_redist.zip"
                                    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/cuda_redist")
                    # Try common layout: cuda_redist/bin
                    if(EXISTS "${CMAKE_BINARY_DIR}/cuda_redist/bin")
                        set(CUDA_REDIST_DIR "${CMAKE_BINARY_DIR}/cuda_redist/bin")
                    endif()
                endif()
            endif()

            # Common CUDA installation paths
            set(CUDA_PATHS
                "$ENV{CUDA_PATH}/bin"
                "C:/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v12.0/bin"
                "C:/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v12.1/bin"
                "C:/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v12.2/bin"
                "C:/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v11.8/bin"
                "C:/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v11.9/bin"
            )
            
            # CUDA runtime DLLs needed by ONNX Runtime
            set(CUDA_DLLS
                "cublasLt64_12.dll"
                "cublas64_12.dll"
                "cudnn64_8.dll"
                "cufft64_12.dll"
                "curand64_12.dll"
                "cusolver64_12.dll"
                "cusparse64_12.dll"
                "cudart64_12.dll"
            )
            
            # Also try version 11 DLLs
            list(APPEND CUDA_DLLS
                "cublasLt64_11.dll"
                "cublas64_11.dll"
                "cufft64_11.dll"
                "curand64_11.dll"
                "cusolver64_11.dll"
                "cusparse64_11.dll"
                "cudart64_11.dll"
            )
            
            # Find CUDA bin directory (prefer bundled redistributable if present)
            set(CUDA_BIN_DIR "")
            if(USE_BUNDLED_CUDA_RUNTIME AND EXISTS "${CUDA_REDIST_DIR}")
                set(CUDA_BIN_DIR "${CUDA_REDIST_DIR}")
                message(STATUS "Using bundled CUDA runtime from: ${CUDA_BIN_DIR}")
            endif()

            foreach(CUDA_PATH ${CUDA_PATHS})
                if(NOT CUDA_BIN_DIR AND EXISTS "${CUDA_PATH}")
                    set(CUDA_BIN_DIR "${CUDA_PATH}")
                    message(STATUS "Found CUDA bin directory: ${CUDA_BIN_DIR}")
                    break()
                endif()
            endforeach()
            
            if(CUDA_BIN_DIR)
                foreach(CUDA_DLL ${CUDA_DLLS})
                    set(CUDA_DLL_PATH "${CUDA_BIN_DIR}/${CUDA_DLL}")
                    if(EXISTS "${CUDA_DLL_PATH}")
                        message(STATUS "Will copy CUDA DLL: ${CUDA_DLL}")
                        add_custom_command(TARGET PitchNet POST_BUILD
                            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            "${CUDA_DLL_PATH}"
                            "$<TARGET_FILE_DIR:PitchNet>")
                        
                        add_custom_command(TARGET PitchNetPlugin_VST3 POST_BUILD
                            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            "${CUDA_DLL_PATH}"
                            "$<TARGET_FILE_DIR:PitchNetPlugin_VST3>")
                        if(TARGET PitchNetPlugin_AAX)
                            add_custom_command(TARGET PitchNetPlugin_AAX POST_BUILD
                                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                                "${CUDA_DLL_PATH}"
                                "$<TARGET_FILE_DIR:PitchNetPlugin_AAX>")
                        endif()
                    endif()
                endforeach()
            else()
                message(WARNING "CUDA bin directory not found. CUDA runtime DLLs will not be copied.")
                message(WARNING "Please ensure CUDA Toolkit is installed and CUDA_PATH environment variable is set.")
                message(WARNING "Or manually copy CUDA DLLs from CUDA installation to the output directory.")
            endif()
        endif()

        # Copy DirectML runtime DLL if explicitly requested (Windows only)
        # Note: DirectML is typically included in Windows 10/11 and will be loaded from the system
        if(USE_DIRECTML AND USE_BUNDLED_DIRECTML_RUNTIME)
            set(DML_DLLS "DirectML.dll")
            set(DML_BIN_DIR "")

            # DirectML version for auto-download
            if(NOT DIRECTML_VERSION)
                set(DIRECTML_VERSION "1.15.4")
            endif()

            # Check for pre-existing DirectML in vendor directory
            set(DML_REDIST_DIR "${CMAKE_SOURCE_DIR}/vendor/directml/bin")

            # If not found, check/download to build directory
            if(NOT EXISTS "${DML_REDIST_DIR}/DirectML.dll")
                set(DML_DOWNLOAD_DIR "${CMAKE_BINARY_DIR}/_deps/directml-src")
                set(DML_REDIST_DIR "${DML_DOWNLOAD_DIR}/bin/x64-win")

                # Auto-download from NuGet if not present
                if(NOT EXISTS "${DML_REDIST_DIR}/DirectML.dll")
                    set(DML_NUGET_URL "https://www.nuget.org/api/v2/package/Microsoft.AI.DirectML/${DIRECTML_VERSION}")
                    set(DML_NUPKG_PATH "${CMAKE_BINARY_DIR}/_deps/directml.nupkg")

                    message(STATUS "Downloading DirectML ${DIRECTML_VERSION} from NuGet...")
                    file(DOWNLOAD "${DML_NUGET_URL}" "${DML_NUPKG_PATH}"
                        SHOW_PROGRESS
                        STATUS DML_DOWNLOAD_STATUS)

                    list(GET DML_DOWNLOAD_STATUS 0 DML_DOWNLOAD_RESULT)
                    if(DML_DOWNLOAD_RESULT EQUAL 0)
                        message(STATUS "Extracting DirectML package...")
                        file(MAKE_DIRECTORY "${DML_DOWNLOAD_DIR}")
                        execute_process(
                            COMMAND ${CMAKE_COMMAND} -E tar xf "${DML_NUPKG_PATH}"
                            WORKING_DIRECTORY "${DML_DOWNLOAD_DIR}"
                            RESULT_VARIABLE DML_EXTRACT_RESULT)

                        if(NOT DML_EXTRACT_RESULT EQUAL 0)
                            message(WARNING "Failed to extract DirectML package")
                        endif()
                    else()
                        message(WARNING "Failed to download DirectML: ${DML_DOWNLOAD_STATUS}")
                    endif()
                endif()
            endif()

            if(EXISTS "${DML_REDIST_DIR}/DirectML.dll")
                set(DML_BIN_DIR "${DML_REDIST_DIR}")
                message(STATUS "Using bundled DirectML ${DIRECTML_VERSION} from: ${DML_BIN_DIR}")

                foreach(DML_DLL ${DML_DLLS})
                    set(DML_DLL_PATH "${DML_BIN_DIR}/${DML_DLL}")
                    if(EXISTS "${DML_DLL_PATH}")
                        message(STATUS "Will copy DirectML DLL: ${DML_DLL_PATH}")
                        add_custom_command(TARGET PitchNet POST_BUILD
                            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            "${DML_DLL_PATH}"
                            "$<TARGET_FILE_DIR:PitchNet>")

                        add_custom_command(TARGET PitchNetPlugin_VST3 POST_BUILD
                            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            "${DML_DLL_PATH}"
                            "$<TARGET_FILE_DIR:PitchNetPlugin_VST3>")
                        if(TARGET PitchNetPlugin_AAX)
                            add_custom_command(TARGET PitchNetPlugin_AAX POST_BUILD
                                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                                "${DML_DLL_PATH}"
                                "$<TARGET_FILE_DIR:PitchNetPlugin_AAX>")
                        endif()
                    endif()
                endforeach()
            else()
                message(WARNING "USE_BUNDLED_DIRECTML_RUNTIME is ON but DirectML.dll not found.")
                message(WARNING "Check network connection or place DirectML.dll in vendor/directml/bin/")
            endif()
        elseif(USE_DIRECTML)
            message(STATUS "DirectML will be loaded from the system (included in Windows 10/11)")
        endif()
    elseif(APPLE)
        # macOS: Embed dylib in app bundle and plugin bundles
        get_filename_component(ONNXRUNTIME_LIB_DIR ${ONNXRUNTIME_LIBRARY} DIRECTORY)
        file(GLOB ONNXRUNTIME_DYLIBS "${ONNXRUNTIME_LIB_DIR}/libonnxruntime.*.dylib")
        if(ONNXRUNTIME_DYLIBS)
            list(GET ONNXRUNTIME_DYLIBS 0 ONNXRUNTIME_VERSIONED_DYLIB)
            get_filename_component(ONNXRUNTIME_VERSIONED_DYLIB_NAME "${ONNXRUNTIME_VERSIONED_DYLIB}" NAME)
            add_custom_command(TARGET PitchNet POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:PitchNet>/Contents/Frameworks"
                COMMAND ${CMAKE_COMMAND} -DDEST="$<TARGET_BUNDLE_DIR:PitchNet>/Contents/Frameworks" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CleanOnnxRuntimeFrameworks.cmake")
            add_custom_command(TARGET PitchNetPlugin_VST3 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:PitchNetPlugin_VST3>/Contents/Frameworks"
                COMMAND ${CMAKE_COMMAND} -DDEST="$<TARGET_BUNDLE_DIR:PitchNetPlugin_VST3>/Contents/Frameworks" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CleanOnnxRuntimeFrameworks.cmake")
            add_custom_command(TARGET PitchNetPlugin_AU POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AU>/Contents/Frameworks"
                COMMAND ${CMAKE_COMMAND} -DDEST="$<TARGET_BUNDLE_DIR:PitchNetPlugin_AU>/Contents/Frameworks" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CleanOnnxRuntimeFrameworks.cmake")
            if(TARGET PitchNetPlugin_AAX)
                add_custom_command(TARGET PitchNetPlugin_AAX POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AAX>/Contents/Frameworks"
                    COMMAND ${CMAKE_COMMAND} -DDEST="$<TARGET_BUNDLE_DIR:PitchNetPlugin_AAX>/Contents/Frameworks" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CleanOnnxRuntimeFrameworks.cmake")
            endif()
            foreach(DYLIB ${ONNXRUNTIME_DYLIBS})
                message(STATUS "Will embed ONNX Runtime dylib: ${DYLIB}")
                # Standalone app
                add_custom_command(TARGET PitchNet POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DYLIB}"
                    "$<TARGET_BUNDLE_DIR:PitchNet>/Contents/Frameworks/")
                # VST3 plugin
                add_custom_command(TARGET PitchNetPlugin_VST3 POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DYLIB}"
                    "$<TARGET_BUNDLE_DIR:PitchNetPlugin_VST3>/Contents/Frameworks/")
                # AU plugin
                add_custom_command(TARGET PitchNetPlugin_AU POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DYLIB}"
                    "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AU>/Contents/Frameworks/")
                # AAX plugin
                if(TARGET PitchNetPlugin_AAX)
                    add_custom_command(TARGET PitchNetPlugin_AAX POST_BUILD
                        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${DYLIB}"
                        "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AAX>/Contents/Frameworks/")
                endif()
            endforeach()
            add_custom_command(TARGET PitchNet POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E create_symlink
                "${ONNXRUNTIME_VERSIONED_DYLIB_NAME}"
                "$<TARGET_BUNDLE_DIR:PitchNet>/Contents/Frameworks/libonnxruntime.dylib")
            add_custom_command(TARGET PitchNetPlugin_VST3 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E create_symlink
                "${ONNXRUNTIME_VERSIONED_DYLIB_NAME}"
                "$<TARGET_BUNDLE_DIR:PitchNetPlugin_VST3>/Contents/Frameworks/libonnxruntime.dylib")
            add_custom_command(TARGET PitchNetPlugin_AU POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E create_symlink
                "${ONNXRUNTIME_VERSIONED_DYLIB_NAME}"
                "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AU>/Contents/Frameworks/libonnxruntime.dylib")
            if(TARGET PitchNetPlugin_AAX)
                add_custom_command(TARGET PitchNetPlugin_AAX POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E create_symlink
                    "${ONNXRUNTIME_VERSIONED_DYLIB_NAME}"
                    "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AAX>/Contents/Frameworks/libonnxruntime.dylib")
            endif()
            # Fix rpath for all targets using install_name_tool
            add_custom_command(TARGET PitchNet POST_BUILD
                COMMAND install_name_tool -add_rpath "@executable_path/../Frameworks" "$<TARGET_FILE:PitchNet>" 2>/dev/null || true)
            add_custom_command(TARGET PitchNetPlugin_VST3 POST_BUILD
                COMMAND install_name_tool -add_rpath "@loader_path/../Frameworks" "$<TARGET_BUNDLE_DIR:PitchNetPlugin_VST3>/Contents/MacOS/${PITCHNET_PRODUCT_NAME}" 2>/dev/null || true)
            add_custom_command(TARGET PitchNetPlugin_AU POST_BUILD
                COMMAND install_name_tool -add_rpath "@loader_path/../Frameworks" "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AU>/Contents/MacOS/${PITCHNET_PRODUCT_NAME}" 2>/dev/null || true)
            if(TARGET PitchNetPlugin_AAX)
                add_custom_command(TARGET PitchNetPlugin_AAX POST_BUILD
                    COMMAND install_name_tool -add_rpath "@loader_path/../Frameworks" "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AAX>/Contents/MacOS/${PITCHNET_PRODUCT_NAME}" 2>/dev/null || true)
            endif()
        endif()
    endif()
endif()

if(APPLE)
    target_compile_definitions(pitchnet_core PUBLIC HAVE_COREML=1)
    target_link_libraries(pitchnet_core PUBLIC
        "-framework Foundation"
        "-framework CoreML")
endif()

# Set C++ standard
target_compile_features(PitchNet PRIVATE cxx_std_17)
target_compile_features(PitchNetPlugin PRIVATE cxx_std_17)

# Platform-specific settings
if(WIN32)
    # NOMINMAX prevents Windows.h from defining min/max macros that conflict with std::min/std::max
    target_compile_definitions(pitchnet_core PUBLIC
        NOMINMAX
        JUCE_WASAPI=1
        JUCE_DIRECTSOUND=1
        JUCE_ASIO=${PITCHNET_JUCE_ASIO}
        JUCE_ASIO_USE_EXTERNAL_SDK=${PITCHNET_JUCE_ASIO_EXTERNAL})
elseif(APPLE)
    target_compile_definitions(pitchnet_core PUBLIC
        JUCE_COREAUDIO=1)
else()
    target_compile_definitions(pitchnet_core PUBLIC
        JUCE_ALSA=1
        JUCE_JACK=1)
endif()

# Common definitions
target_compile_definitions(pitchnet_core PUBLIC
    PITCHNET_LOGGING_ENABLED=$<NOT:$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>>
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1
    PITCHNET_PROJECT_RESOURCES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Resources")

# For Linux distribution packages, which keep the runtime resources (models,
# lang, fonts) in a directory such as /usr/share/pitchnet. When unset, a
# release build looks in /opt/Session Loops/PitchNet. A per-user install takes
# precedence either way.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(PITCHNET_SYSTEM_RESOURCES_DIR "" CACHE PATH
        "Directory a release build loads its runtime resources from")
    if(PITCHNET_SYSTEM_RESOURCES_DIR)
        target_compile_definitions(pitchnet_core PUBLIC
            PITCHNET_SYSTEM_RESOURCES_DIR="${PITCHNET_SYSTEM_RESOURCES_DIR}")
    endif()
endif()

target_compile_definitions(pitchnet_ui PRIVATE
    PITCHNET_VERSION_STRING="${PROJECT_VERSION}")

target_compile_definitions(pitchnet_ui PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)

target_compile_definitions(PitchNet PRIVATE
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:PitchNet,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:PitchNet,JUCE_VERSION>")

target_compile_definitions(PitchNetPlugin PRIVATE
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:PitchNetPlugin,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:PitchNetPlugin,JUCE_VERSION>")

# Check required models
set(MODELS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Resources/models")
# fcpe.onnx is not required: FCPE is a debug-only detector and the model is not
# in git. Debug builds that select FCPE report the missing model at analysis.
set(REQUIRED_MODELS
    swift_f0.onnx
    cent_table.bin
    mel_filterbank.bin
)
if(APPLE)
    list(APPEND REQUIRED_MODELS pc_nsf_hifigan.mlmodelc)
else()
    list(APPEND REQUIRED_MODELS pc_nsf_hifigan.onnx)
endif()

# Check required GAME models
set(GAME_DIR "${MODELS_DIR}/GAME")
set(REQUIRED_GAME_MODELS
    encoder.onnx
    segmenter.onnx
    estimator.onnx
    bd2dur.onnx
    dur2bd.onnx
    config.json
)

# Auto-download GAME models if missing
set(GAME_MODELS_MISSING FALSE)
foreach(GMODEL ${REQUIRED_GAME_MODELS})
    if(NOT EXISTS "${GAME_DIR}/${GMODEL}")
        set(GAME_MODELS_MISSING TRUE)
        break()
    endif()
endforeach()

if(GAME_MODELS_MISSING)
    message(STATUS "GAME models not found, downloading...")
    if(NOT GAME_MODELS_URL)
        string(REGEX REPLACE "^v" "" GAME_MODELS_VERSION_NAME "${GAME_MODELS_VERSION}")
        set(GAME_MODELS_URL "https://github.com/openvpi/GAME/releases/download/${GAME_MODELS_VERSION}/GAME-${GAME_MODELS_VERSION_NAME}-small-onnx.zip")
    endif()
    set(GAME_ZIP_URL "${GAME_MODELS_URL}")
    set(GAME_ZIP_PATH "${CMAKE_BINARY_DIR}/GAME-1.0-small-onnx.zip")
    set(GAME_EXTRACT_DIR "${CMAKE_BINARY_DIR}/_game_extract")

    file(DOWNLOAD "${GAME_ZIP_URL}" "${GAME_ZIP_PATH}"
         STATUS GAME_DL_STATUS
         SHOW_PROGRESS)
    list(GET GAME_DL_STATUS 0 GAME_DL_CODE)
    if(NOT GAME_DL_CODE EQUAL 0)
        message(FATAL_ERROR "Failed to download GAME models: ${GAME_DL_STATUS}")
    endif()

    file(MAKE_DIRECTORY "${GAME_EXTRACT_DIR}")
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E tar xf "${GAME_ZIP_PATH}"
        WORKING_DIRECTORY "${GAME_EXTRACT_DIR}"
        RESULT_VARIABLE GAME_EXTRACT_RESULT)
    if(NOT GAME_EXTRACT_RESULT EQUAL 0)
        message(FATAL_ERROR "Failed to extract GAME models")
    endif()

    # Find and copy extracted files into Resources/models/GAME
    file(MAKE_DIRECTORY "${GAME_DIR}")
    file(GLOB_RECURSE GAME_EXTRACTED_FILES "${GAME_EXTRACT_DIR}/*.onnx" "${GAME_EXTRACT_DIR}/config.json")
    foreach(GFILE ${GAME_EXTRACTED_FILES})
        get_filename_component(GNAME "${GFILE}" NAME)
        file(COPY "${GFILE}" DESTINATION "${GAME_DIR}")
    endforeach()

    # Clean up
    file(REMOVE "${GAME_ZIP_PATH}")
    file(REMOVE_RECURSE "${GAME_EXTRACT_DIR}")
    message(STATUS "GAME models downloaded and extracted to ${GAME_DIR}")
endif()

# Optional models, fetched from this repository's "models" release when missing:
# Basic Pitch (polyphonic note evidence; the input-type classifier's polyphony check)
# and YAMNet (the input-type classifier's voice check). The features that use them
# fall back without them, so a failed download is a warning, not an error. Each is
# pinned by SHA-256; a different local file is kept, with a warning.
set(PITCHNET_MODELS_RELEASE_URL "https://github.com/SessionLoops/PitchNet/releases/download/models"
    CACHE STRING "Base URL of the release holding PitchNet's own model assets")
set(OPTIONAL_MODELS
    "basic_pitch_nmp.onnx|2c3c1d144bfa61ad236e92e169c13535c880469a12a047d4e73451f2c059a0ec"
    "yamnet.onnx|132d6cf2a92bd6e2b2f52ef228a52bede42194d1aa9639cdf0bda34e90056a1f"
)
foreach(OPT_ENTRY ${OPTIONAL_MODELS})
    string(REPLACE "|" ";" OPT_PARTS "${OPT_ENTRY}")
    list(GET OPT_PARTS 0 OPT_NAME)
    list(GET OPT_PARTS 1 OPT_SHA256)
    set(OPT_PATH "${MODELS_DIR}/${OPT_NAME}")
    if(EXISTS "${OPT_PATH}")
        file(SHA256 "${OPT_PATH}" OPT_HAVE)
        if(NOT OPT_HAVE STREQUAL OPT_SHA256)
            message(WARNING "${OPT_NAME} is not the pinned version (SHA-256 ${OPT_HAVE}); keeping the local file")
        endif()
        continue()
    endif()
    message(STATUS "Downloading optional model ${OPT_NAME}...")
    # The hash is checked after the download rather than with EXPECTED_HASH, which
    # would make a mismatch a fatal configure error.
    file(DOWNLOAD "${PITCHNET_MODELS_RELEASE_URL}/${OPT_NAME}" "${OPT_PATH}.part" STATUS OPT_STATUS)
    list(GET OPT_STATUS 0 OPT_CODE)
    set(OPT_HAVE "")
    if(OPT_CODE EQUAL 0)
        file(SHA256 "${OPT_PATH}.part" OPT_HAVE)
    endif()
    if(OPT_CODE EQUAL 0 AND OPT_HAVE STREQUAL OPT_SHA256)
        file(RENAME "${OPT_PATH}.part" "${OPT_PATH}")
        message(STATUS "Downloaded ${OPT_NAME}")
    else()
        file(REMOVE "${OPT_PATH}.part")
        if(OPT_CODE EQUAL 0)
            message(WARNING "Downloaded ${OPT_NAME} has SHA-256 ${OPT_HAVE}, expected ${OPT_SHA256}; not installed")
        else()
            message(WARNING "Could not download optional model ${OPT_NAME}: ${OPT_STATUS}")
        endif()
    endif()
endforeach()

# CoreML vocoder (macOS only): pc_nsf_hifigan.mlmodelc is not in git, so fetch it
# from this repository's "models" release when missing. It is required, so a failed
# download or a hash mismatch is a fatal configure error.
if(APPLE)
    set(COREML_VOCODER_NAME "pc_nsf_hifigan.mlmodelc")
    set(COREML_VOCODER_SHA256 "e511eca773fd4fc484da1ee5a5ff2bf745156587194e0dceb90f4b5c6227e341")
    set(COREML_VOCODER_URL "${PITCHNET_MODELS_RELEASE_URL}/${COREML_VOCODER_NAME}.zip")
    if(NOT EXISTS "${MODELS_DIR}/${COREML_VOCODER_NAME}")
        message(STATUS "Downloading required model ${COREML_VOCODER_NAME}...")
        set(COREML_VOCODER_ZIP "${CMAKE_BINARY_DIR}/${COREML_VOCODER_NAME}.zip")
        set(COREML_VOCODER_EXTRACT_DIR "${CMAKE_BINARY_DIR}/_coreml_vocoder_extract")
        file(DOWNLOAD "${COREML_VOCODER_URL}" "${COREML_VOCODER_ZIP}"
             STATUS COREML_VOCODER_STATUS SHOW_PROGRESS)
        list(GET COREML_VOCODER_STATUS 0 COREML_VOCODER_CODE)
        if(NOT COREML_VOCODER_CODE EQUAL 0)
            file(REMOVE "${COREML_VOCODER_ZIP}")
            message(FATAL_ERROR "Could not download ${COREML_VOCODER_URL}: ${COREML_VOCODER_STATUS}\n"
                "Download it manually and unzip it into ${MODELS_DIR}")
        endif()
        file(SHA256 "${COREML_VOCODER_ZIP}" COREML_VOCODER_HAVE)
        if(NOT COREML_VOCODER_HAVE STREQUAL COREML_VOCODER_SHA256)
            file(REMOVE "${COREML_VOCODER_ZIP}")
            message(FATAL_ERROR "Downloaded ${COREML_VOCODER_NAME}.zip has SHA-256 ${COREML_VOCODER_HAVE}, "
                "expected ${COREML_VOCODER_SHA256}")
        endif()
        file(REMOVE_RECURSE "${COREML_VOCODER_EXTRACT_DIR}")
        file(MAKE_DIRECTORY "${COREML_VOCODER_EXTRACT_DIR}")
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E tar xf "${COREML_VOCODER_ZIP}"
            WORKING_DIRECTORY "${COREML_VOCODER_EXTRACT_DIR}"
            RESULT_VARIABLE COREML_VOCODER_EXTRACT_RESULT)
        if(NOT COREML_VOCODER_EXTRACT_RESULT EQUAL 0
           OR NOT EXISTS "${COREML_VOCODER_EXTRACT_DIR}/${COREML_VOCODER_NAME}")
            message(FATAL_ERROR "Failed to extract ${COREML_VOCODER_NAME}.zip")
        endif()
        file(COPY "${COREML_VOCODER_EXTRACT_DIR}/${COREML_VOCODER_NAME}" DESTINATION "${MODELS_DIR}")
        file(REMOVE "${COREML_VOCODER_ZIP}")
        file(REMOVE_RECURSE "${COREML_VOCODER_EXTRACT_DIR}")
        message(STATUS "Downloaded ${COREML_VOCODER_NAME}")
    endif()
endif()

# Check required models
foreach(MODEL ${REQUIRED_MODELS})
    if(NOT EXISTS "${MODELS_DIR}/${MODEL}")
        if(MODEL STREQUAL "pc_nsf_hifigan.mlmodelc")
            message(FATAL_ERROR "Required model not found: ${MODELS_DIR}/${MODEL}\n"
                "Download ${PITCHNET_MODELS_RELEASE_URL}/${MODEL}.zip and unzip it into ${MODELS_DIR}")
        else()
            message(FATAL_ERROR "Required model not found: ${MODELS_DIR}/${MODEL}")
        endif()
    endif()
endforeach()
foreach(GMODEL ${REQUIRED_GAME_MODELS})
    if(NOT EXISTS "${GAME_DIR}/${GMODEL}")
        message(FATAL_ERROR "Required GAME model not found: ${GAME_DIR}/${GMODEL}")
    endif()
endforeach()
message(STATUS "All required models found")
message(STATUS "Debug runtime resources will be loaded from ${CMAKE_CURRENT_SOURCE_DIR}/Resources")
if(WIN32)
    message(STATUS "Release runtime resources will first be loaded from the platform common application data directory")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND PITCHNET_SYSTEM_RESOURCES_DIR)
    message(STATUS "Release runtime resources will be loaded from ${PITCHNET_SYSTEM_RESOURCES_DIR}")
else()
    message(STATUS "Release runtime resources will be loaded from the platform resource directory")
endif()

# Re-sign bundles on macOS after all resources are copied
if(APPLE)
    add_custom_command(TARGET PitchNet POST_BUILD
        COMMAND codesign --force --deep -s - "$<TARGET_BUNDLE_DIR:PitchNet>" 2>/dev/null || true
        COMMENT "Re-signing PitchNet bundle")
    add_custom_command(TARGET PitchNetPlugin_VST3 POST_BUILD
        COMMAND codesign --force --deep -s - "$<TARGET_BUNDLE_DIR:PitchNetPlugin_VST3>" 2>/dev/null || true
        COMMENT "Re-signing VST3 bundle")
    add_custom_command(TARGET PitchNetPlugin_AU POST_BUILD
        COMMAND codesign --force --deep -s - "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AU>" 2>/dev/null || true
        COMMENT "Re-signing AU bundle")
    if(TARGET PitchNetPlugin_AAX)
        add_custom_command(TARGET PitchNetPlugin_AAX POST_BUILD
            COMMAND codesign --force --deep -s - "$<TARGET_BUNDLE_DIR:PitchNetPlugin_AAX>" 2>/dev/null || true
            COMMENT "Re-signing AAX bundle")
    endif()
endif()

# Unit tests. Off by default so a normal build and CI are unaffected; enable
# with -DPITCHNET_BUILD_TESTS=ON and run with ctest --test-dir <build-dir>.
if(PITCHNET_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
