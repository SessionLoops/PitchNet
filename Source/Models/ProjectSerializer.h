#pragma once

#include "../JuceHeader.h"
#include "Project.h"
#include <functional>

/**
 * Handles Project serialization to/from JSON format.
 *
 * Design principles:
 * - Decoupled from Project class (Project doesn't know about serialization details)
 * - Uses JUCE's built-in JSON support (no external dependencies)
 * - Stateless utility class
 */
class ProjectSerializer {
public:
    using ProgressCallback = std::function<void(double)>;

    // 6: a "polyphonic" section (a polyphonic take's notes and edits).
    static constexpr int FORMAT_VERSION = 6;

    enum class BinaryArchiveMode {
        // Standalone documents and conventional plug-in state must remain
        // usable without an external audio source.
        selfContained,

        // ARA region state can recover immutable source samples from the host,
        // cheaply rebuild source-derived features, and restore edited audio
        // from the separately persisted processed-region render. Keep edit
        // state, but omit all project-level waveform and mel buffers.
        hostBackedARA
    };

    /**
     * Save project to JSON file.
     */
    static bool saveToFile(const Project& project, const juce::File& file,
                           const ProgressCallback& onProgress = {});

    /**
     * Load project from JSON file.
     */
    static bool loadFromFile(Project& project, const juce::File& file,
                             const ProgressCallback& onProgress = {});

    /**
     * Convert project to JSON object.
     */
    static juce::var toJson(const Project& project,
                            bool includeAnalysisCache = false,
                            bool includePitchData = true,
                            const ProgressCallback& onProgress = {});

    /**
     * Load project from JSON object.
     */
    static bool fromJson(Project& project, const juce::var& json,
                         const ProgressCallback& onProgress = {});

    /**
     * Serialize project metadata as compact JSON plus heavy analysis/render
     * caches as raw binary buffers. Intended for DAW/plugin state archives.
     */
    static bool toBinaryArchive(const Project& project,
                                juce::MemoryBlock& destData,
                                BinaryArchiveMode mode =
                                    BinaryArchiveMode::selfContained);

    /**
     * Same archive, written straight into a caller-owned stream. Lets the
     * plug-in state path emit the archive once instead of building a whole
     * second copy of it in an intermediate MemoryBlock.
     */
    static bool toBinaryArchive(const Project& project,
                                juce::OutputStream& out,
                                BinaryArchiveMode mode =
                                    BinaryArchiveMode::selfContained);

    /**
     * Load a project from toBinaryArchive(). Falls back to false for unknown
     * input so callers can try legacy JSON.
     */
    static bool fromBinaryArchive(Project& project, const void* data,
                                  size_t sizeInBytes);

    // Analysis mode (AnalysisMode.h): an object of stable string identifiers and
    // numbers. A missing or malformed value reads as the default state (vocal,
    // unclassified); unknown identifiers keep their defaults.
    static juce::var analysisModeToJson(const AnalysisModeState& state);
    static AnalysisModeState analysisModeFromJson(const juce::var& json);

    // A polyphonic take: its analysis parameters, its notes and their levels
    // (exact, as a base64 binary block, so the masks rebuilt from them match
    // the saved analysis and the take is drawn before they are) and its edits. Void for a project without one. Reading sets
    // the project's pending restore and its edits; a missing or malformed
    // section leaves both empty (the take then opens as analysed audio only).
    static juce::var polyphonicToJson(const Project& project);
    static void polyphonicFromJson(Project& project, const juce::var& json);

private:
    // Note serialization
    static juce::var noteToJson(const Note& note, bool includeAnalysisCache,
                                bool includePitchData);
    // legacyPitchCenter is the project-wide strength, used for notes saved
    // before each note stored its own (0 when no correction was applied).
    static bool noteFromJson(Note& note, const juce::var& json,
                             float legacyPitchCenter);

    // Pitch data serialization
    static juce::var pitchDataToJson(const AudioData& audioData);
    static bool pitchDataFromJson(AudioData& audioData, const juce::var& json);
    static juce::var audioBufferToJson(const juce::AudioBuffer<float>& buffer,
                                       const ProgressCallback& onProgress = {});
    static bool audioBufferFromJson(juce::AudioBuffer<float>& buffer, const juce::var& json,
                                    const ProgressCallback& onProgress = {});
    static juce::var melSpectrogramToJson(const std::vector<std::vector<float>>& mel,
                                          const ProgressCallback& onProgress = {});
    static bool melSpectrogramFromJson(std::vector<std::vector<float>>& mel, const juce::var& json,
                                       const ProgressCallback& onProgress = {});

    // Array helpers (compact string format)
    static juce::String floatArrayToString(const std::vector<float>& arr, int precision = 4,
                                           const ProgressCallback& onProgress = {});
    static std::vector<float> stringToFloatArray(const juce::String& str,
                                                 const ProgressCallback& onProgress = {});
    static juce::String boolArrayToString(const std::vector<bool>& arr);
    static std::vector<bool> stringToBoolArray(const juce::String& str);

    ProjectSerializer() = delete;
};
