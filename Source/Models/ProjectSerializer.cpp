#include "../Utils/NoteAmplitude.h"
#include "ProjectSerializer.h"
#include "../Audio/BreathSibilanceAnalysis.h"
#include "../Utils/Constants.h"
#include "../Utils/MelSpectrogram.h"
#include "../Utils/PitchCurveProcessor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>

namespace
{
constexpr std::uint32_t kProjectArchiveMagic = 0x504E4152u; // PNAR
constexpr int kProjectArchiveVersion = 10;
constexpr int kProjectArchiveHasOriginalWaveform = 1 << 0;
constexpr int kProjectArchiveHasMelSpectrogram = 1 << 1;
constexpr int kProjectArchiveHasRenderedWaveform = 1 << 2;

juce::var writeMidiReference(const MidiReference::State& state)
{
    auto* guide = new juce::DynamicObject();
    guide->setProperty("filename", state.guide->filename);
    guide->setProperty("visible", state.visible);
    guide->setProperty("alignment", state.alignToSongStart ? "song" : "clip");
    guide->setProperty("selectedTrack", state.guide->tracks[state.selectedTrack].number);

    juce::Array<juce::var> tracks;
    for (const auto& track : state.guide->tracks)
    {
        auto* trackObject = new juce::DynamicObject();
        trackObject->setProperty("number", track.number);
        trackObject->setProperty("name", track.name);
        juce::Array<juce::var> notes;
        for (const auto& note : track.notes)
            notes.add(juce::Array<juce::var>{ note.startSeconds, note.endSeconds, note.midiPitch });
        trackObject->setProperty("notes", std::move(notes));
        tracks.add(trackObject);
    }
    guide->setProperty("tracks", std::move(tracks));
    return guide;
}

MidiReference::State readMidiReference(const juce::var& value)
{
    const auto tracks = value.getProperty("tracks", {});
    const auto* trackArray = tracks.getArray();
    if (!trackArray)
        return {};

    auto guide = std::make_shared<MidiReference::Guide>();
    guide->filename = value.getProperty("filename", {}).toString();
    const int selectedNumber = value.getProperty("selectedTrack", 0);
    size_t selectedTrack = 0;
    for (const auto& trackValue : *trackArray)
    {
        const int number = trackValue.getProperty("number", 0);
        const auto notes = trackValue.getProperty("notes", {});
        const auto* noteArray = notes.getArray();
        if (number <= 0 || !noteArray)
            continue;

        MidiReference::Track track{ number, trackValue.getProperty("name", {}).toString(), {} };
        track.notes.reserve(static_cast<size_t>(noteArray->size()));
        for (const auto& noteValue : *noteArray)
        {
            const auto* fields = noteValue.getArray();
            if (!fields || fields->size() != 3)
                continue;

            const auto isNumber = [](const juce::var& field)
            {
                return field.isInt() || field.isInt64() || field.isDouble();
            };
            const auto& startField = fields->getReference(0);
            const auto& endField = fields->getReference(1);
            const auto& pitchField = fields->getReference(2);
            if (!isNumber(startField) || !isNumber(endField) || !pitchField.isInt())
                continue;

            const double start = startField;
            const double end = endField;
            const int pitch = pitchField;
            if (std::isfinite(start) && std::isfinite(end) && start >= 0.0 && end > start
                && juce::isPositiveAndBelow(pitch, 128))
                track.notes.push_back({ start, end, pitch });
        }

        if (track.notes.empty())
            continue;
        if (number == selectedNumber)
            selectedTrack = guide->tracks.size();
        guide->tracks.push_back(std::move(track));
    }

    if (guide->tracks.empty())
        return {};

    // No "alignment": saved before the choice, when the guide began at the clip.
    const bool alignToSongStart = value.getProperty("alignment", "clip").toString() == "song";
    return { std::move(guide), selectedTrack, static_cast<bool>(value.getProperty("visible", false)),
             alignToSongStart };
}

bool writeString(juce::OutputStream& out, const juce::String& text)
{
    const auto bytes = text.getNumBytesAsUTF8();
    return out.writeInt64(static_cast<juce::int64>(bytes)) &&
           out.write(text.toRawUTF8(), bytes);
}

juce::String readString(juce::InputStream& in)
{
    const auto bytes = in.readInt64();
    if (bytes < 0 || bytes > std::numeric_limits<int>::max())
        return {};

    juce::MemoryBlock data(static_cast<size_t>(bytes));
    if (bytes > 0 && in.read(data.getData(), static_cast<int>(bytes)) != bytes)
        return {};

    return juce::String(
        juce::CharPointer_UTF8(static_cast<const char*>(data.getData())),
        static_cast<size_t>(bytes));
}

bool writeFloatVector(juce::OutputStream& out, const std::vector<float>& values)
{
    if (!out.writeInt64(static_cast<juce::int64>(values.size())))
        return false;
    if (values.empty())
        return true;
    return out.write(values.data(), values.size() * sizeof(float));
}

bool readFloatVector(juce::InputStream& in, std::vector<float>& values)
{
    const auto count = in.readInt64();
    if (count < 0 || count > std::numeric_limits<int>::max())
        return false;

    values.resize(static_cast<size_t>(count));
    if (values.empty())
        return true;

    const auto bytes = static_cast<int>(values.size() * sizeof(float));
    return in.read(values.data(), bytes) == bytes;
}

bool writeBoolVector(juce::OutputStream& out, const std::vector<bool>& values)
{
    if (!out.writeInt64(static_cast<juce::int64>(values.size())))
        return false;

    for (bool value : values)
        if (!out.writeByte(value ? 1 : 0))
            return false;
    return true;
}

bool readBoolVector(juce::InputStream& in, std::vector<bool>& values)
{
    const auto count = in.readInt64();
    if (count < 0 || count > std::numeric_limits<int>::max())
        return false;

    values.assign(static_cast<size_t>(count), false);
    for (size_t i = 0; i < values.size(); ++i)
        values[i] = in.readByte() != 0;
    return true;
}

bool writeAudioBuffer(juce::OutputStream& out,
                      const juce::AudioBuffer<float>& buffer)
{
    if (!out.writeInt(buffer.getNumChannels()) ||
        !out.writeInt(buffer.getNumSamples()))
        return false;

    const auto bytes = static_cast<size_t>(buffer.getNumSamples()) *
                       sizeof(float);
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        if (bytes > 0 && !out.write(buffer.getReadPointer(ch), bytes))
            return false;
    return true;
}

bool readAudioBuffer(juce::InputStream& in, juce::AudioBuffer<float>& buffer)
{
    const int channels = in.readInt();
    const int samples = in.readInt();
    if (channels < 0 || samples < 0)
        return false;

    buffer.setSize(channels, samples, false, false, true);
    buffer.clear();
    const auto bytes = static_cast<size_t>(samples) * sizeof(float);
    for (int ch = 0; ch < channels; ++ch)
        if (bytes > 0 &&
            in.read(buffer.getWritePointer(ch), static_cast<int>(bytes)) !=
                static_cast<int>(bytes))
            return false;
    return true;
}

bool readMel(juce::InputStream& in, std::vector<std::vector<float>>& mel)
{
    const auto frames = in.readInt64();
    if (frames < 0 || frames > std::numeric_limits<int>::max())
        return false;

    mel.resize(static_cast<size_t>(frames));
    for (auto& frame : mel)
        if (!readFloatVector(in, frame))
            return false;
    return true;
}

void reportProgress(const ProjectSerializer::ProgressCallback& onProgress,
                    double progress)
{
    if (onProgress)
        onProgress(juce::jlimit(0.0, 1.0, progress));
}

ProjectSerializer::ProgressCallback makeSubProgress(
    const ProjectSerializer::ProgressCallback& parent,
    double start,
    double end)
{
    if (!parent)
        return {};
    return [parent, start, end](double fraction)
    {
        parent(start + (end - start) * juce::jlimit(0.0, 1.0, fraction));
    };
}

std::filesystem::path toFsPath(const juce::File& file)
{
#if JUCE_WINDOWS
    return std::filesystem::path(file.getFullPathName().toWideCharPointer());
#else
    return std::filesystem::path(file.getFullPathName().toStdString());
#endif
}

juce::File resolveSaveTarget(const juce::File& file)
{
    juce::File target = file;
    for (int depth = 0; depth < 16 && target.isSymbolicLink(); ++depth)
    {
        const auto next = target.getLinkedTarget();
        if (next == target || next == juce::File{})
            break;
        target = next;
    }
    return target;
}

class ProgressOutputStream final : public juce::OutputStream
{
public:
    ProgressOutputStream(juce::OutputStream& target,
                         juce::int64 estimatedBytes,
                         const ProjectSerializer::ProgressCallback& cb)
        : dest(target),
          totalEstimatedBytes(std::max<juce::int64>(1, estimatedBytes)),
          onProgress(cb)
    {
    }

    void flush() override { dest.flush(); }
    bool setPosition(juce::int64 newPosition) override { return dest.setPosition(newPosition); }
    juce::int64 getPosition() override { return dest.getPosition(); }

    bool write(const void* dataToWrite, size_t numberOfBytes) override
    {
        if (!dest.write(dataToWrite, numberOfBytes))
            return false;

        writtenBytes += static_cast<juce::int64>(numberOfBytes);
        if (onProgress && (writtenBytes - lastReportedBytes >= kReportIntervalBytes))
        {
            lastReportedBytes = writtenBytes;
            onProgress(juce::jlimit(
                0.0, 0.99,
                static_cast<double>(writtenBytes) /
                    static_cast<double>(totalEstimatedBytes)));
        }
        return true;
    }

private:
    static constexpr juce::int64 kReportIntervalBytes = 256 * 1024;
    juce::OutputStream& dest;
    juce::int64 totalEstimatedBytes = 1;
    juce::int64 writtenBytes = 0;
    juce::int64 lastReportedBytes = 0;
    ProjectSerializer::ProgressCallback onProgress;
};
} // namespace

bool ProjectSerializer::saveToFile(const Project& project, const juce::File& file,
                                   const ProgressCallback& onProgress) {
    reportProgress(onProgress, 0.0);

    // A .pitchnet document is self-contained: retain its rendered waveform and
    // analysis caches so it can reopen without the original source audio.
    auto json = toJson(project, true, true, makeSubProgress(onProgress, 0.0, 0.85));

    const auto& audioData = project.getAudioData();
    juce::int64 estimatedFloats =
        static_cast<juce::int64>(audioData.waveform.getNumChannels()) *
            static_cast<juce::int64>(audioData.waveform.getNumSamples()) +
        static_cast<juce::int64>(audioData.originalWaveform.getNumChannels()) *
            static_cast<juce::int64>(audioData.originalWaveform.getNumSamples());
    for (const auto& frame : audioData.melSpectrogram)
        estimatedFloats += static_cast<juce::int64>(frame.size());
    const juce::int64 estimatedBytes = estimatedFloats * 10 + 65536;

    const juce::File targetFile = resolveSaveTarget(file);
    juce::TemporaryFile tempFile(targetFile, juce::TemporaryFile::useHiddenFile);
    {
        juce::FileOutputStream fileStream(tempFile.getFile(), 65536);
        if (!fileStream.openedOk())
            return false;

        ProgressOutputStream progressStream(
            fileStream, estimatedBytes,
            makeSubProgress(onProgress, 0.85, 0.99));
        juce::JSON::writeToStream(progressStream, json, /*allOnOneLine=*/true);
        progressStream.flush();
        if (fileStream.getStatus().failed())
            return false;
    }

    {
        std::error_code ec;
        const auto existingStatus = std::filesystem::status(toFsPath(targetFile), ec);
        if (!ec && std::filesystem::is_regular_file(existingStatus))
        {
            std::filesystem::permissions(
                toFsPath(tempFile.getFile()), existingStatus.permissions(),
                std::filesystem::perm_options::replace, ec);
        }
    }

    if (!tempFile.overwriteTargetFileWithTemporary())
        return false;

    reportProgress(onProgress, 1.0);
    return true;
}

bool ProjectSerializer::loadFromFile(Project& project, const juce::File& file,
                                     const ProgressCallback& onProgress) {
    reportProgress(onProgress, 0.0);

    juce::var json;
    {
        juce::String jsonString;
        {
            juce::FileInputStream input(file);
            if (!input.openedOk())
                return false;

            const juce::int64 totalBytes = input.getTotalLength();
            if (totalBytes <= 0)
                return false;

            juce::MemoryBlock raw(static_cast<size_t>(totalBytes));
            juce::int64 bytesRead = 0;
            constexpr int kChunkBytes = 256 * 1024;
            while (bytesRead < totalBytes)
            {
                const int toRead = static_cast<int>(
                    std::min<juce::int64>(kChunkBytes, totalBytes - bytesRead));
                const int n = input.read(static_cast<char*>(raw.getData()) + bytesRead, toRead);
                if (n <= 0)
                    return false;
                bytesRead += n;
                reportProgress(onProgress,
                               0.15 * static_cast<double>(bytesRead) /
                                   static_cast<double>(totalBytes));
            }

            if (bytesRead != totalBytes)
                return false;

            juce::MemoryInputStream memInput(raw.getData(), static_cast<size_t>(bytesRead), false);
            jsonString = memInput.readEntireStreamAsString();
        }

        if (jsonString.isEmpty())
            return false;

        reportProgress(onProgress, 0.18);
        json = juce::JSON::parse(jsonString);
    }

    if (!json.isObject())
        return false;

    reportProgress(onProgress, 0.35);
    return fromJson(project, json, makeSubProgress(onProgress, 0.35, 1.0));
}

juce::var ProjectSerializer::toJson(const Project& project,
                                    bool includeAnalysisCache,
                                    bool includePitchData,
                                    const ProgressCallback& onProgress) {
    auto* obj = new juce::DynamicObject();

    // Metadata
    obj->setProperty("formatVersion", FORMAT_VERSION);
    obj->setProperty("name", project.getName());
    obj->setProperty("audioPath", project.getFilePath().getFullPathName());
    obj->setProperty("audioSha256", project.getAudioSha256());

    obj->setProperty("uiWidth", project.uiWidth);
    obj->setProperty("uiHeight", project.uiHeight);
    obj->setProperty("thumbnailVisible", project.thumbnailVisible);

    // Audio settings
    obj->setProperty("sampleRate", project.getAudioData().sampleRate);
    obj->setProperty("timelineOffsetSeconds",
                     project.getAudioData().timelineOffsetSeconds);
    juce::Array<juce::var> regionRanges;
    for (const auto &[start, end] :
         project.getAudioData().playbackRegionRanges) {
        juce::Array<juce::var> range;
        range.add(start);
        range.add(end);
        regionRanges.add(range);
    }
    obj->setProperty("playbackRegionRanges", regionRanges);

    // Breath note gains (a user edit), as [start, end, dB] runs of source
    // frames; the breath labels themselves are rebuilt on load.
    {
        juce::Array<juce::var> runs;
        const auto &gains = project.getAudioData().breathGainDb;
        for (size_t i = 0; i < gains.size();) {
            if (gains[i] == 0.0f) {
                ++i;
                continue;
            }
            size_t j = i + 1;
            while (j < gains.size() && gains[j] == gains[i])
                ++j;
            juce::Array<juce::var> run;
            run.add(static_cast<int>(i));
            run.add(static_cast<int>(j));
            run.add(static_cast<double>(gains[i]));
            runs.add(run);
            i = j;
        }
        if (!runs.isEmpty())
            obj->setProperty("breathGains", runs);
    }

    // Global parameters
    obj->setProperty("globalPitchOffset", project.getGlobalPitchOffset());
    obj->setProperty("formantShift", project.getFormantShift());
    obj->setProperty("volume", project.getVolume());
    obj->setProperty("pitchCenter", project.getPitchCenter());
    obj->setProperty("scaleMode", static_cast<int>(project.getScaleMode()));
    obj->setProperty("preferredScaleMode",
                     static_cast<int>(project.getRegionKeyMode()));
    obj->setProperty("scaleRootNote", project.getRegionKeyRoot());
    obj->setProperty("detectedKeyRoot", project.getDetectedScaleRootNote());
    obj->setProperty("detectedKeyMode", static_cast<int>(project.getDetectedScaleMode()));
    obj->setProperty("useProjectKey", project.getUseProjectKey());
    obj->setProperty("projectKeyRoot", project.getProjectKeyRoot());
    obj->setProperty("projectKeyMode", static_cast<int>(project.getProjectKeyMode()));
    obj->setProperty("projectKeyInitialized", project.getMacroParameters()->projectKeyInitialized);
    obj->setProperty("pitchReferenceHz", project.getPitchReferenceHz());
    obj->setProperty("snapToSemitones", project.getSnapToSemitonesFor(false));
    obj->setProperty("snapToSemitonesPolyphonic", project.getSnapToSemitonesFor(true));
    obj->setProperty("dragSnapMode",
                     static_cast<int>(project.getDragSnapMode()));
    obj->setProperty("doubleClickSnapMode",
                     static_cast<int>(project.getDoubleClickSnapMode()));
    if (const auto& reference = project.getMidiReference(); reference.guide)
        obj->setProperty("midiReference", writeMidiReference(reference));
    obj->setProperty("timelineDisplayMode",
                     static_cast<int>(project.getTimelineDisplayMode()));
    obj->setProperty("timelineBeatNumerator", project.getTimelineBeatNumerator());
    obj->setProperty("timelineBeatDenominator", project.getTimelineBeatDenominator());
    obj->setProperty("timelineTempoBpm", project.getTimelineTempoBpm());
    obj->setProperty("timelineBeatOriginSeconds", project.getTimelineBeatOriginSeconds());
    obj->setProperty("timelineGridDivision",
                     static_cast<int>(project.getTimelineGridDivision()));
    obj->setProperty("timelineDragSnap", project.getTimelineDragSnapFor(false));
    obj->setProperty("timelineDragSnapPolyphonic", project.getTimelineDragSnapFor(true));
    obj->setProperty("analysisMode", analysisModeToJson(project.getAnalysisMode()));
    if (auto polyphonicSection = polyphonicToJson(project); !polyphonicSection.isVoid())
        obj->setProperty("polyphonic", polyphonicSection);

    // Loop range
    const auto& loopRange = project.getLoopRange();
    auto* loopObj = new juce::DynamicObject();
    loopObj->setProperty("enabled", loopRange.enabled);
    loopObj->setProperty("start", loopRange.startSeconds);
    loopObj->setProperty("end", loopRange.endSeconds);
    obj->setProperty("loop", juce::var(loopObj));

    // Notes array
    juce::Array<juce::var> notesArray;
    for (const auto& note : project.getNotes()) {
        notesArray.add(noteToJson(note, includeAnalysisCache,
                                  includePitchData));
    }
    obj->setProperty("notes", notesArray);

    if (includePitchData)
        obj->setProperty("pitchData", pitchDataToJson(project.getAudioData()));
    reportProgress(onProgress, 0.05);
    if (includeAnalysisCache) {
        obj->setProperty("waveform",
                         audioBufferToJson(project.getAudioData().waveform,
                                           makeSubProgress(onProgress, 0.05, 0.35)));
        obj->setProperty("originalWaveform",
                         audioBufferToJson(project.getAudioData().originalWaveform,
                                           makeSubProgress(onProgress, 0.35, 0.65)));
        obj->setProperty("melSpectrogram",
                         melSpectrogramToJson(project.getAudioData().melSpectrogram,
                                              makeSubProgress(onProgress, 0.65, 0.95)));
    } else {
        reportProgress(onProgress, 0.95);
    }

    juce::Array<juce::var> segmentRanges;
    for (const auto& range : project.getAudioData().segmentChunkRanges) {
        juce::Array<juce::var> rangeArray;
        rangeArray.add(range.first);
        rangeArray.add(range.second);
        segmentRanges.add(rangeArray);
    }
    obj->setProperty("segmentChunkRanges", segmentRanges);

    if (includeAnalysisCache) {
        juce::Array<juce::var> debugChunks;
        for (const auto& chunk : project.getAudioData().segmentDebugChunks) {
            auto* chunkObj = new juce::DynamicObject();
            chunkObj->setProperty("chunkIndex", chunk.chunkIndex);
            chunkObj->setProperty("startFrame", chunk.startFrame);
            chunkObj->setProperty("endFrame", chunk.endFrame);
            chunkObj->setProperty("shortRestThreshold", chunk.shortRestThreshold);
            juce::Array<juce::var> events;
            for (const auto& event : chunk.events) {
                auto* eventObj = new juce::DynamicObject();
                eventObj->setProperty("startFrame", event.startFrame);
                eventObj->setProperty("endFrame", event.endFrame);
                eventObj->setProperty("attachedStartFrame", event.attachedStartFrame);
                eventObj->setProperty("midiNote", event.midiNote);
                eventObj->setProperty("isRest", event.isRest);
                eventObj->setProperty("durationSeconds", event.durationSeconds);
                eventObj->setProperty("durationFrames", event.durationFrames);
                events.add(juce::var(eventObj));
            }
            chunkObj->setProperty("events", events);
            debugChunks.add(juce::var(chunkObj));
        }
        obj->setProperty("segmentDebugChunks", debugChunks);
    }

    reportProgress(onProgress, 1.0);
    return juce::var(obj);
}

bool ProjectSerializer::fromJson(Project& project, const juce::var& json,
                                 const ProgressCallback& onProgress) {
    if (!json.isObject())
        return false;

    const int formatVersion =
        static_cast<int>(json.getProperty("formatVersion", 1));
    if (formatVersion < 1 || formatVersion > FORMAT_VERSION)
        return false;

    // Metadata
    project.setName(json.getProperty("name", "Untitled").toString());
    project.setFilePath(juce::File(json.getProperty("audioPath", "").toString()));
    project.setAudioSha256(json.getProperty("audioSha256", "").toString());

    project.uiWidth = juce::jlimit(0, 16384, static_cast<int>(json.getProperty("uiWidth", 0)));
    project.uiHeight = juce::jlimit(0, 16384, static_cast<int>(json.getProperty("uiHeight", 0)));
    project.thumbnailVisible = static_cast<bool>(json.getProperty("thumbnailVisible", false));

    // Audio settings
    auto& audioData = project.getAudioData();
    audioData.sampleRate = json.getProperty("sampleRate", 44100);
    audioData.timelineOffsetSeconds =
        static_cast<double>(json.getProperty("timelineOffsetSeconds", 0.0));
    audioData.playbackRegionRanges.clear();
    if (auto *ranges = json.getProperty("playbackRegionRanges", juce::var())
                           .getArray()) {
        for (const auto &rangeVar : *ranges) {
            if (auto *range = rangeVar.getArray(); range && range->size() >= 2)
                audioData.playbackRegionRanges.emplace_back(
                    static_cast<double>((*range)[0]),
                    static_cast<double>((*range)[1]));
        }
    }
    audioData.breathGainDb.clear();
    if (auto *runs = json.getProperty("breathGains", juce::var()).getArray()) {
        constexpr int kMaxFrames = 1 << 26;
        for (const auto &runVar : *runs) {
            auto *run = runVar.getArray();
            if (run == nullptr || run->size() < 3)
                continue;
            const int start = static_cast<int>((*run)[0]);
            const int end = static_cast<int>((*run)[1]);
            // The range a breath note's level can be dragged to.
            const auto db = juce::jlimit(
                -60.0f, 24.0f,
                static_cast<float>(static_cast<double>((*run)[2])));
            if (start < 0 || end <= start || end > kMaxFrames)
                continue;
            if (static_cast<int>(audioData.breathGainDb.size()) < end)
                audioData.breathGainDb.resize(static_cast<size_t>(end), 0.0f);
            std::fill(audioData.breathGainDb.begin() + start,
                      audioData.breathGainDb.begin() + end, db);
        }
    }

    // Load the stored region key before resolving inheritance.
    project.setUseProjectKey(false);
    // Global parameters
    project.setGlobalPitchOffset(static_cast<float>(json.getProperty("globalPitchOffset", 0.0)));
    project.setFormantShift(static_cast<float>(json.getProperty("formantShift", 0.0)));
    project.setVolume(static_cast<float>(json.getProperty("volume", 0.0)));
    project.setPitchCenter(static_cast<float>(json.getProperty("pitchCenter", 0.0)));
    {
        const int scaleModeValue = static_cast<int>(json.getProperty(
            "scaleMode", static_cast<int>(ScaleMode::Chromatic)));
        if (scaleModeValue >= static_cast<int>(ScaleMode::Chromatic) &&
            scaleModeValue <= static_cast<int>(ScaleMode::WholeTone))
            project.setScaleMode(static_cast<ScaleMode>(scaleModeValue));
        else
            project.setScaleMode(ScaleMode::Chromatic);
    }
    {
        const ScaleMode activeMode = project.getScaleMode();
        const ScaleMode preferredDefault =
            activeMode != ScaleMode::Chromatic ? activeMode : ScaleMode::Major;
        const int preferredModeValue = static_cast<int>(json.getProperty(
            "preferredScaleMode", static_cast<int>(preferredDefault)));
        if (preferredModeValue >= static_cast<int>(ScaleMode::Major) &&
            preferredModeValue <= static_cast<int>(ScaleMode::WholeTone))
            project.setPreferredScaleMode(
                static_cast<ScaleMode>(preferredModeValue));
    }
    project.setScaleRootNote(static_cast<int>(json.getProperty("scaleRootNote", 0)));
    project.setProjectKey(static_cast<int>(json.getProperty("projectKeyRoot", project.getRegionKeyRoot())),
        static_cast<ScaleMode>(static_cast<int>(json.getProperty("projectKeyMode", static_cast<int>(project.getRegionKeyMode())))));
    project.getMacroParameters()->projectKeyInitialized = static_cast<bool>(json.getProperty("projectKeyInitialized", true));
    const int detectedMode = static_cast<int>(json.getProperty("detectedKeyMode", static_cast<int>(project.getRegionKeyMode())));
    project.setDetectedKey(static_cast<int>(json.getProperty("detectedKeyRoot", project.getRegionKeyRoot())),
        detectedMode >= static_cast<int>(ScaleMode::Major) && detectedMode <= static_cast<int>(ScaleMode::WholeTone)
            ? static_cast<ScaleMode>(detectedMode) : ScaleMode::Major);
    project.setUseProjectKey(static_cast<bool>(json.getProperty("useProjectKey", true)));
    project.setPitchReferenceHz(static_cast<int>(json.getProperty("pitchReferenceHz", 440)));
    project.setSnapToSemitonesFor(false, static_cast<bool>(
        json.getProperty("snapToSemitones", false)));
    project.setSnapToSemitonesFor(true, static_cast<bool>(
        json.getProperty("snapToSemitonesPolyphonic", true)));
    {
        const int dragSnapModeValue = static_cast<int>(json.getProperty(
            "dragSnapMode", static_cast<int>(DragSnapMode::Chromatic)));
        if (dragSnapModeValue >= static_cast<int>(DragSnapMode::Chromatic) &&
            dragSnapModeValue <= static_cast<int>(DragSnapMode::Scale))
            project.setDragSnapMode(
                static_cast<DragSnapMode>(dragSnapModeValue));
        else
            project.setDragSnapMode(DragSnapMode::Chromatic);
    }
    {
        const int mode = static_cast<int>(json.getProperty("doubleClickSnapMode", 0));
        if (mode >= static_cast<int>(DoubleClickSnapMode::PitchCenter) &&
            mode <= static_cast<int>(DoubleClickSnapMode::MidiReference))
            project.setDoubleClickSnapMode(static_cast<DoubleClickSnapMode>(mode));
        else
            project.setDoubleClickSnapMode(DoubleClickSnapMode::PitchCenter);
    }
    project.setMidiReference(readMidiReference(json.getProperty("midiReference", {})));
    {
        const int modeValue = static_cast<int>(json.getProperty(
            "timelineDisplayMode", static_cast<int>(TimelineDisplayMode::Beats)));
        if (modeValue >= static_cast<int>(TimelineDisplayMode::Beats) &&
            modeValue <= static_cast<int>(TimelineDisplayMode::Time))
            project.setTimelineDisplayMode(static_cast<TimelineDisplayMode>(modeValue));
        else
            project.setTimelineDisplayMode(TimelineDisplayMode::Beats);
    }
    project.setTimelineBeatSignature(
        static_cast<int>(json.getProperty("timelineBeatNumerator", 4)),
        static_cast<int>(json.getProperty("timelineBeatDenominator", 4)));
    project.setTimelineTempoBpm(
        static_cast<double>(json.getProperty("timelineTempoBpm", 120.0)));
    project.setTimelineBeatOriginSeconds(
        static_cast<double>(json.getProperty("timelineBeatOriginSeconds", 0.0)));
    {
        const int gridValue = static_cast<int>(json.getProperty(
            "timelineGridDivision", static_cast<int>(TimelineGridDivision::Quarter)));
        switch (gridValue)
        {
            case static_cast<int>(TimelineGridDivision::Whole):
            case static_cast<int>(TimelineGridDivision::Half):
            case static_cast<int>(TimelineGridDivision::Quarter):
            case static_cast<int>(TimelineGridDivision::Eighth):
            case static_cast<int>(TimelineGridDivision::Sixteenth):
            case static_cast<int>(TimelineGridDivision::ThirtySecond):
                project.setTimelineGridDivision(static_cast<TimelineGridDivision>(gridValue));
                break;
            default:
                project.setTimelineGridDivision(TimelineGridDivision::Quarter);
                break;
        }
    }
    // "timelineSnapCycle" is the key written before the setting became Drag
    // Snap (it only snapped the cycle then); read it when the new one is absent.
    project.setTimelineDragSnapFor(false, static_cast<bool>(
        json.hasProperty("timelineDragSnap")
            ? json.getProperty("timelineDragSnap", false)
            : json.getProperty("timelineSnapCycle", false)));
    // Absent before Drag Snap was kept per mode: on, the polyphonic default.
    project.setTimelineDragSnapFor(true, static_cast<bool>(
        json.getProperty("timelineDragSnapPolyphonic", true)));
    // Absent in files written before the input-type classifier: vocal, unclassified.
    project.setAnalysisMode(analysisModeFromJson(json.getProperty("analysisMode", {})));
    // Format 6: a polyphonic take's notes and edits (absent before, and for vocal takes).
    polyphonicFromJson(project, json.getProperty("polyphonic", {}));

    // Loop range
    auto loopVar = json.getProperty("loop", juce::var());
    if (loopVar.isObject()) {
        const double loopStart = loopVar.getProperty("start", 0.0);
        const double loopEnd = loopVar.getProperty("end", 0.0);
        project.setLoopRange(loopStart, loopEnd);
        project.setLoopEnabled(loopVar.getProperty("enabled", false));
    }

    // Notes
    project.clearNotes();
    auto notesVar = json.getProperty("notes", juce::var());
    if (notesVar.isArray()) {
        for (int i = 0; i < notesVar.size(); ++i) {
            Note note;
            if (noteFromJson(note, notesVar[i], project.getPitchCenter())) {
                project.addNote(std::move(note));
            }
        }
    }

    // Pitch data
    auto pitchDataVar = json.getProperty("pitchData", juce::var());
    if (pitchDataVar.isObject()) {
        pitchDataFromJson(audioData, pitchDataVar);
        // Breath/sibilance labels follow the voicing just replaced.
        audioData.breathSibilance.clear();
    }
    reportProgress(onProgress, 0.08);
    audioBufferFromJson(audioData.waveform,
                        json.getProperty("waveform", juce::var()),
                        makeSubProgress(onProgress, 0.08, 0.40));
    audioBufferFromJson(audioData.originalWaveform,
                        json.getProperty("originalWaveform", juce::var()),
                        makeSubProgress(onProgress, 0.40, 0.72));
    melSpectrogramFromJson(audioData.melSpectrogram,
                           json.getProperty("melSpectrogram", juce::var()),
                           makeSubProgress(onProgress, 0.72, 0.96));
    audioData.segmentChunkRanges.clear();
    if (auto *ranges = json.getProperty("segmentChunkRanges", juce::var())
                           .getArray()) {
        for (const auto& rangeVar : *ranges) {
            if (auto *range = rangeVar.getArray(); range && range->size() >= 2)
                audioData.segmentChunkRanges.emplace_back(
                    static_cast<int>((*range)[0]),
                    static_cast<int>((*range)[1]));
        }
    }
    audioData.segmentDebugChunks.clear();
    if (auto *chunks = json.getProperty("segmentDebugChunks", juce::var())
                           .getArray()) {
        for (const auto& chunkVar : *chunks) {
            if (!chunkVar.isObject())
                continue;
            AudioData::SegmentDebugChunk chunk;
            chunk.chunkIndex = static_cast<int>(chunkVar.getProperty("chunkIndex", 0));
            chunk.startFrame = static_cast<int>(chunkVar.getProperty("startFrame", 0));
            chunk.endFrame = static_cast<int>(chunkVar.getProperty("endFrame", 0));
            chunk.shortRestThreshold =
                static_cast<int>(chunkVar.getProperty("shortRestThreshold", 0));
            if (auto *events = chunkVar.getProperty("events", juce::var())
                                   .getArray()) {
                for (const auto& eventVar : *events) {
                    if (!eventVar.isObject())
                        continue;
                    AudioData::SegmentDebugEvent event;
                    event.startFrame = static_cast<int>(eventVar.getProperty("startFrame", 0));
                    event.endFrame = static_cast<int>(eventVar.getProperty("endFrame", 0));
                    event.attachedStartFrame =
                        static_cast<int>(eventVar.getProperty("attachedStartFrame", 0));
                    event.midiNote =
                        static_cast<float>(eventVar.getProperty("midiNote", 0.0));
                    event.isRest =
                        static_cast<bool>(eventVar.getProperty("isRest", false));
                    event.durationSeconds =
                        static_cast<float>(eventVar.getProperty("durationSeconds", 0.0));
                    event.durationFrames =
                        static_cast<int>(eventVar.getProperty("durationFrames", 0));
                    chunk.events.push_back(event);
                }
            }
            audioData.segmentDebugChunks.push_back(std::move(chunk));
        }
    }

    if (audioData.originalWaveform.getNumSamples() > 0)
        for (auto& note : project.getNotes())
            NoteAmplitude::update(note, audioData);

    // Rebuild curves if needed
    if (!audioData.f0.empty() && (audioData.basePitch.empty() || audioData.deltaPitch.empty())) {
        PitchCurveProcessor::rebuildCurvesFromSource(project, audioData.f0);
    }

    // Ensure every note has originalDeltaPitch populated.
    // The serializer may not have persisted it (older format), or
    // rebuildCurvesFromSource was skipped because basePitch/deltaPitch
    // were already loaded from the file.  Extract from global deltaPitch
    // so that rebuildBaseFromNotes() can resample correctly instead of
    // producing zero delta.
    {
        const int totalFrames = static_cast<int>(audioData.deltaPitch.size());
        for (auto& note : project.getNotes())
        {
            if (note.isRest() || note.hasOriginalDeltaPitch())
                continue;

            const int startFrame = note.getStartFrame();
            const int endFrame = note.getEndFrame();
            const int numFrames = endFrame - startFrame;
            if (numFrames <= 0)
                continue;

            std::vector<float> origDelta(static_cast<size_t>(numFrames));
            for (int i = 0; i < numFrames; ++i)
            {
                const int globalIdx = startFrame + i;
                if (globalIdx >= 0 && globalIdx < totalFrames)
                    origDelta[static_cast<size_t>(i)] = audioData.deltaPitch[static_cast<size_t>(globalIdx)];
            }
            note.setOriginalDeltaPitch(std::move(origDelta));
        }
    }

    // Not stored: rebuilt from the pristine audio when the JSON carried it.
    // A binary archive reads its buffers after this and relabels then.
    breathsibilance::ensure(audioData);

    project.setModified(false);
    reportProgress(onProgress, 1.0);
    return true;
}

bool ProjectSerializer::toBinaryArchive(const Project& project,
                                        juce::MemoryBlock& destData,
                                        BinaryArchiveMode mode)
{
    destData.setSize(0);
    juce::MemoryOutputStream out(destData, false);
    return toBinaryArchive(project, out, mode);
}

bool ProjectSerializer::toBinaryArchive(const Project& project,
                                        juce::OutputStream& out,
                                        BinaryArchiveMode mode)
{
    const auto metadataJson =
        juce::JSON::toString(toJson(project, false, false), false);
    const auto& audioData = project.getAudioData();
    const bool includeSourceDerivedData =
        mode == BinaryArchiveMode::selfContained;
    // A polyphonic take keeps its stereo image: its channels stand for the
    // original and its render for the rendered waveform (both mono mixes are
    // made again on load, PitchNetAudioProcessor::preparePolyphonicCaptureProject).
    const juce::AudioBuffer<float>* originalForArchive = &audioData.originalWaveform;
    const juce::AudioBuffer<float>* renderedForArchive = &audioData.waveform;
    const auto polyphonicTake = project.getPolyphonicTake();
    const auto polyphonicPlayback = project.getPolyphonicPlayback();
    if (polyphonicTake != nullptr && polyphonicTake->hasAnalysis() &&
        polyphonicTake->source.getNumChannels() > 1 &&
        polyphonicTake->source.getNumSamples() > 0)
    {
        originalForArchive = &polyphonicTake->source;
        if (polyphonicPlayback != nullptr && polyphonicPlayback->getNumSamples() > 0)
            renderedForArchive = polyphonicPlayback.get();
    }
    // The mel spectrogram is a pure function of originalWaveform, so v10+
    // archives omit it (~8MB for a 3 minute take) and rebuild it on load.
    const int archiveFlags =
        includeSourceDerivedData
            ? kProjectArchiveHasOriginalWaveform |
                  kProjectArchiveHasRenderedWaveform
            : 0;

    if (!out.writeInt(static_cast<int>(kProjectArchiveMagic)) ||
        !out.writeInt(kProjectArchiveVersion) ||
        !out.writeInt(archiveFlags) ||
        !writeString(out, metadataJson) ||
        (includeSourceDerivedData &&
         !writeAudioBuffer(out, *renderedForArchive)) ||
        (includeSourceDerivedData &&
         !writeAudioBuffer(out, *originalForArchive)) ||
        !writeFloatVector(out, audioData.f0) ||
        !writeFloatVector(out, audioData.rawF0) ||
        !writeFloatVector(out, audioData.cleanedF0) ||
        !writeFloatVector(out, audioData.denseF0) ||
        !writeFloatVector(out, audioData.baseF0) ||
        !writeFloatVector(out, audioData.basePitch) ||
        !writeFloatVector(out, audioData.deltaPitch) ||
        !writeBoolVector(out, audioData.voicedMask) ||
        !writeBoolVector(out, audioData.vadMask))
        return false;

    if (!out.writeInt64(
            static_cast<juce::int64>(audioData.segmentDebugChunks.size())))
        return false;
    for (const auto& chunk : audioData.segmentDebugChunks) {
        if (!out.writeInt(chunk.chunkIndex) ||
            !out.writeInt(chunk.startFrame) ||
            !out.writeInt(chunk.endFrame) ||
            !out.writeInt(chunk.shortRestThreshold) ||
            !out.writeInt64(static_cast<juce::int64>(chunk.events.size())))
            return false;

        for (const auto& event : chunk.events) {
            if (!out.writeInt(event.startFrame) ||
                !out.writeInt(event.endFrame) ||
                !out.writeInt(event.attachedStartFrame) ||
                !out.writeFloat(event.midiNote) ||
                !out.writeBool(event.isRest) ||
                !out.writeFloat(event.durationSeconds) ||
                !out.writeInt(event.durationFrames))
                return false;
        }
    }

    const auto& notes = project.getNotes();
    if (!out.writeInt64(static_cast<juce::int64>(notes.size())))
        return false;
    for (const auto& note : notes) {
        if (!writeFloatVector(out, note.getOriginalDeltaPitch()) ||
            !writeFloatVector(out, note.getDeltaPitch()) ||
            !writeFloatVector(out, note.getBakedDeltaPitch()) ||
            !writeFloatVector(out, note.getF0Values()))
            return false;
    }

    return true;
}

bool ProjectSerializer::fromBinaryArchive(Project& project, const void* data,
                                          size_t sizeInBytes)
{
    if (!data || sizeInBytes < 8)
        return false;

    juce::MemoryInputStream in(data, sizeInBytes, false);
    if (static_cast<std::uint32_t>(in.readInt()) != kProjectArchiveMagic)
        return false;
    const int archiveVersion = in.readInt();
    if (archiveVersion < 1 || archiveVersion > kProjectArchiveVersion)
        return false;

    const int archiveFlags =
        archiveVersion >= 4 ? in.readInt() : kProjectArchiveHasOriginalWaveform;
    const bool hasOriginalWaveform =
        (archiveFlags & kProjectArchiveHasOriginalWaveform) != 0;
    // Versions before 7 always stored the rendered project waveform.
    const bool hasRenderedWaveform =
        archiveVersion < 7 ||
        (archiveFlags & kProjectArchiveHasRenderedWaveform) != 0;
    // Versions before 6 always stored the global mel spectrogram, including
    // host-backed archives that omitted only originalWaveform.
    const bool hasMelSpectrogram =
        archiveVersion < 6 ||
        (archiveFlags & kProjectArchiveHasMelSpectrogram) != 0;

    const auto metadataJson = readString(in);
    auto metadata = juce::JSON::parse(metadataJson);
    if (!metadata.isObject() || !fromJson(project, metadata))
        return false;

    auto& audioData = project.getAudioData();
    if (hasRenderedWaveform) {
        if (!readAudioBuffer(in, audioData.waveform))
            return false;
    } else {
        audioData.waveform.setSize(0, 0);
    }
    if (hasOriginalWaveform) {
        if (!readAudioBuffer(in, audioData.originalWaveform))
            return false;
    } else {
        audioData.originalWaveform.setSize(0, 0);
    }
    // A polyphonic take saved with its channels and render (toBinaryArchive):
    // they go with its saved notes, and the project keeps their mono mixes.
    if (const auto pending = project.getPendingPolyphonicRestore();
        pending != nullptr && (audioData.originalWaveform.getNumChannels() > 1 ||
                               audioData.waveform.getNumChannels() > 1))
    {
        const auto toMono = [](juce::AudioBuffer<float>& buffer) {
            juce::AudioBuffer<float> mono(1, buffer.getNumSamples());
            mono.clear();
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                mono.addFrom(0, 0, buffer, ch, 0, buffer.getNumSamples(),
                             1.0f / static_cast<float>(buffer.getNumChannels()));
            return mono;
        };
        auto withAudio = std::make_shared<PolyphonicRestore>(*pending);
        if (audioData.originalWaveform.getNumChannels() > 1)
        {
            withAudio->channels =
                std::make_shared<const juce::AudioBuffer<float>>(audioData.originalWaveform);
            audioData.originalWaveform = toMono(audioData.originalWaveform);
        }
        if (audioData.waveform.getNumChannels() > 1)
        {
            withAudio->playback =
                std::make_shared<const juce::AudioBuffer<float>>(audioData.waveform);
            audioData.waveform = toMono(audioData.waveform);
        }
        project.setPendingPolyphonicRestore(std::move(withAudio));
    }
    if (!readFloatVector(in, audioData.f0))
        return false;

    if (archiveVersion >= 3) {
        if (!readFloatVector(in, audioData.rawF0) ||
            !readFloatVector(in, audioData.cleanedF0) ||
            !readFloatVector(in, audioData.denseF0))
            return false;
    }

    if (!readFloatVector(in, audioData.baseF0) ||
        !readFloatVector(in, audioData.basePitch) ||
        !readFloatVector(in, audioData.deltaPitch) ||
        !readBoolVector(in, audioData.voicedMask) ||
        !readBoolVector(in, audioData.vadMask))
        return false;
    audioData.breathSibilance.clear(); // relabelled from this voicing below
    if (hasMelSpectrogram) {
        if (!readMel(in, audioData.melSpectrogram))
            return false;
    } else {
        audioData.melSpectrogram.clear();
    }

    const auto debugChunkCount = in.readInt64();
    if (debugChunkCount < 0 ||
        debugChunkCount > std::numeric_limits<int>::max())
        return false;
    audioData.segmentDebugChunks.clear();
    audioData.segmentDebugChunks.reserve(static_cast<size_t>(debugChunkCount));
    for (juce::int64 i = 0; i < debugChunkCount; ++i) {
        AudioData::SegmentDebugChunk chunk;
        chunk.chunkIndex = in.readInt();
        chunk.startFrame = in.readInt();
        chunk.endFrame = in.readInt();
        chunk.shortRestThreshold = in.readInt();

        const auto eventCount = in.readInt64();
        if (eventCount < 0 || eventCount > std::numeric_limits<int>::max())
            return false;
        chunk.events.reserve(static_cast<size_t>(eventCount));
        for (juce::int64 eventIndex = 0; eventIndex < eventCount;
             ++eventIndex) {
            AudioData::SegmentDebugEvent event;
            event.startFrame = in.readInt();
            event.endFrame = in.readInt();
            event.attachedStartFrame = in.readInt();
            event.midiNote = in.readFloat();
            event.isRest = in.readBool();
            event.durationSeconds = in.readFloat();
            event.durationFrames = in.readInt();
            chunk.events.push_back(event);
        }
        audioData.segmentDebugChunks.push_back(std::move(chunk));
    }

    const auto noteCount = in.readInt64();
    if (noteCount < 0 || noteCount > std::numeric_limits<int>::max() ||
        static_cast<size_t>(noteCount) != project.getNotes().size())
        return false;

    for (auto& note : project.getNotes()) {
        std::vector<float> originalDelta;
        std::vector<float> delta;
        std::vector<float> bakedDelta;
        std::vector<float> f0Values;

        if (!readFloatVector(in, originalDelta) ||
            !readFloatVector(in, delta))
            return false;
        if (archiveVersion >= 9 && !readFloatVector(in, bakedDelta))
            return false;
        if (!readFloatVector(in, f0Values))
            return false;

        // Version 1 stored two redundant per-note waveform caches. Consume
        // them for backward compatibility; version 2 derives both views from
        // the project-level waveform buffers.
        if (archiveVersion == 1) {
            std::vector<float> obsoleteClipWaveform;
            std::vector<float> obsoleteSrcClipWaveform;
            if (!readFloatVector(in, obsoleteClipWaveform) ||
                !readFloatVector(in, obsoleteSrcClipWaveform))
                return false;
        }

        // Versions through 7 stored a full per-note synthesized waveform.
        // Consume it for compatibility, retain only the semantic fact that
        // the note contributed rendered audio, and let the project-level or
        // processed-region composite remain authoritative.
        bool hadLegacySynthWaveform = false;
        if (archiveVersion <= 7) {
            in.readInt(); // obsolete synth preroll
            std::vector<float> obsoleteSynthWaveform;
            if (!readFloatVector(in, obsoleteSynthWaveform))
                return false;
            hadLegacySynthWaveform = !obsoleteSynthWaveform.empty();
        }

        // Versions 1-4 stored a redundant per-note copy of mel frames.
        // Source frame ranges identify the same data in the project-level mel
        // spectrogram, so consume the legacy field without retaining it.
        if (archiveVersion <= 4) {
            std::vector<std::vector<float>> obsoleteClipMel;
            if (!readMel(in, obsoleteClipMel))
                return false;
        }

        if (!originalDelta.empty())
            note.setOriginalDeltaPitch(std::move(originalDelta));
        if (!delta.empty())
            note.setDeltaPitch(std::move(delta));
        if (!bakedDelta.empty())
            note.setBakedDeltaPitch(std::move(bakedDelta));
        if (!f0Values.empty())
            note.setF0Values(std::move(f0Values));
        if (hadLegacySynthWaveform) {
            note.setRenderedEdit(true);
            note.setSynthDirty(false);
        }
    }

    if (audioData.baseF0.empty())
        audioData.baseF0 = audioData.f0;
    if (audioData.rawF0.empty()) {
        audioData.rawF0 = audioData.f0;
        if (audioData.voicedMask.size() == audioData.rawF0.size()) {
            for (size_t i = 0; i < audioData.rawF0.size(); ++i)
                if (!audioData.voicedMask[i])
                    audioData.rawF0[i] = 0.0f;
        }
    }
    if (audioData.cleanedF0.empty())
        audioData.cleanedF0 = audioData.rawF0;
    if (audioData.denseF0.empty())
        audioData.denseF0 = audioData.f0;

    // v10+ archives omit the mel spectrogram, which is a deterministic
    // function of the pristine source waveform. Rebuild it with exactly the
    // parameters EditorController analysed with. Host-backed ARA archives
    // carry no originalWaveform and are hydrated from the host instead.
    if (audioData.melSpectrogram.empty() &&
        audioData.originalWaveform.getNumChannels() > 0 &&
        audioData.originalWaveform.getNumSamples() > 0) {
        const int melSampleRate =
            audioData.sampleRate > 0 ? audioData.sampleRate : 44100;
        MelSpectrogram melComputer(melSampleRate, N_FFT, HOP_SIZE, NUM_MELS,
                                   FMIN, FMAX);
        audioData.melSpectrogram = melComputer.compute(
            audioData.originalWaveform.getReadPointer(0),
            audioData.originalWaveform.getNumSamples());

        // MainComponent's repadMel() zero-fills the frames ahead of the
        // timeline offset rather than computing them over the silent padding.
        // Match that, or the synthesizer sees different leading frames after a
        // save than it did before one.
        const int offsetFrames = juce::jlimit(
            0, static_cast<int>(audioData.melSpectrogram.size()),
            static_cast<int>(std::llround(audioData.timelineOffsetSeconds *
                                          melSampleRate /
                                          static_cast<double>(HOP_SIZE))));
        for (int i = 0; i < offsetFrames; ++i)
            std::fill(audioData.melSpectrogram[static_cast<size_t>(i)].begin(),
                      audioData.melSpectrogram[static_cast<size_t>(i)].end(),
                      0.0f);
    }

    // Breath/sibilance labels are derived from the same pristine source and
    // are not stored in the archive either. Host-backed archives get them
    // when ARA hydrates the source.
    breathsibilance::ensure(audioData);

    project.setModified(false);
    return true;
}

juce::var ProjectSerializer::noteToJson(const Note& note,
                                        bool includeAnalysisCache,
                                        bool includePitchData) {
    auto* obj = new juce::DynamicObject();

    obj->setProperty("id", note.getId());
    obj->setProperty("startFrame", note.getStartFrame());
    obj->setProperty("endFrame", note.getEndFrame());
    obj->setProperty("srcStartFrame", note.getSrcStartFrame());
    obj->setProperty("srcEndFrame", note.getSrcEndFrame());
    obj->setProperty("midiNote", note.getMidiNote());
    obj->setProperty("lastNonMacroMidiNote", note.getLastNonMacroMidiNote());
    obj->setProperty("macroPitchCenter", note.getMacroPitchCenter());
    obj->setProperty("originalMidiNote", note.getOriginalMidiNote());
    obj->setProperty("pitchOffset", note.getPitchOffset());
    obj->setProperty("volumeDb", note.getVolumeDb());
    if (note.getSibilantBalance() != 0.0f)
        obj->setProperty("sibilantBalance", note.getSibilantBalance());
    obj->setProperty("sourceAmplitude", note.getSourceAmplitude());
    obj->setProperty("formantShift", note.getFormantShift());
    obj->setProperty("rest", note.isRest());

    // Lyric/Phoneme
    if (note.hasLyric())
        obj->setProperty("lyric", note.getLyric());
    if (note.hasPhoneme())
        obj->setProperty("phoneme", note.getPhoneme());
    if (note.hasRenderedEdit())
        obj->setProperty("renderedEdit", true);
    // Saved between an edit and its render: the stored audio does not have the
    // edit yet, so it is rendered once the project is loaded again.
    if (note.isSynthDirty() && !note.isRest() &&
        (note.hasRenderedEdit() || !note.isNeutralForOriginalWaveform()))
        obj->setProperty("pendingRender", true);

    // Pitch tool transformation parameters (non-destructive)
    obj->setProperty("tiltLeft", note.getTiltLeft());
    obj->setProperty("tiltRight", note.getTiltRight());
    obj->setProperty("vibrato", note.getVibrato());
    obj->setProperty("pitchDrift", note.getPitchDrift());
    obj->setProperty("smoothLeftFrames", note.getSmoothLeftFrames());
    obj->setProperty("smoothRightFrames", note.getSmoothRightFrames());

    // Per-note original delta pitch (pristine curve from analysis)
    if (includePitchData && note.hasOriginalDeltaPitch())
        obj->setProperty("originalDeltaPitch", floatArrayToString(note.getOriginalDeltaPitch(), 4));
    if (includePitchData && note.hasBakedDeltaPitch())
        obj->setProperty("bakedDeltaPitch", floatArrayToString(note.getBakedDeltaPitch(), 4));

    if (includeAnalysisCache) {
        if (note.hasDeltaPitch())
            obj->setProperty("deltaPitch", floatArrayToString(note.getDeltaPitch(), 4));
        if (!note.getF0Values().empty())
            obj->setProperty("f0Values", floatArrayToString(note.getF0Values(), 2));
    }

    // Per-note delta scale/offset
    if (std::abs(note.getDeltaScale() - 1.0f) > 0.0001f)
        obj->setProperty("deltaScale", note.getDeltaScale());
    if (std::abs(note.getDeltaOffset()) > 0.0001f)
        obj->setProperty("deltaOffset", note.getDeltaOffset());

    return juce::var(obj);
}

bool ProjectSerializer::noteFromJson(Note& note, const juce::var& json,
                                     float legacyPitchCenter) {
    if (!json.isObject())
        return false;
    const bool hadPitchCorrection = legacyPitchCenter > 0.0001f;

    // Projects saved before notes had ids: the note keeps its new one.
    note.setId(static_cast<juce::int64>(json.getProperty("id", 0)));
    const int startFrame = json.getProperty("startFrame", 0);
    const int endFrame = json.getProperty("endFrame", 0);
    note.setStartFrame(startFrame);
    note.setEndFrame(endFrame);
    // Backward compat: if srcStartFrame/srcEndFrame not in file, default to startFrame/endFrame
    note.setSrcStartFrame(static_cast<int>(json.getProperty("srcStartFrame", startFrame)));
    note.setSrcEndFrame(static_cast<int>(json.getProperty("srcEndFrame", endFrame)));
    const float midiNote =
        static_cast<float>(json.getProperty("midiNote", 60.0));
    note.setMidiNote(midiNote);
    const float originalMidiNote = static_cast<float>(
        json.getProperty("originalMidiNote", midiNote));
    note.setOriginalMidiNote(originalMidiNote);
    // Projects written before lastNonMacroMidiNote existed used the analyzed
    // pitch as the macro source after any correction had been applied.
    const float legacySourceMidi = hadPitchCorrection ? originalMidiNote : midiNote;
    note.setLastNonMacroMidiNote(static_cast<float>(
        json.getProperty("lastNonMacroMidiNote", legacySourceMidi)));
    // Older projects kept only the project-wide strength, which the popup
    // used to show for every note; keep presenting that value.
    note.setMacroPitchCenter(static_cast<float>(
        json.getProperty("macroPitchCenter", legacyPitchCenter)));
    note.setPitchOffset(static_cast<float>(json.getProperty("pitchOffset", 0.0)));
    note.setVolumeDb(static_cast<float>(json.getProperty("volumeDb", 0.0)));
    note.setSibilantBalance(
        static_cast<float>(json.getProperty("sibilantBalance", 0.0)));
    note.setSourceAmplitude(static_cast<float>(json.getProperty("sourceAmplitude", 0.0)));
    note.setFormantShift(static_cast<float>(json.getProperty("formantShift", 0.0)));
    note.setRest(json.getProperty("rest", false));

    // Lyric/Phoneme
    auto lyric = json.getProperty("lyric", juce::var());
    if (!lyric.isVoid())
        note.setLyric(lyric.toString());

    auto phoneme = json.getProperty("phoneme", juce::var());
    if (!phoneme.isVoid())
        note.setPhoneme(phoneme.toString());

    // Pitch tool transformation parameters (with defaults for backwards compatibility)
    note.setTiltLeft(static_cast<float>(json.getProperty("tiltLeft", 0.0)));
    note.setTiltRight(static_cast<float>(json.getProperty("tiltRight", 0.0)));
    note.setVibrato(static_cast<float>(json.getProperty("vibrato", 1.0)));
    note.setPitchDrift(static_cast<float>(json.getProperty("pitchDrift", 1.0)));
    note.setSmoothLeftFrames(json.getProperty("smoothLeftFrames", 0));
    note.setSmoothRightFrames(json.getProperty("smoothRightFrames", 0));

    // Per-note original delta pitch (pristine curve from analysis)
    auto origDeltaStr = json.getProperty("originalDeltaPitch", juce::var());
    if (!origDeltaStr.isVoid() && origDeltaStr.toString().isNotEmpty())
        note.setOriginalDeltaPitch(stringToFloatArray(origDeltaStr.toString()));

    auto bakedDeltaStr = json.getProperty("bakedDeltaPitch", juce::var());
    if (!bakedDeltaStr.isVoid() && bakedDeltaStr.toString().isNotEmpty())
        note.setBakedDeltaPitch(stringToFloatArray(bakedDeltaStr.toString()));

    auto deltaStr = json.getProperty("deltaPitch", juce::var());
    if (!deltaStr.isVoid() && deltaStr.toString().isNotEmpty())
        note.setDeltaPitch(stringToFloatArray(deltaStr.toString()));
    auto f0ValuesStr = json.getProperty("f0Values", juce::var());
    if (!f0ValuesStr.isVoid() && f0ValuesStr.toString().isNotEmpty())
        note.setF0Values(stringToFloatArray(f0ValuesStr.toString()));
    const auto legacySynthWaveform =
        json.getProperty("synthWaveform", juce::var());
    const bool hasRenderedEdit =
        static_cast<bool>(json.getProperty("renderedEdit", false)) ||
        (!legacySynthWaveform.isVoid() &&
         legacySynthWaveform.toString().isNotEmpty());
    note.setRenderedEdit(hasRenderedEdit);
    if (hasRenderedEdit)
        note.setSynthDirty(false);
    // Per-note delta scale/offset
    note.setDeltaScale(static_cast<float>(json.getProperty("deltaScale", 1.0)));
    note.setDeltaOffset(static_cast<float>(json.getProperty("deltaOffset", 0.0)));
    if (static_cast<bool>(json.getProperty("pendingRender", false))) {
        note.markDirty();
        note.markSynthDirty();
    }

    return true;
}

namespace
{
// 1: the notes. 2: each note's level per frame after its pitch curve, so an
// opened take is drawn before its masks are rebuilt.
constexpr int kPolyphonicNotesVersion = 2;

juce::String polyphonicDetectorId(polyphonic::DetectionMode mode)
{
    return mode == polyphonic::DetectionMode::NeuralGuided ? "guided" : "harmonic";
}
} // namespace

juce::var ProjectSerializer::polyphonicToJson(const Project& project) {
    const auto take = project.getPolyphonicTake();
    const auto pending = project.getPendingPolyphonicRestore();
    const polyphonic::Params* params = nullptr;
    const std::vector<polyphonic::Note>* notes = nullptr;
    std::vector<std::vector<float>> levels;
    if (take && take->hasAnalysis()) {
        params = &take->analysis->params;
        notes = &take->analysis->notes;
        levels = noteLevels(*take);
    } else if (pending) {
        params = &pending->params;
        notes = &pending->notes;
        levels = pending->levels;
    } else {
        return {};
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty("sampleRate", params->sampleRate);
    obj->setProperty("fftSize", params->fftSize);
    obj->setProperty("hop", params->hop);
    obj->setProperty("detector", polyphonicDetectorId(params->detectionMode));
    // The note assignment slider's ball (older projects: the detector's own).
    obj->setProperty("activationThreshold", params->activationThresholdFor(params->detectionMode));

    // Notes as a little-endian binary block: exact pitch curves, so the masks
    // rebuilt from them on load are the ones the take was edited with.
    juce::MemoryOutputStream out;
    out.writeInt(kPolyphonicNotesVersion);
    out.writeInt(static_cast<int>(notes->size()));
    for (size_t i = 0; i < notes->size(); ++i) {
        const auto& n = (*notes)[i];
        out.writeInt(n.id);
        out.writeInt(n.startFrame);
        out.writeInt(n.endFrame);
        out.writeInt(n.parent);
        out.writeBool(n.active);
        out.writeFloat(n.inharmonicity);
        out.writeFloat(n.probability);
        out.writeDouble(n.energy);
        out.writeInt(static_cast<int>(n.f0.size()));
        for (float v : n.f0)
            out.writeFloat(v);
        const auto& level = i < levels.size() ? levels[i] : std::vector<float>{};
        out.writeInt(static_cast<int>(level.size()));
        for (float v : level)
            out.writeFloat(v);
    }
    obj->setProperty("notes", out.getMemoryBlock().toBase64Encoding());

    juce::Array<juce::var> edits;
    for (const auto& [index, e] : project.getPolyphonicEdits()) {
        auto* eo = new juce::DynamicObject();
        eo->setProperty("note", index);
        if (e.isCopy()) eo->setProperty("copyOf", e.copyOf); // a pasted note (its key is below zero)
        if (e.semitones != 0.0f) eo->setProperty("semitones", e.semitones);
        if (e.gainDb != 0.0f) eo->setProperty("gainDb", e.gainDb);
        if (e.mute) eo->setProperty("mute", true);
        if (e.timeOffsetSeconds != 0.0) eo->setProperty("timeOffset", e.timeOffsetSeconds);
        if (e.stretch != 1.0f) eo->setProperty("stretch", e.stretch);
        if (!e.takeBackground) eo->setProperty("takeBackground", false);
        if (e.preserveFormants) eo->setProperty("preserveFormants", true);
        if (!e.pitchCurve.empty()) {
            juce::Array<juce::var> curve;
            for (float v : e.pitchCurve)
                curve.add(v);
            eo->setProperty("pitchCurve", curve);
        }
        edits.add(juce::var(eo));
    }
    obj->setProperty("edits", edits);

    // The chord track's segmentation, when the user set one.
    if (const auto& boundaries = project.getChordBoundaries(); !boundaries.empty()) {
        juce::Array<juce::var> list;
        for (double b : boundaries)
            list.add(b);
        obj->setProperty("chordBoundaries", list);
    }
    return juce::var(obj);
}

void ProjectSerializer::polyphonicFromJson(Project& project, const juce::var& json) {
    project.setPendingPolyphonicRestore(nullptr);
    project.setPolyphonicEdits({});
    project.setChordBoundaries({});
    if (!json.isObject())
        return;

    auto restore = std::make_shared<PolyphonicRestore>();
    const double rate = static_cast<double>(json.getProperty("sampleRate", 44100.0));
    if (rate <= 0.0)
        return;
    restore->params = polyphonic::Params::forSampleRate(rate);
    restore->params.fftSize = static_cast<int>(json.getProperty("fftSize", restore->params.fftSize));
    restore->params.hop = static_cast<int>(json.getProperty("hop", restore->params.hop));
    restore->params.detectionMode = json.getProperty("detector", "harmonic").toString() == "guided"
                                        ? polyphonic::DetectionMode::NeuralGuided
                                        : polyphonic::DetectionMode::Harmonic;
    if (restore->params.fftSize <= 0 || restore->params.hop <= 0)
        return;
    if (json.hasProperty("activationThreshold"))
    {
        const float threshold = static_cast<float>(
            juce::jlimit(0.0, 1.0, static_cast<double>(json.getProperty("activationThreshold", 0.5))));
        (restore->params.detectionMode == polyphonic::DetectionMode::NeuralGuided
             ? restore->params.guidedActivationThreshold
             : restore->params.activationThreshold) = threshold;
    }

    juce::MemoryBlock block;
    if (!block.fromBase64Encoding(json.getProperty("notes", "").toString()))
        return;
    juce::MemoryInputStream in(block, false);
    const int version = in.readInt();
    if (version < 1 || version > kPolyphonicNotesVersion)
        return;
    const int count = in.readInt();
    if (count < 0 || count > 1000000)
        return;
    restore->notes.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        polyphonic::Note n;
        n.id = in.readInt();
        n.startFrame = in.readInt();
        n.endFrame = in.readInt();
        n.parent = in.readInt();
        n.active = in.readBool();
        n.inharmonicity = in.readFloat();
        n.probability = in.readFloat();
        n.energy = in.readDouble();
        const int frames = in.readInt();
        if (frames < 0 || in.getNumBytesRemaining() < static_cast<juce::int64>(frames) * 4)
            return; // truncated: open without the take
        n.f0.resize(static_cast<size_t>(frames));
        for (auto& v : n.f0)
            v = in.readFloat();
        std::vector<float> level;
        if (version >= 2) {
            const int levelFrames = in.readInt();
            if (levelFrames < 0 || in.getNumBytesRemaining() < static_cast<juce::int64>(levelFrames) * 4)
                return;
            level.resize(static_cast<size_t>(levelFrames));
            for (auto& v : level)
                v = in.readFloat();
        }
        restore->notes.push_back(std::move(n));
        restore->levels.push_back(std::move(level));
    }

    Project::PolyphonicEdits edits;
    const auto editsVar = json.getProperty("edits", {});
    if (editsVar.isArray()) {
        for (const auto& ev : *editsVar.getArray()) {
            const int index = static_cast<int>(ev.getProperty("note", -1));
            const int copyOf = static_cast<int>(ev.getProperty("copyOf", -1));
            if (polyphonic::isCopyKey(index) ? (copyOf < 0 || copyOf >= count) : (index < 0 || index >= count))
                continue;
            polyphonic::NoteEdit e;
            e.copyOf = polyphonic::isCopyKey(index) ? copyOf : -1;
            e.semitones = static_cast<float>(static_cast<double>(ev.getProperty("semitones", 0.0)));
            e.gainDb = static_cast<float>(static_cast<double>(ev.getProperty("gainDb", 0.0)));
            e.mute = static_cast<bool>(ev.getProperty("mute", false));
            e.timeOffsetSeconds = static_cast<double>(ev.getProperty("timeOffset", 0.0));
            e.stretch = static_cast<float>(static_cast<double>(ev.getProperty("stretch", 1.0)));
            e.takeBackground = static_cast<bool>(ev.getProperty("takeBackground", true));
            e.preserveFormants = static_cast<bool>(ev.getProperty("preserveFormants", false));
            if (const auto curve = ev.getProperty("pitchCurve", {}); curve.isArray())
                for (const auto& v : *curve.getArray())
                    e.pitchCurve.push_back(static_cast<float>(static_cast<double>(v)));
            edits[index] = e;
        }
    }
    project.setPendingPolyphonicRestore(std::move(restore));
    project.setPolyphonicEdits(std::move(edits));

    std::vector<double> boundaries;
    if (const auto list = json.getProperty("chordBoundaries", {}); list.isArray())
        for (const auto& v : *list.getArray())
            if (const double b = static_cast<double>(v);
                std::isfinite(b) && (boundaries.empty() || b > boundaries.back()))
                boundaries.push_back(b);
    project.setChordBoundaries(std::move(boundaries));
}

juce::var ProjectSerializer::analysisModeToJson(const AnalysisModeState& state) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("mode", analysismode::id(state.mode));
    obj->setProperty("userChosen", state.userChosen);
    obj->setProperty("classified", state.classified);
    obj->setProperty("detected", analysismode::id(state.detected));
    obj->setProperty("reason", analysismode::id(state.reason));
    obj->setProperty("confident", state.confident);
    obj->setProperty("voiceScore", static_cast<double>(state.voiceScore));
    obj->setProperty("poly2", static_cast<double>(state.poly2));
    obj->setProperty("audibleSeconds", state.audibleSeconds);
    obj->setProperty("detector", analysismode::id(state.detector));
    return juce::var(obj);
}

AnalysisModeState ProjectSerializer::analysisModeFromJson(const juce::var& json) {
    AnalysisModeState state;
    if (!json.isObject())
        return state;
    const auto text = [&json](const char* key) {
        return json.getProperty(key, {}).toString();
    };
    analysismode::parse(text("mode").toRawUTF8(), state.mode);
    analysismode::parse(text("detected").toRawUTF8(), state.detected);
    analysismode::parse(text("reason").toRawUTF8(), state.reason);
    analysismode::parse(text("detector").toRawUTF8(), state.detector);
    state.userChosen = static_cast<bool>(json.getProperty("userChosen", false));
    state.classified = static_cast<bool>(json.getProperty("classified", false));
    state.confident = static_cast<bool>(json.getProperty("confident", false));
    state.voiceScore = static_cast<float>(static_cast<double>(json.getProperty("voiceScore", -1.0)));
    state.poly2 = static_cast<float>(static_cast<double>(json.getProperty("poly2", -1.0)));
    state.audibleSeconds = static_cast<double>(json.getProperty("audibleSeconds", -1.0));
    return state;
}

juce::var ProjectSerializer::pitchDataToJson(const AudioData& audioData) {
    auto* obj = new juce::DynamicObject();

    // Store as compact strings for efficiency
    obj->setProperty("f0", floatArrayToString(audioData.f0, 2));
    obj->setProperty("rawF0", floatArrayToString(audioData.rawF0, 2));
    obj->setProperty("cleanedF0", floatArrayToString(audioData.cleanedF0, 2));
    obj->setProperty("denseF0", floatArrayToString(audioData.denseF0, 2));
    obj->setProperty("baseF0", floatArrayToString(audioData.baseF0, 2));
    obj->setProperty("basePitch", floatArrayToString(audioData.basePitch, 4));
    obj->setProperty("deltaPitch", floatArrayToString(audioData.deltaPitch, 4));
    obj->setProperty("voicedMask", boolArrayToString(audioData.voicedMask));
    obj->setProperty("vadMask", boolArrayToString(audioData.vadMask));

    return juce::var(obj);
}

bool ProjectSerializer::pitchDataFromJson(AudioData& audioData, const juce::var& json) {
    if (!json.isObject())
        return false;

    audioData.f0 = stringToFloatArray(json.getProperty("f0", "").toString());
    audioData.rawF0 =
        stringToFloatArray(json.getProperty("rawF0", "").toString());
    audioData.cleanedF0 =
        stringToFloatArray(json.getProperty("cleanedF0", "").toString());
    audioData.denseF0 =
        stringToFloatArray(json.getProperty("denseF0", "").toString());
    audioData.baseF0 = stringToFloatArray(json.getProperty("baseF0", "").toString());
    if (audioData.baseF0.empty())
        audioData.baseF0 = audioData.f0; // Backward compatibility
    audioData.basePitch = stringToFloatArray(json.getProperty("basePitch", "").toString());
    audioData.deltaPitch = stringToFloatArray(json.getProperty("deltaPitch", "").toString());
    audioData.voicedMask = stringToBoolArray(json.getProperty("voicedMask", "").toString());
    audioData.vadMask = stringToBoolArray(json.getProperty("vadMask", "").toString());

    if (audioData.rawF0.empty()) {
        audioData.rawF0 = audioData.f0;
        if (audioData.voicedMask.size() == audioData.rawF0.size()) {
            for (size_t i = 0; i < audioData.rawF0.size(); ++i)
                if (!audioData.voicedMask[i])
                    audioData.rawF0[i] = 0.0f;
        }
    }
    if (audioData.cleanedF0.empty())
        audioData.cleanedF0 = audioData.rawF0;
    if (audioData.denseF0.empty())
        audioData.denseF0 = audioData.f0;

    return true;
}

juce::var ProjectSerializer::audioBufferToJson(const juce::AudioBuffer<float>& buffer,
                                               const ProgressCallback& onProgress) {
    auto* obj = new juce::DynamicObject();
    const int numChannels = buffer.getNumChannels();
    obj->setProperty("channels", numChannels);
    obj->setProperty("samples", buffer.getNumSamples());

    juce::Array<juce::var> channelData;
    for (int ch = 0; ch < numChannels; ++ch) {
        std::vector<float> samples(static_cast<size_t>(buffer.getNumSamples()));
        if (!samples.empty())
            std::copy(buffer.getReadPointer(ch),
                      buffer.getReadPointer(ch) + buffer.getNumSamples(),
                      samples.begin());
        const double start = static_cast<double>(ch) / static_cast<double>(numChannels);
        const double end = static_cast<double>(ch + 1) / static_cast<double>(numChannels);
        channelData.add(floatArrayToString(samples, 6,
                                           makeSubProgress(onProgress, start, end)));
    }
    obj->setProperty("data", channelData);
    reportProgress(onProgress, 1.0);
    return juce::var(obj);
}

bool ProjectSerializer::audioBufferFromJson(juce::AudioBuffer<float>& buffer, const juce::var& json,
                                            const ProgressCallback& onProgress) {
    if (!json.isObject()) {
        reportProgress(onProgress, 1.0);
        return false;
    }

    auto* data = json.getProperty("data", juce::var()).getArray();
    if (!data) {
        reportProgress(onProgress, 1.0);
        return false;
    }

    const int channels = std::max(0, static_cast<int>(
        json.getProperty("channels", data->size())));
    const int samples = std::max(0, static_cast<int>(
        json.getProperty("samples", 0)));
    if (channels <= 0 || samples <= 0) {
        buffer.setSize(0, 0);
        reportProgress(onProgress, 1.0);
        return true;
    }

    buffer.setSize(channels, samples, false, false, true);
    buffer.clear();
    const int readChannels = std::min(channels, data->size());
    for (int ch = 0; ch < readChannels; ++ch) {
        const double start = static_cast<double>(ch) / static_cast<double>(readChannels);
        const double end = static_cast<double>(ch + 1) / static_cast<double>(readChannels);
        auto values = stringToFloatArray((*data)[ch].toString(),
                                         makeSubProgress(onProgress, start, end));
        const int count = std::min(samples, static_cast<int>(values.size()));
        if (count > 0)
            std::copy(values.begin(), values.begin() + count,
                      buffer.getWritePointer(ch));
    }
    reportProgress(onProgress, 1.0);
    return true;
}

juce::var ProjectSerializer::melSpectrogramToJson(const std::vector<std::vector<float>>& mel,
                                                  const ProgressCallback& onProgress) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("frames", static_cast<int>(mel.size()));
    obj->setProperty("bins", mel.empty() ? 0 : static_cast<int>(mel.front().size()));

    std::vector<float> flat;
    size_t total = 0;
    for (const auto& frame : mel)
        total += frame.size();
    flat.reserve(total);
    for (const auto& frame : mel)
        flat.insert(flat.end(), frame.begin(), frame.end());
    obj->setProperty("data", floatArrayToString(flat, 6, onProgress));
    reportProgress(onProgress, 1.0);
    return juce::var(obj);
}

bool ProjectSerializer::melSpectrogramFromJson(std::vector<std::vector<float>>& mel, const juce::var& json,
                                               const ProgressCallback& onProgress) {
    if (!json.isObject()) {
        reportProgress(onProgress, 1.0);
        return false;
    }

    const int frames = std::max(0, static_cast<int>(json.getProperty("frames", 0)));
    const int bins = std::max(0, static_cast<int>(json.getProperty("bins", 0)));
    if (frames <= 0 || bins <= 0) {
        mel.clear();
        reportProgress(onProgress, 1.0);
        return true;
    }

    auto flat = stringToFloatArray(json.getProperty("data", "").toString(),
                                   makeSubProgress(onProgress, 0.0, 0.90));
    mel.assign(static_cast<size_t>(frames), std::vector<float>(static_cast<size_t>(bins), 0.0f));
    const size_t count = std::min(flat.size(), static_cast<size_t>(frames) * static_cast<size_t>(bins));
    for (size_t i = 0; i < count; ++i)
        mel[i / static_cast<size_t>(bins)][i % static_cast<size_t>(bins)] = flat[i];
    reportProgress(onProgress, 1.0);
    return true;
}

juce::String ProjectSerializer::floatArrayToString(const std::vector<float>& arr, int precision,
                                                   const ProgressCallback& onProgress) {
    if (arr.empty()) {
        reportProgress(onProgress, 1.0);
        return {};
    }

    juce::StringArray parts;
    parts.ensureStorageAllocated(static_cast<int>(arr.size()));

    const size_t count = arr.size();
    for (size_t i = 0; i < count; ++i) {
        parts.add(juce::String(arr[i], precision));
        if (onProgress && ((i + 1) & 0xFFFFu) == 0)
            reportProgress(onProgress,
                           0.85 * static_cast<double>(i + 1) / static_cast<double>(count));
    }

    reportProgress(onProgress, 0.85);
    auto joined = parts.joinIntoString(" ");
    reportProgress(onProgress, 1.0);
    return joined;
}

std::vector<float> ProjectSerializer::stringToFloatArray(const juce::String& str,
                                                         const ProgressCallback& onProgress) {
    if (str.isEmpty()) {
        reportProgress(onProgress, 1.0);
        return {};
    }

    juce::StringArray parts;
    parts.addTokens(str, " ", "");
    reportProgress(onProgress, 0.25);

    std::vector<float> result;
    const int count = parts.size();
    result.reserve(static_cast<size_t>(count));

    for (int i = 0; i < count; ++i) {
        const auto& p = parts[i];
        if (p.isNotEmpty())
            result.push_back(p.getFloatValue());
        if (onProgress && ((static_cast<size_t>(i + 1)) & 0xFFFFu) == 0)
            reportProgress(onProgress,
                           0.25 + 0.75 * static_cast<double>(i + 1) / static_cast<double>(count));
    }

    reportProgress(onProgress, 1.0);
    return result;
}

juce::String ProjectSerializer::boolArrayToString(const std::vector<bool>& arr) {
    if (arr.empty())
        return {};

    juce::String result;
    result.preallocateBytes(arr.size());

    for (bool b : arr) {
        result << (b ? '1' : '0');
    }

    return result;
}

std::vector<bool> ProjectSerializer::stringToBoolArray(const juce::String& str) {
    if (str.isEmpty())
        return {};

    std::vector<bool> result;
    result.reserve(static_cast<size_t>(str.length()));

    for (int i = 0; i < str.length(); ++i) {
        result.push_back(str[i] == '1');
    }

    return result;
}
