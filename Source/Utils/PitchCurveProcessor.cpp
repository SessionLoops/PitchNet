#include "PitchCurveProcessor.h"
#include "BasePitchCurve.h"
#include "PitchToolOperations.h"
#include "../Audio/NoteTiming.h"
#include "../Utils/Constants.h"
#include <algorithm>
#include <cmath>

namespace
{
    inline float safeFreqToMidi(float freq)
    {
        if (freq <= 0.0f)
            return 0.0f;
        return freqToMidi(freq);
    }

    void ensureSizes(AudioData& audioData, int totalFrames)
    {
        if (totalFrames <= 0)
            return;

        if (audioData.basePitch.size() != static_cast<size_t>(totalFrames))
            audioData.basePitch.assign(static_cast<size_t>(totalFrames), 0.0f);
        if (audioData.deltaPitch.size() != static_cast<size_t>(totalFrames))
            audioData.deltaPitch.assign(static_cast<size_t>(totalFrames), 0.0f);
    }

    // Delta for a frame that no note covers (gaps between notes, rests):
    // the analysed pitch relative to the current base, exactly as
    // rebuildCurvesFromSource() lays it down. Zeroing these frames instead
    // snaps the curve onto the base transition between neighbouring notes,
    // which shows up as one- or two-frame spikes at note boundaries.
    float uncoveredDelta(const AudioData& audioData, int frame)
    {
        const auto index = static_cast<size_t>(frame);
        if (index >= audioData.denseF0.size() || index >= audioData.basePitch.size())
            return 0.0f;
        const float hz = audioData.denseF0[index];
        if (!(hz > 0.0f) || !std::isfinite(hz))
            return 0.0f;
        return freqToMidi(hz) - audioData.basePitch[index];
    }

    const std::vector<float>& sourceDeltaFor(const Note& note)
    {
        return note.getActiveDeltaPitch();
    }

    PitchToolOperations::AdjacentNoteContext buildAdjacentContext(
        const std::vector<Note>& allNotes, const Note& targetNote)
    {
        PitchToolOperations::AdjacentNoteContext ctx;

        const Note* prevNote = nullptr;
        int prevNoteEndFrame = -1;
        for (const auto& candidate : allNotes) {
            if (&candidate == &targetNote || candidate.isRest())
                continue;
            const int candidateEnd = candidate.getEndFrame();
            if (candidateEnd <= targetNote.getStartFrame() && candidateEnd > prevNoteEndFrame) {
                prevNote = &candidate;
                prevNoteEndFrame = candidateEnd;
            }
        }

        const Note* nextNote = nullptr;
        int nextNoteStartFrame = std::numeric_limits<int>::max();
        for (const auto& candidate : allNotes) {
            if (&candidate == &targetNote || candidate.isRest())
                continue;
            const int candidateStart = candidate.getStartFrame();
            if (candidateStart >= targetNote.getEndFrame() && candidateStart < nextNoteStartFrame) {
                nextNote = &candidate;
                nextNoteStartFrame = candidateStart;
            }
        }

        if (prevNote) {
            const auto& prevDelta = sourceDeltaFor(*prevNote);
            if (!prevDelta.empty()) {
                ctx.hasLeft = true;
                ctx.leftBoundaryDelta = prevDelta.back();
            }
        }
        if (nextNote) {
            const auto& nextDelta = sourceDeltaFor(*nextNote);
            if (!nextDelta.empty()) {
                ctx.hasRight = true;
                ctx.rightBoundaryDelta = nextDelta.front();
            }
        }

        return ctx;
    }

    std::vector<BasePitchCurve::NoteSegment> collectNoteSegments(const std::vector<Note>& notes)
    {
        std::vector<BasePitchCurve::NoteSegment> segments;
        segments.reserve(notes.size());

        for (const auto& note : notes)
        {
            if (note.isRest())
                continue;

            BasePitchCurve::NoteSegment seg;
            seg.startFrame = note.getStartFrame();
            seg.endFrame = note.getEndFrame();
            // Base pitch already includes per-note offset
            seg.midiNote = note.getMidiNote() + note.getPitchOffset()
                         - (note.getTiltLeft() + note.getTiltRight()) / 2.0f;
            segments.push_back(seg);
        }

        // Ensure segments are sorted by start frame for stable generation
        std::sort(segments.begin(), segments.end(),
                  [](const auto& a, const auto& b) { return a.startFrame < b.startFrame; });
        return segments;
    }

    // A note's stored contour laid over its current frames, and the same
    // contour with the note's pitch edits (vibrato, drift, slopes, delta
    // scale/offset) applied. Both are empty when the note has no contour.
    struct NoteCurve
    {
        std::vector<float> source;
        std::vector<float> edited;
    };

    NoteCurve noteCurve(const AudioData& audioData,
                        const std::vector<Note>& allNotes,
                        const Note& note)
    {
        NoteCurve curve;
        const int numFrames = note.getEndFrame() - note.getStartFrame();
        const auto& raw = sourceDeltaFor(note);
        if (note.isRest() || raw.empty() || numFrames <= 0)
            return curve;

        // Lay the stored contour over the note's current frames: a
        // stretched note holds its vowel, so the contour follows the
        // audio it was written over (NoteTiming.h).
        curve.source = static_cast<int>(raw.size()) == numFrames
                           ? raw
                           : notetiming::curveOnNote(audioData, note, raw);

        curve.edited = PitchToolOperations::applyAllTransformations(
            curve.source,
            note.getTiltLeft(),
            note.getTiltRight(),
            note.getVibrato(),
            note.getSmoothLeftFrames(),
            note.getSmoothRightFrames(),
            buildAdjacentContext(allNotes, note),
            note.getPitchDrift());

        // Per-note delta scale/offset (from the delta control handles)
        const float dScale = note.getDeltaScale();
        const float dOffset = note.getDeltaOffset();
        if (std::abs(dScale - 1.0f) > 0.0001f || std::abs(dOffset) > 0.0001f)
        {
            for (auto& v : curve.edited)
                v = v * dScale + dOffset;
        }
        curve.edited.resize(curve.source.size(), 0.0f);
        return curve;
    }

    // The non-rest note that ends exactly where `note` starts (before) or
    // starts exactly where it ends (!before), if any.
    const Note* adjacentNote(const std::vector<Note>& allNotes, const Note& note, bool before)
    {
        for (const auto& candidate : allNotes)
        {
            if (&candidate == &note || candidate.isRest())
                continue;
            if (before ? candidate.getEndFrame() == note.getStartFrame()
                       : candidate.getStartFrame() == note.getEndFrame())
                return &candidate;
        }
        return nullptr;
    }

    bool frameVoiced(const AudioData& audioData, int frame)
    {
        if (audioData.voicedMask.empty())
            return true;
        return frame >= 0 && frame < static_cast<int>(audioData.voicedMask.size())
            && audioData.voicedMask[static_cast<size_t>(frame)];
    }

    // How far in from the edge an edit is eased onto its meeting point: the
    // base curve's transition window, so a sloped or drifted note turns into
    // its neighbour about as gently as a moved note does.
    int edgeBlendFrames()
    {
        return std::max(1, static_cast<int>(std::ceil(
            BasePitchCurve::smoothWindowSec() * SAMPLE_RATE / HOP_SIZE)));
    }

    // The note's delta as composed into the timeline: its edits applied, and
    // the ends of the change bent to meet what is on the other side of each
    // boundary (#38). A slope, drift or offset change otherwise stops dead at
    // the note edge - a one-frame pitch step the vocoder plays as a click.
    std::vector<float> composedNoteDelta(const AudioData& audioData,
                                         const std::vector<Note>& allNotes,
                                         const Note& note)
    {
        auto curve = noteCurve(audioData, allNotes, note);
        if (curve.edited.empty())
            return {};

        std::vector<float> change(curve.source.size());
        for (size_t i = 0; i < change.size(); ++i)
            change[i] = curve.edited[i] - curve.source[i];

        const int totalFrames = audioData.getNumFrames();
        const auto edge = [&](bool start) {
            PitchToolOperations::EditEdge result;
            const float own = start ? change.front() : change.back();
            const int outside = start ? note.getStartFrame() - 1 : note.getEndFrame();
            if (outside < 0 || outside >= totalFrames)
                return result; // nothing on the other side to meet

            if (const Note* other = adjacentNote(allNotes, note, start))
            {
                // Both notes compute the same meeting point on their own.
                const auto theirCurve = noteCurve(audioData, allNotes, *other);
                float theirs = 0.0f;
                if (!theirCurve.edited.empty())
                    theirs = start ? theirCurve.edited.back() - theirCurve.source.back()
                                   : theirCurve.edited.front() - theirCurve.source.front();
                result.constrained = true;
                result.target = PitchToolOperations::editMeetingPoint(own, theirs);
                return result;
            }

            // A gap keeps its analysed pitch (uncoveredDelta), so a voiced gap
            // needs the edit back at 0; an unvoiced one has no pitch to meet.
            if (frameVoiced(audioData, outside))
            {
                result.constrained = true;
                result.target = 0.0f;
            }
            return result;
        };
        PitchToolOperations::blendEditEdges(change, edge(true), edge(false), edgeBlendFrames());

        for (size_t i = 0; i < change.size(); ++i)
            curve.source[i] += change[i];
        return curve.source;
    }

    void writeNoteDelta(AudioData& audioData, const Note& note, const std::vector<float>& delta)
    {
        const int totalFrames = static_cast<int>(audioData.deltaPitch.size());
        for (int i = 0; i < static_cast<int>(delta.size()); ++i)
        {
            const int globalIdx = note.getStartFrame() + i;
            if (globalIdx >= 0 && globalIdx < totalFrames)
                audioData.deltaPitch[static_cast<size_t>(globalIdx)] = delta[static_cast<size_t>(i)];
        }
    }

    // Notes to recompose when `notes` change: the notes themselves plus the
    // ones touching them, whose edits meet theirs at the shared boundary.
    std::vector<const Note*> withAdjacentNotes(const std::vector<Note>& allNotes,
                                               const std::vector<Note*>& notes)
    {
        std::vector<const Note*> result;
        const auto add = [&result](const Note* n) {
            if (n && !n->isRest() && std::find(result.begin(), result.end(), n) == result.end())
                result.push_back(n);
        };
        for (const auto* note : notes)
        {
            if (!note || note->isRest())
                continue;
            add(note);
            add(adjacentNote(allNotes, *note, true));
            add(adjacentNote(allNotes, *note, false));
        }
        return result;
    }
} // namespace

namespace PitchCurveProcessor
{
    std::vector<float> basePitchForNotes(const std::vector<Note>& notes, int totalFrames)
    {
        if (totalFrames <= 0)
            return {};
        auto segments = collectNoteSegments(notes);
        std::vector<float> base;
        if (!segments.empty())
            base = BasePitchCurve::generateForNotes(segments, totalFrames);
        if (base.size() != static_cast<size_t>(totalFrames))
            base.assign(static_cast<size_t>(totalFrames), 0.0f);
        return base;
    }

    std::vector<float> interpolateWithUvMask(const std::vector<float>& pitchHz,
                                             const std::vector<bool>& uvMask)
    {
        if (pitchHz.empty())
            return {};

        const int n = static_cast<int>(pitchHz.size());
        std::vector<float> dense(pitchHz);

        auto isVoicedFrame = [&](int i) -> bool {
            if (i < 0 || i >= n)
                return false;

            const bool hasPitch = pitchHz[static_cast<size_t>(i)] > 0.0f;
            if (!hasPitch)
                return false;

            // If uvMask is provided, respect it (out-of-range treated as unvoiced).
            // If uvMask is missing, fall back to pitch presence.
            if (!uvMask.empty())
                return i < static_cast<int>(uvMask.size()) && uvMask[static_cast<size_t>(i)];
            return true;
        };

        int nextVoiced = -1;
        auto findNext = [&](int idx) -> int {
            for (int i = idx; i < n; ++i)
            {
                if (isVoicedFrame(i))
                    return i;
            }
            return -1;
        };

        int lastVoiced = -1;
        nextVoiced = findNext(0);

        for (int i = 0; i < n; ++i)
        {
            const bool voiced = isVoicedFrame(i);
            if (voiced)
            {
                lastVoiced = i;
                if (i == nextVoiced)
                    nextVoiced = findNext(i + 1);
                continue;
            }

            // Update next voiced lazily
            if (nextVoiced != -1 && nextVoiced < i)
                nextVoiced = findNext(i + 1);

            float prevVal = (lastVoiced >= 0) ? dense[static_cast<size_t>(lastVoiced)] : 0.0f;
            float nextVal = (nextVoiced >= 0) ? dense[static_cast<size_t>(nextVoiced)] : 0.0f;

            if (prevVal <= 0.0f && nextVal <= 0.0f)
            {
                dense[static_cast<size_t>(i)] = 0.0f;
                continue;
            }

            if (prevVal <= 0.0f)
            {
                dense[static_cast<size_t>(i)] = nextVal;
                continue;
            }
            if (nextVal <= 0.0f)
            {
                dense[static_cast<size_t>(i)] = prevVal;
                continue;
            }

            const float t = (nextVoiced > i) ? static_cast<float>(i - lastVoiced) /
                                               static_cast<float>(nextVoiced - lastVoiced)
                                             : 0.0f;
            const float logA = std::log(prevVal);
            const float logB = std::log(nextVal);
            dense[static_cast<size_t>(i)] = std::exp(logA * (1.0f - t) + logB * t);
        }

        return dense;
    }

    void rebuildCurvesFromSource(Project& project,
                                 const std::vector<float>& sourcePitchHz)
    {
        auto& audioData = project.getAudioData();
        const int totalFrames = static_cast<int>(sourcePitchHz.size());
        ensureSizes(audioData, totalFrames);

        // Ensure delta is built from a dense F0 source that includes UV
        // head/tail fill (same behavior expectation as F0 interpolation).
        std::vector<float> denseSource = sourcePitchHz;
        if (!audioData.voicedMask.empty() &&
            audioData.voicedMask.size() == sourcePitchHz.size())
        {
            denseSource = interpolateWithUvMask(sourcePitchHz, audioData.voicedMask);
        }

        auto segments = collectNoteSegments(project.getNotes());
        if (!segments.empty())
        {
            audioData.basePitch = BasePitchCurve::generateForNotes(segments, totalFrames);
        }

        if (audioData.basePitch.size() != static_cast<size_t>(totalFrames))
        {
            // Fallback: derive base from source pitch directly
            audioData.basePitch.assign(static_cast<size_t>(totalFrames), 0.0f);
            for (int i = 0; i < totalFrames; ++i)
                audioData.basePitch[static_cast<size_t>(i)] = safeFreqToMidi(denseSource[i]);
        }

        // Dense delta: midi(source) - base
        audioData.deltaPitch.assign(static_cast<size_t>(totalFrames), 0.0f);
        for (int i = 0; i < totalFrames; ++i)
        {
            const float base = audioData.basePitch[static_cast<size_t>(i)];
            const float midi = safeFreqToMidi(denseSource[i]);
            audioData.deltaPitch[static_cast<size_t>(i)] = midi - base;
        }

        // Initialize originalDeltaPitch in each note from computed deltaPitch
        // This preserves the pristine pitch curve for non-destructive transformations
        for (auto& note : project.getNotes())
        {
            if (note.isRest()) continue;

            const int startFrame = note.getStartFrame();
            const int endFrame = note.getEndFrame();
            const int numFrames = endFrame - startFrame;

            if (numFrames <= 0) continue;

            std::vector<float> origDelta(static_cast<size_t>(numFrames));
            for (int i = 0; i < numFrames; ++i)
            {
                const int globalIdx = startFrame + i;
                if (globalIdx >= 0 && globalIdx < totalFrames)
                    origDelta[static_cast<size_t>(i)] = audioData.deltaPitch[static_cast<size_t>(globalIdx)];
            }
            note.setOriginalDeltaPitch(std::move(origDelta));
        }

        // Cache base F0 (Hz) for backwards compatibility
        audioData.baseF0.resize(static_cast<size_t>(totalFrames));
        for (int i = 0; i < totalFrames; ++i)
            audioData.baseF0[static_cast<size_t>(i)] = midiToFreq(audioData.basePitch[static_cast<size_t>(i)]);

        composeF0InPlace(project, /*applyUvMask=*/false);
    }

    std::vector<float> getDriftPreviewResponse(const Project& project, const Note& note)
    {
        const int frames = note.getEndFrame() - note.getStartFrame();
        if (frames <= 0 || sourceDeltaFor(note).empty()) return {};
        auto source = notetiming::curveOnNote(project.getAudioData(), note, sourceDeltaFor(note));
        const auto context = buildAdjacentContext(project.getNotes(), note);
        auto zero = PitchToolOperations::applyAllTransformations(source,
            note.getTiltLeft(), note.getTiltRight(), note.getVibrato(),
            note.getSmoothLeftFrames(), note.getSmoothRightFrames(), context, 0.0f);
        auto one = PitchToolOperations::applyAllTransformations(source,
            note.getTiltLeft(), note.getTiltRight(), note.getVibrato(),
            note.getSmoothLeftFrames(), note.getSmoothRightFrames(), context, 1.0f);
        for (size_t i = 0; i < one.size(); ++i)
            one[i] = (one[i] - zero[i]) * note.getDeltaScale();
        return one;
    }

    void rebuildBaseFromNotes(Project& project)
    {
        auto& audioData = project.getAudioData();
        const int totalFrames = audioData.getNumFrames();
        ensureSizes(audioData, totalFrames);

        auto segments = collectNoteSegments(project.getNotes());
        if (!segments.empty())
        {
            audioData.basePitch = BasePitchCurve::generateForNotes(segments, totalFrames);
        }

        if (audioData.basePitch.size() != static_cast<size_t>(totalFrames))
        {
            audioData.basePitch.assign(static_cast<size_t>(totalFrames), 0.0f);
        }

        // CRITICAL: Rebuild deltaPitch from Note objects NON-DESTRUCTIVELY
        // Start from the analysed delta so frames outside every note keep
        // their pitch; note frames are overwritten below.
        audioData.deltaPitch.assign(static_cast<size_t>(totalFrames), 0.0f);
        for (int i = 0; i < totalFrames; ++i)
            audioData.deltaPitch[static_cast<size_t>(i)] = uncoveredDelta(audioData, i);
        
        // Composite each note's delta (edits applied, their ends meeting the
        // neighbours) into audioData.deltaPitch.
        const auto& allNotes = project.getNotes();
        for (const auto& note : allNotes)
        {
            if (note.isRest())
                continue;
            writeNoteDelta(audioData, note, composedNoteDelta(audioData, allNotes, note));
        }

        // Update cached baseF0
        audioData.baseF0.resize(static_cast<size_t>(totalFrames));
        for (int i = 0; i < totalFrames; ++i)
            audioData.baseF0[static_cast<size_t>(i)] = midiToFreq(audioData.basePitch[static_cast<size_t>(i)]);

        composeF0InPlace(project, /*applyUvMask=*/false);
    }

    void rebuildBaseFromNotesForDrag(Project& project, const std::vector<Note*>& affectedNotes)
    {
        auto& audioData = project.getAudioData();
        const int totalFrames = audioData.getNumFrames();
        ensureSizes(audioData, totalFrames);

        // 1. Regenerate basePitch from ALL notes (needed for correct pitch display)
        auto segments = collectNoteSegments(project.getNotes());
        if (!segments.empty())
        {
            audioData.basePitch = BasePitchCurve::generateForNotes(segments, totalFrames);
        }

        if (audioData.basePitch.size() != static_cast<size_t>(totalFrames))
        {
            audioData.basePitch.assign(static_cast<size_t>(totalFrames), 0.0f);
        }

        // 2. Only rebuild deltaPitch for the affected notes (not all notes),
        //    plus the notes touching them: an edit meets its neighbours' at
        //    the shared boundary. First reset the range to the analysed delta
        //    (gaps between the notes keep their pitch, see uncoveredDelta).
        const auto& allNotes = project.getNotes();
        const auto notesToCompose = withAdjacentNotes(allNotes, affectedNotes);
        int minFrame = totalFrames;
        int maxFrame = 0;
        for (const auto* note : notesToCompose)
        {
            minFrame = std::min(minFrame, note->getStartFrame());
            maxFrame = std::max(maxFrame, note->getEndFrame());
        }
        minFrame = std::max(0, minFrame);
        maxFrame = std::min(totalFrames, maxFrame);
        for (int i = minFrame; i < maxFrame; ++i)
            audioData.deltaPitch[static_cast<size_t>(i)] = uncoveredDelta(audioData, i);

        for (const auto* note : notesToCompose)
            writeNoteDelta(audioData, *note, composedNoteDelta(audioData, allNotes, *note));

        // 3. Update baseF0 only for the affected range
        audioData.baseF0.resize(static_cast<size_t>(totalFrames));
        for (int i = minFrame; i < maxFrame; ++i)
            audioData.baseF0[static_cast<size_t>(i)] = midiToFreq(audioData.basePitch[static_cast<size_t>(i)]);

        // 4. Recompose f0 only for the affected range (with padding for smoothing)
        const int f0Start = std::max(0, minFrame - 60);
        const int f0End = std::min(totalFrames, maxFrame + 60);
        for (int i = f0Start; i < f0End; ++i)
        {
            const float base = audioData.basePitch[static_cast<size_t>(i)];
            const float delta = audioData.deltaPitch[static_cast<size_t>(i)];
            audioData.f0[static_cast<size_t>(i)] = midiToFreq(base + delta);
        }
    }

    void rebuildDeltaForNotes(Project& project, const std::vector<Note*>& affectedNotes)
    {
        auto& audioData = project.getAudioData();
        const int totalFrames = audioData.getNumFrames();
        if (totalFrames <= 0 || affectedNotes.empty())
            return;

        // The notes touching an affected note are recomposed with it: their
        // edits meet at the shared boundary.
        const auto& allNotes = project.getNotes();
        int minAffectedFrame = totalFrames;
        int maxAffectedFrame = 0;

        for (const auto* note : withAdjacentNotes(allNotes, affectedNotes))
        {
            const auto delta = composedNoteDelta(audioData, allNotes, *note);
            if (delta.empty())
                continue;
            minAffectedFrame = std::min(minAffectedFrame, note->getStartFrame());
            maxAffectedFrame = std::max(maxAffectedFrame, note->getEndFrame());
            writeNoteDelta(audioData, *note, delta);
        }

        // Recompose f0 only for affected range
        if (minAffectedFrame < maxAffectedFrame)
        {
            const int rangeStart = std::max(0, minAffectedFrame);
            const int rangeEnd = std::min(totalFrames, maxAffectedFrame);
            for (int i = rangeStart; i < rangeEnd; ++i)
            {
                const float base = audioData.basePitch[static_cast<size_t>(i)];
                const float delta = audioData.deltaPitch[static_cast<size_t>(i)];
                audioData.f0[static_cast<size_t>(i)] = midiToFreq(base + delta);
            }
        }
    }

    std::vector<float> composeF0(const Project& project,
                                 bool applyUvMask,
                                 float globalPitchOffset)
    {
        const auto& audioData = project.getAudioData();
        const int totalFrames = static_cast<int>(audioData.basePitch.size());
        std::vector<float> result(static_cast<size_t>(totalFrames), 0.0f);

        for (int i = 0; i < totalFrames; ++i)
        {
            bool isVoiced = (i < static_cast<int>(audioData.voicedMask.size())) ? audioData.voicedMask[i] : true;
            if (applyUvMask && !isVoiced)
                continue;

            const float base = audioData.basePitch[static_cast<size_t>(i)];
            const float delta = (i < static_cast<int>(audioData.deltaPitch.size()))
                                    ? audioData.deltaPitch[static_cast<size_t>(i)]
                                    : 0.0f;
            const float midi = base + delta + globalPitchOffset;
            result[static_cast<size_t>(i)] = midiToFreq(midi);
        }

        return result;
    }

    void composeF0InPlace(Project& project,
                          bool applyUvMask,
                          float globalPitchOffset)
    {
        auto composed = composeF0(project, applyUvMask, globalPitchOffset);
        auto& audioData = project.getAudioData();
        audioData.f0 = std::move(composed);
    }
} // namespace PitchCurveProcessor
