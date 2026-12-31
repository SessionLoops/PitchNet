# Unit tests.
#
# Each test is a standalone executable with its own main(), matching the style
# the files were already written in. They link pitchnet_core, which exposes the
# JUCE modules PUBLIC, so a test gets every include path it needs by linking
# that one target.
#
# Built only when PITCHNET_BUILD_TESTS=ON, so a normal build and CI are
# unaffected:
#
#   cmake -B build -DPITCHNET_BUILD_TESTS=ON
#   cmake --build build
#   ctest --test-dir build --output-on-failure

set(PITCHNET_TEST_SOURCES
    AnalysisModeSerializationTests.cpp
    PolyphonicSerializationTests.cpp
    AnalysisStressTests.cpp
    AraRegionMergeTests.cpp
    AraRegionSliceTests.cpp
    AraChordTrackTests.cpp
    AraTempoMapTests.cpp
    AraNoteContentTests.cpp
    BreathSibilanceTests.cpp
    CanvasRenderQueueTests.cpp
    CommitPhaseAlignTests.cpp
    DrawnNoteCentreTests.cpp
    EditorControllerLifetimeTests.cpp
    FileNameMusicInfoTests.cpp
    FormantShiftTests.cpp
    HostSyncTempoTests.cpp
    MidiReferenceTests.cpp
    NavigationShortcutsTests.cpp
    NoteGainCurveTests.cpp
    LowNoteTests.cpp
    PiecesTests.cpp
    RmvpeTests.cpp
    NonAraLifecycleTests.cpp
    NoteUndoTests.cpp
    OfflineLockWaitTests.cpp
    OctaveErrorRepairTests.cpp
    OriginalWaveformRestoreTests.cpp
    PeakCeilingTests.cpp
    PendingRenderTests.cpp
    PitchDrawingTests.cpp
    PitchCurveGapTests.cpp
    PitchCurveEdgeTests.cpp
    PitchDriftTests.cpp
    PluginStateArchiveTests.cpp
    HarmonicLevelTests.cpp
    BreathLevelTests.cpp
    SmallPitchTests.cpp
    UntouchedNotesTests.cpp
    PsolaStressTests.cpp
    TimelineCoordinateTests.cpp
    TransportControllerLifetimeTests.cpp
    VisualWaveformEnvelopeTests.cpp
    VocoderChunkingTests.cpp)

foreach(test_source IN LISTS PITCHNET_TEST_SOURCES)
    get_filename_component(test_name ${test_source} NAME_WE)

    add_executable(${test_name} ${test_source})
    target_link_libraries(${test_name} PRIVATE pitchnet_core)
    target_compile_features(${test_name} PRIVATE cxx_std_17)

    # The tests assert on results rather than returning a failure code, so a
    # failed assertion aborts the process and CTest sees a non-zero exit.
    add_test(NAME ${test_name} COMMAND ${test_name})

    # NOTE: assert() compiles to nothing under NDEBUG, which release
    # configurations set - so a test written with bare assert() passes
    # vacuously there. Undefining NDEBUG for the target is not the fix: it
    # changes the compile flags for every JUCE source the target pulls in,
    # forcing a full rebuild of JUCE per test. Tests should use a check macro
    # that does not depend on NDEBUG instead; see TestAssert.h.
endforeach()

# Splitting and merging notes live in the piano roll, outside pitchnet_core.
target_sources(PitchCurveEdgeTests PRIVATE
    ../Source/UI/PianoRoll/NoteSplitter.cpp)
target_sources(NoteUndoTests PRIVATE
    ../Source/UI/PianoRoll/NoteSplitter.cpp)

target_compile_definitions(AnalysisStressTests PRIVATE
    PITCHNET_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(RmvpeTests PRIVATE
    PITCHNET_RMVPE_MODEL="${CMAKE_CURRENT_SOURCE_DIR}/../Resources/models/rmvpe.onnx")
target_compile_definitions(LowNoteTests PRIVATE
    PITCHNET_SWIFT_F0_MODEL="${CMAKE_CURRENT_SOURCE_DIR}/../Resources/models/swift_f0.onnx")

# The capture state machine belongs to the plug-in rather than pitchnet_core.
target_sources(NonAraLifecycleTests PRIVATE
    ../Source/Plugin/NonAraCaptureController.cpp)

# Polyphonic note editing (Source/Audio/Polyphonic). The engine has no
# JUCE dependency; the test links pitchnet_core like the others because the
# sources are compiled into it. tools/polyphonic/CMakeLists.txt builds the same
# test without JUCE.
add_executable(PolyphonicTests PolyphonicTests.cpp)
target_link_libraries(PolyphonicTests PRIVATE pitchnet_core)
target_compile_features(PolyphonicTests PRIVATE cxx_std_17)
add_test(NAME PolyphonicTests COMMAND PolyphonicTests)

add_executable(PolyStressTests PolyStressTests.cpp)
target_link_libraries(PolyStressTests PRIVATE pitchnet_core)
target_compile_features(PolyStressTests PRIVATE cxx_std_17)
add_test(NAME PolyStressTests COMMAND PolyStressTests)

add_executable(PolyChordTests PolyChordTests.cpp)
target_link_libraries(PolyChordTests PRIVATE pitchnet_core)
target_compile_features(PolyChordTests PRIVATE cxx_std_17)
add_test(NAME PolyChordTests COMMAND PolyChordTests)

add_executable(BasicPitchEvidenceTests BasicPitchEvidenceTests.cpp)
target_link_libraries(BasicPitchEvidenceTests PRIVATE pitchnet_core)
target_compile_features(BasicPitchEvidenceTests PRIVATE cxx_std_17)
add_test(NAME BasicPitchEvidenceTests COMMAND BasicPitchEvidenceTests)

add_executable(AnalysisModeTests AnalysisModeTests.cpp)
target_link_libraries(AnalysisModeTests PRIVATE pitchnet_core)
target_compile_features(AnalysisModeTests PRIVATE cxx_std_17)
add_test(NAME AnalysisModeTests COMMAND AnalysisModeTests)

add_executable(InputTypeClassifierTests InputTypeClassifierTests.cpp)
target_link_libraries(InputTypeClassifierTests PRIVATE pitchnet_core)
target_compile_features(InputTypeClassifierTests PRIVATE cxx_std_17)
add_test(NAME InputTypeClassifierTests COMMAND InputTypeClassifierTests)

add_executable(PitchMacroScopeTests PitchMacroScopeTests.cpp)
target_link_libraries(PitchMacroScopeTests PRIVATE pitchnet_core)
target_compile_features(PitchMacroScopeTests PRIVATE cxx_std_17)
add_test(NAME PitchMacroScopeTests COMMAND PitchMacroScopeTests)

add_executable(TrackUndoTests TrackUndoTests.cpp)
target_link_libraries(TrackUndoTests PRIVATE pitchnet_core)
target_compile_features(TrackUndoTests PRIVATE cxx_std_17)
add_test(NAME TrackUndoTests COMMAND TrackUndoTests)

add_executable(TrackGestureTests TrackGestureTests.cpp)
target_link_libraries(TrackGestureTests PRIVATE pitchnet_ui)
target_compile_features(TrackGestureTests PRIVATE cxx_std_17)
add_test(NAME TrackGestureTests COMMAND TrackGestureTests)

add_executable(PitchMacroRenderTests PitchMacroRenderTests.cpp)
target_link_libraries(PitchMacroRenderTests PRIVATE pitchnet_ui)
target_compile_features(PitchMacroRenderTests PRIVATE cxx_std_17)
add_test(NAME PitchMacroRenderTests COMMAND PitchMacroRenderTests)

add_executable(AccessibilityTests AccessibilityTests.cpp)
target_link_libraries(AccessibilityTests PRIVATE pitchnet_ui)
target_compile_features(AccessibilityTests PRIVATE cxx_std_17)
add_test(NAME AccessibilityTests COMMAND AccessibilityTests)

add_executable(NoteUndoUiTests NoteUndoUiTests.cpp)
target_link_libraries(NoteUndoUiTests PRIVATE pitchnet_ui)
target_compile_features(NoteUndoUiTests PRIVATE cxx_std_17)
add_test(NAME NoteUndoUiTests COMMAND NoteUndoUiTests)

add_executable(EditorMacroTests EditorMacroTests.cpp)
target_link_libraries(EditorMacroTests PRIVATE pitchnet_ui)
target_compile_features(EditorMacroTests PRIVATE cxx_std_17)
add_test(NAME EditorMacroTests COMMAND EditorMacroTests)

add_executable(ProjectFileUiTests ProjectFileUiTests.cpp)
target_link_libraries(ProjectFileUiTests PRIVATE pitchnet_ui)
target_compile_features(ProjectFileUiTests PRIVATE cxx_std_17)
add_test(NAME ProjectFileUiTests COMMAND ProjectFileUiTests)

# Not a test: scores both synthesis engines on recordings (tools/quality/README.md).
add_executable(pitchnet_takes EXCLUDE_FROM_ALL ../tools/quality/takes.cpp)
target_link_libraries(pitchnet_takes PRIVATE pitchnet_core)
target_compile_features(pitchnet_takes PRIVATE cxx_std_17)
add_executable(McpServerTests McpServerTests.cpp)
target_link_libraries(McpServerTests PRIVATE pitchnet_core)
target_compile_features(McpServerTests PRIVATE cxx_std_17)
add_test(NAME McpServerTests COMMAND McpServerTests)

add_executable(AiCommandsUiTests AiCommandsUiTests.cpp)
target_link_libraries(AiCommandsUiTests PRIVATE pitchnet_ui)
target_compile_features(AiCommandsUiTests PRIVATE cxx_std_17)
add_test(NAME AiCommandsUiTests COMMAND AiCommandsUiTests)

add_executable(AiToolsUiTests AiToolsUiTests.cpp)
target_link_libraries(AiToolsUiTests PRIVATE pitchnet_ui)
target_compile_features(AiToolsUiTests PRIVATE cxx_std_17)
add_test(NAME AiToolsUiTests COMMAND AiToolsUiTests)
