#include "NoteSplitter.h"
#include "../../Audio/NoteTiming.h"
#include "../../Utils/NoteAmplitude.h"
#include "../../Utils/Constants.h"
#include "../../Utils/PitchCurveProcessor.h"
#include <algorithm>
#include <cmath>

namespace
{
float calculatePitchCenter(const AudioData& audioData, int startFrame,
                           int endFrame, float fallback)
{
    const int f0Size = static_cast<int>(audioData.f0.size());
    const int start = std::clamp(startFrame, 0, f0Size);
    const int end = std::clamp(endFrame, start, f0Size);

    double midiSum = 0.0;
    int voicedCount = 0;
    for (int frame = start; frame < end; ++frame) {
        const bool voiced = audioData.voicedMask.empty() ||
                            (frame < static_cast<int>(audioData.voicedMask.size()) &&
                             audioData.voicedMask[static_cast<size_t>(frame)]);
        const float f0 = audioData.f0[static_cast<size_t>(frame)];
        if (voiced && f0 > 0.0f && std::isfinite(f0)) {
            midiSum += freqToMidi(f0);
            ++voicedCount;
        }
    }

    return voicedCount > 0
               ? static_cast<float>(midiSum / voicedCount)
               : fallback;
}

// Moves a note's stored deviation curves by the change in base pitch between
// `fromBase` and `toBase`, less what has already been applied to them
// (`alreadyApplied`, per timeline frame), so the note composes to the same
// pitch on the new base. The base is smoothed across every note boundary, so
// the change is a curve, not a constant: a constant shift leaves a pitch step
// at the boundary as big as the jump between the two pitch centres (#38).
template <typename AlreadyApplied>
void followBaseChange(Note& note,
                      const std::vector<float>& fromBase,
                      const std::vector<float>& toBase,
                      AlreadyApplied alreadyApplied)
{
    const int totalFrames = static_cast<int>(std::min(fromBase.size(), toBase.size()));
    const int start = note.getStartFrame();
    const int numFrames = note.getEndFrame() - start;
    if (numFrames <= 0 || totalFrames <= 0)
        return;

    const auto changeAt = [&](float frame) {
        const float clamped = std::clamp(frame, 0.0f, static_cast<float>(totalFrames - 1));
        const int lo = static_cast<int>(clamped);
        const int hi = std::min(lo + 1, totalFrames - 1);
        const float t = clamped - static_cast<float>(lo);
        const float a = fromBase[static_cast<size_t>(lo)] - toBase[static_cast<size_t>(lo)];
        const float b = fromBase[static_cast<size_t>(hi)] - toBase[static_cast<size_t>(hi)];
        return a + (b - a) * t;
    };

    const auto follow = [&](std::vector<float> curve) {
        const size_t length = curve.size();
        for (size_t k = 0; k < length; ++k) {
            // A curve kept at the recorded length of a stretched note spreads
            // over the note's current frames.
            const float frame = static_cast<int>(length) == numFrames
                                    ? static_cast<float>(start + static_cast<int>(k))
                                    : static_cast<float>(start)
                                          + (static_cast<float>(k) + 0.5f) * numFrames
                                                / static_cast<float>(length)
                                          - 0.5f;
            curve[k] += changeAt(frame)
                      - alreadyApplied(static_cast<int>(std::lround(frame)));
        }
        return curve;
    };

    if (note.hasOriginalDeltaPitch())
        note.setOriginalDeltaPitch(follow(note.getOriginalDeltaPitch()));
    if (note.hasDeltaPitch())
        note.setDeltaPitch(follow(note.getDeltaPitch()));
    if (note.hasBakedDeltaPitch())
        note.setBakedDeltaPitch(follow(note.getBakedDeltaPitch()));
}

// The other notes whose composed pitch a base change would move (their frames
// lie within the smoothing window of the edited note). Each is made to follow
// the change, and its before/after state is returned for undo.
void neighboursFollowBaseChange(std::vector<Note>& notes,
                                const std::vector<const Note*>& skip,
                                const std::vector<float>& fromBase,
                                const std::vector<float>& toBase,
                                std::vector<Note>& before,
                                std::vector<Note>& after)
{
    const int totalFrames = static_cast<int>(std::min(fromBase.size(), toBase.size()));
    for (auto& other : notes) {
        if (other.isRest()
            || std::find(skip.begin(), skip.end(), &other) != skip.end())
            continue;
        bool touched = false;
        const int start = std::max(0, other.getStartFrame());
        const int end = std::min(totalFrames, other.getEndFrame());
        for (int i = start; i < end && !touched; ++i)
            touched = std::abs(fromBase[static_cast<size_t>(i)]
                               - toBase[static_cast<size_t>(i)]) > 1.0e-6f;
        if (!touched)
            continue;
        before.push_back(other);
        followBaseChange(other, fromBase, toBase, [](int) { return 0.0f; });
        after.push_back(other);
    }
}
}

Note* NoteSplitter::findNoteAt(float x, float y) {
    if (!project || !coordMapper)
        return nullptr;

    float pixelsPerSecond = coordMapper->getPixelsPerSecond();
    float pixelsPerSemitone = coordMapper->getPixelsPerSemitone();

    for (auto& note : project->getNotes()) {
        if (note.isRest())
            continue;

        float noteX = framesToSeconds(note.getStartFrame()) * pixelsPerSecond;
        float noteW = framesToSeconds(note.getDurationFrames()) * pixelsPerSecond;
        float noteY = coordMapper->midiToY(note.getAdjustedMidiNote());
        float noteH = pixelsPerSemitone;

        if (x >= noteX && x < noteX + noteW && y >= noteY && y < noteY + noteH) {
            return &note;
        }
    }

    return nullptr;
}

bool NoteSplitter::splitNoteAtFrame(Note* note, int splitFrame) {
    if (!note || !project)
        return false;

    int startFrame = note->getStartFrame();
    int endFrame = note->getEndFrame();
    const float previousPitchCenter = note->getAdjustedMidiNote();

    // Keep at least one analysis frame on each side of the split.
    if (splitFrame <= startFrame || splitFrame >= endFrame)
        return false;

    // Store original note data for undo
    Note originalNote = *note;
    const int totalFrames = project->getAudioData().getNumFrames();
    const auto baseBefore =
        PitchCurveProcessor::basePitchForNotes(project->getNotes(), totalFrames);

    // Create the second note (right part)
    Note secondNote;
    secondNote.setStartFrame(splitFrame);
    secondNote.setEndFrame(endFrame);
    const int srcStartFrame = note->getSrcStartFrame();
    const int srcEndFrame = note->getSrcEndFrame();
    const int sourceDuration = srcEndFrame - srcStartFrame;
    // The recorded frame the note plays at the split, through its time map:
    // in a stretched note, a split in the held vowel cuts the vowel.
    const auto& splitAudio = project->getAudioData();
    const int sourceSplitCandidate = static_cast<int>(std::lround(
        notetiming::forNote(splitAudio, *note).sourceAt(splitFrame)));
    const int srcSplitFrame = sourceDuration >= 2
                                  ? std::clamp(sourceSplitCandidate,
                                               srcStartFrame + 1,
                                               srcEndFrame - 1)
                                  : std::clamp(sourceSplitCandidate,
                                               srcStartFrame, srcEndFrame);
    secondNote.setSrcStartFrame(srcSplitFrame);
    secondNote.setSrcEndFrame(srcEndFrame);
    secondNote.setMidiNote(note->getMidiNote());
    // Both halves keep the macro source and strength of the original note.
    secondNote.setLastNonMacroMidiNote(note->getLastNonMacroMidiNote());
    secondNote.setMacroPitchCenter(note->getMacroPitchCenter());
    secondNote.setLyric(note->getLyric());
    secondNote.setPhoneme(note->getPhoneme());
    secondNote.setVolumeDb(note->getVolumeDb());
    secondNote.setShape({0.0f, note->getShape().fadeOut, 0.0f});
    note->setShape({note->getShape().fadeIn, 0.0f, note->getShape().attack});
    secondNote.setSibilantBalance(note->getSibilantBalance());
    secondNote.setSelected(note->isSelected());
    // A slope is a straight ramp across the whole note; each half keeps its
    // own stretch of it, so the halves still meet at the split. Copying both
    // slopes to both halves played two full ramps with a step between them.
    {
        const float tiltLeft = note->getTiltLeft();
        const float tiltRight = note->getTiltRight();
        const int frames = endFrame - startFrame; // >= 2: split keeps a frame each side
        const auto rampAt = [&](int frame) {
            return tiltLeft + (tiltRight - tiltLeft)
                                  * static_cast<float>(frame - startFrame)
                                  / static_cast<float>(frames - 1);
        };
        note->setTiltRight(rampAt(splitFrame - 1));
        secondNote.setTiltLeft(rampAt(splitFrame));
        secondNote.setTiltRight(tiltRight);
    }
    secondNote.setVibrato(note->getVibrato());
    secondNote.setPitchDrift(note->getPitchDrift());
    secondNote.setFormantShift(note->getFormantShift());
    secondNote.setSmoothLeftFrames(note->getSmoothLeftFrames());
    secondNote.setSmoothRightFrames(note->getSmoothRightFrames());
    secondNote.setDeltaScale(note->getDeltaScale());
    secondNote.setDeltaOffset(note->getDeltaOffset());
    secondNote.setPitchOffset(0.0f);

    // Split originalDeltaPitch if available.
    // Each curve stored with the note divides where the recorded frame at the
    // split was when the curve was written: at the split for a curve written
    // at the note's current length, at the recorded frame for the analysed
    // contour of a stretched note.
    const auto curveSplit = [&](size_t length) {
        if (static_cast<int>(length) == endFrame - startFrame)
            return splitFrame - startFrame;
        return notetiming::curveIndexAtSource(splitAudio, *note,
                                              static_cast<int>(length),
                                              srcSplitFrame);
    };

    if (note->hasOriginalDeltaPitch()) {
        const auto& origDelta = note->getOriginalDeltaPitch();
        int splitOffset = curveSplit(origDelta.size());
        splitOffset = std::max(0, std::min(splitOffset, static_cast<int>(origDelta.size())));
        std::vector<float> leftDelta(origDelta.begin(), origDelta.begin() + splitOffset);
        std::vector<float> rightDelta(origDelta.begin() + splitOffset, origDelta.end());
        note->setOriginalDeltaPitch(std::move(leftDelta));
        secondNote.setOriginalDeltaPitch(std::move(rightDelta));
    } else {
        // Fallback: extract from global deltaPitch if originalDeltaPitch is missing
        auto& audioData = project->getAudioData();
        const int totalFrames = static_cast<int>(audioData.deltaPitch.size());
        if (totalFrames > 0) {
            int leftLen = splitFrame - startFrame;
            int rightLen = endFrame - splitFrame;
            if (leftLen > 0) {
                std::vector<float> leftDelta(static_cast<size_t>(leftLen));
                for (int i = 0; i < leftLen; ++i) {
                    int gIdx = startFrame + i;
                    if (gIdx >= 0 && gIdx < totalFrames)
                        leftDelta[static_cast<size_t>(i)] = audioData.deltaPitch[static_cast<size_t>(gIdx)];
                }
                note->setOriginalDeltaPitch(std::move(leftDelta));
            }
            if (rightLen > 0) {
                std::vector<float> rightDelta(static_cast<size_t>(rightLen));
                for (int i = 0; i < rightLen; ++i) {
                    int gIdx = splitFrame + i;
                    if (gIdx >= 0 && gIdx < totalFrames)
                        rightDelta[static_cast<size_t>(i)] = audioData.deltaPitch[static_cast<size_t>(gIdx)];
                }
                secondNote.setOriginalDeltaPitch(std::move(rightDelta));
            }
        }
    }

    // Keep per-note pitch data aligned with the new frame ranges.
    if (note->hasDeltaPitch()) {
        const auto& delta = note->getDeltaPitch();
        int splitOffset = curveSplit(delta.size());
        splitOffset = std::clamp(splitOffset, 0, static_cast<int>(delta.size()));
        std::vector<float> leftDelta(delta.begin(), delta.begin() + splitOffset);
        std::vector<float> rightDelta(delta.begin() + splitOffset, delta.end());
        note->setDeltaPitch(std::move(leftDelta));
        secondNote.setDeltaPitch(std::move(rightDelta));
    }

    if (note->hasBakedDeltaPitch()) {
        const auto& delta = note->getBakedDeltaPitch();
        int splitOffset = curveSplit(delta.size());
        splitOffset = std::clamp(splitOffset, 0, static_cast<int>(delta.size()));
        std::vector<float> leftDelta(delta.begin(), delta.begin() + splitOffset);
        std::vector<float> rightDelta(delta.begin() + splitOffset, delta.end());
        note->setBakedDeltaPitch(std::move(leftDelta));
        secondNote.setBakedDeltaPitch(std::move(rightDelta));
    }

    const auto& f0Values = note->getF0Values();
    if (!f0Values.empty()) {
        int splitOffset = curveSplit(f0Values.size());
        splitOffset = std::clamp(splitOffset, 0, static_cast<int>(f0Values.size()));
        std::vector<float> leftF0(f0Values.begin(), f0Values.begin() + splitOffset);
        std::vector<float> rightF0(f0Values.begin() + splitOffset, f0Values.end());
        note->setF0Values(std::move(leftF0));
        secondNote.setF0Values(std::move(rightF0));
    }

    // Recalculate each half's center from its own voiced pitch frames. The
    // deviation curves follow the new base below, so splitting is
    // pitch-neutral.
    const auto& audioData = project->getAudioData();
    const float leftPitchCenter = calculatePitchCenter(
        audioData, startFrame, splitFrame, previousPitchCenter);
    const float rightPitchCenter = calculatePitchCenter(
        audioData, splitFrame, endFrame, previousPitchCenter);

    note->setMidiNote(leftPitchCenter);
    note->setOriginalMidiNote(leftPitchCenter);
    note->setPitchOffset(0.0f);
    secondNote.setMidiNote(rightPitchCenter);
    secondNote.setOriginalMidiNote(rightPitchCenter);
    secondNote.setPitchOffset(0.0f);

    // Modify the first note (left part)
    note->setEndFrame(splitFrame);
    note->setSrcEndFrame(srcSplitFrame);

    NoteAmplitude::update(*note, audioData);
    NoteAmplitude::update(secondNote, audioData);

    // Keep the composed pitch where it was: the halves' curves, and those of
    // any note close enough to feel the new base, follow the base change.
    std::vector<Note> neighboursBefore;
    std::vector<Note> neighboursAfter;
    {
        auto notesAfter = project->getNotes();
        notesAfter.push_back(secondNote);
        const auto baseAfter =
            PitchCurveProcessor::basePitchForNotes(notesAfter, totalFrames);
        const auto none = [](int) { return 0.0f; };
        followBaseChange(*note, baseBefore, baseAfter, none);
        followBaseChange(secondNote, baseBefore, baseAfter, none);
        neighboursFollowBaseChange(project->getNotes(), {note}, baseBefore,
                                   baseAfter, neighboursBefore, neighboursAfter);
    }

    // Splitting is a structural edit, so both segments inherit the source
    // note's processing state rather than treating the new tail as clean.
    const bool sourceIsDirty = originalNote.isDirty();
    const bool sourceIsSynthDirty = originalNote.isSynthDirty();
    const bool sourceHasRenderedEdit = originalNote.hasRenderedEdit();
    note->setDirty(sourceIsDirty);
    note->setSynthDirty(sourceIsSynthDirty);
    note->setRenderedEdit(sourceHasRenderedEdit);
    secondNote.setDirty(sourceIsDirty);
    secondNote.setSynthDirty(sourceIsSynthDirty);
    secondNote.setRenderedEdit(sourceHasRenderedEdit);

    // Save first note BEFORE addNote (addNote may invalidate note pointer due to vector reallocation)
    Note firstNote = *note;

    // Add the second note to project
    project->addNote(secondNote);

    // Create undo action - don't pass callback to avoid lifetime issues
    // UI refresh is handled by UndoManager's onUndoRedo callback
    if (undoManager) {
        auto action = std::make_unique<NoteSplitAction>(
            project, originalNote, firstNote, secondNote, nullptr,
            std::move(neighboursBefore), std::move(neighboursAfter));
        undoManager->addAction(std::move(action));
    }

    if (onNoteSplit)
        onNoteSplit();

    return true;
}

bool NoteSplitter::splitNoteAtX(Note* note, float x) {
    if (!note || !coordMapper)
        return false;

    // Convert X coordinate to frame
    float pixelsPerSecond = coordMapper->getPixelsPerSecond();
    double time = x / pixelsPerSecond;
    int frame = static_cast<int>(time * SAMPLE_RATE / HOP_SIZE);

    return splitNoteAtFrame(note, frame);
}

std::pair<Note*, Note*> NoteSplitter::findMergeableNotesAt(float x, float y)
{
    if (!project || !coordMapper)
        return {};

    const auto &chunkRanges = project->getAudioData().segmentChunkRanges;
    const auto getRegionIndex = [&chunkRanges](const Note &note)
    {
        if (chunkRanges.empty())
            return 0;

        const int midpoint = note.getSrcStartFrame() +
                             std::max(0, note.getSrcDurationFrames()) / 2;
        for (size_t i = 0; i < chunkRanges.size(); ++i)
            if (midpoint >= chunkRanges[i].first && midpoint < chunkRanges[i].second)
                return static_cast<int>(i);
        return -1;
    };

    auto &notes = project->getNotes();
    const float pixelsPerSecond = coordMapper->getPixelsPerSecond();
    const float pixelsPerSemitone = coordMapper->getPixelsPerSemitone();
    constexpr float boundaryHitPadding = 5.0f;

    for (size_t i = 0; i < notes.size(); ++i)
    {
        auto &left = notes[i];
        if (left.isRest())
            continue;

        for (size_t j = i + 1; j < notes.size(); ++j)
        {
            auto &right = notes[j];
            if (right.isRest())
                continue;

            // Only expose merge on a true split: the output and source frame
            // ranges must remain continuous across the boundary.
            if (left.getEndFrame() != right.getStartFrame() ||
                left.getSrcEndFrame() != right.getSrcStartFrame() ||
                getRegionIndex(left) < 0 || getRegionIndex(left) != getRegionIndex(right))
                break;

            const float boundaryX = 0.5f * framesToSeconds(
                left.getEndFrame() + right.getStartFrame()) * pixelsPerSecond;
            const float lineTop = std::min(
                coordMapper->midiToY(left.getAdjustedMidiNote()),
                coordMapper->midiToY(right.getAdjustedMidiNote()));
            const float lineBottom = std::max(
                coordMapper->midiToY(left.getAdjustedMidiNote()),
                coordMapper->midiToY(right.getAdjustedMidiNote())) + pixelsPerSemitone;

            if (std::abs(x - boundaryX) <= boundaryHitPadding &&
                y >= lineTop && y <= lineBottom)
                return {&left, &right};

            break;
        }
    }

    return {};
}

bool NoteSplitter::mergeNotes(Note *first, Note *second)
{
    if (!project || !first || !second || first->isRest() || second->isRest() ||
        first->getEndFrame() != second->getStartFrame() ||
        first->getSrcEndFrame() != second->getSrcStartFrame())
        return false;

    const Note firstNote = *first;
    const Note secondNote = *second;
    const int totalFrames = project->getAudioData().getNumFrames();
    const auto baseBefore =
        PitchCurveProcessor::basePitchForNotes(project->getNotes(), totalFrames);
    Note mergedNote = firstNote;
    mergedNote.setEndFrame(secondNote.getEndFrame());
    // One ramp from the first half's left slope to the second half's right
    // slope: the inverse of splitting a sloped note.
    mergedNote.setTiltRight(secondNote.getTiltRight());
    mergedNote.setSrcEndFrame(secondNote.getSrcEndFrame());

    NoteAmplitude::update(mergedNote, project->getAudioData());

    auto append = [](auto left, const auto &right)
    {
        left.insert(left.end(), right.begin(), right.end());
        return left;
    };
    mergedNote.setF0Values(append(firstNote.getF0Values(), secondNote.getF0Values()));

    // Restore a single pitch center over the merged duration. Each half may
    // have been rebased when it was split, so convert its deviations through
    // the current absolute pitch before expressing them around the new center.
    const float mergedPitchCenter = calculatePitchCenter(
        project->getAudioData(), mergedNote.getStartFrame(),
        mergedNote.getEndFrame(), firstNote.getAdjustedMidiNote());
    const auto mergeDeviation = [mergedPitchCenter](
                                  const std::vector<float> &firstValues,
                                  float firstCenter,
                                  const std::vector<float> &secondValues,
                                  float secondCenter)
    {
        std::vector<float> values;
        values.reserve(firstValues.size() + secondValues.size());
        for (const auto value : firstValues)
            values.push_back(value + firstCenter - mergedPitchCenter);
        for (const auto value : secondValues)
            values.push_back(value + secondCenter - mergedPitchCenter);
        return values;
    };
    mergedNote.setOriginalDeltaPitch(mergeDeviation(
        firstNote.getOriginalDeltaPitch(), firstNote.getOriginalMidiNote(),
        secondNote.getOriginalDeltaPitch(), secondNote.getOriginalMidiNote()));
    mergedNote.setDeltaPitch(mergeDeviation(
        firstNote.getDeltaPitch(), firstNote.getAdjustedMidiNote(),
        secondNote.getDeltaPitch(), secondNote.getAdjustedMidiNote()));
    if (firstNote.hasBakedDeltaPitch() || secondNote.hasBakedDeltaPitch()) {
        const auto& firstActive = firstNote.hasBakedDeltaPitch()
                                      ? firstNote.getBakedDeltaPitch()
                                      : firstNote.getOriginalDeltaPitch();
        const auto& secondActive = secondNote.hasBakedDeltaPitch()
                                       ? secondNote.getBakedDeltaPitch()
                                       : secondNote.getOriginalDeltaPitch();
        mergedNote.setBakedDeltaPitch(mergeDeviation(
            firstActive, firstNote.getAdjustedMidiNote(),
            secondActive, secondNote.getAdjustedMidiNote()));
    }
    mergedNote.setMidiNote(mergedPitchCenter);
    mergedNote.setOriginalMidiNote(mergedPitchCenter);
    mergedNote.setPitchOffset(0.0f);
    const bool isDirty = firstNote.isDirty() || secondNote.isDirty();
    const bool isSynthDirty = firstNote.isSynthDirty() || secondNote.isSynthDirty();
    mergedNote.setDirty(isDirty);
    mergedNote.setRenderedEdit(firstNote.hasRenderedEdit() ||
                               secondNote.hasRenderedEdit());
    if (isSynthDirty)
        mergedNote.markSynthDirty();
    else
        mergedNote.setSynthDirty(false);

    // The constant re-centring above assumes a flat base under each half;
    // the base is smoothed across the boundaries, so add what it leaves out
    // (frame by frame) and have touching notes follow the base change too.
    std::vector<Note> neighboursBefore;
    std::vector<Note> neighboursAfter;
    {
        std::vector<Note> notesAfter;
        for (const auto& n : project->getNotes()) {
            if (&n == second)
                continue;
            notesAfter.push_back(&n == first ? mergedNote : n);
        }
        const auto baseAfter =
            PitchCurveProcessor::basePitchForNotes(notesAfter, totalFrames);
        const int boundary = secondNote.getStartFrame();
        const float firstShift = firstNote.getAdjustedMidiNote() - mergedPitchCenter;
        const float secondShift = secondNote.getAdjustedMidiNote() - mergedPitchCenter;
        followBaseChange(mergedNote, baseBefore, baseAfter,
                         [&](int frame) { return frame < boundary ? firstShift : secondShift; });
        neighboursFollowBaseChange(project->getNotes(), {first, second}, baseBefore,
                                   baseAfter, neighboursBefore, neighboursAfter);
    }

    *first = mergedNote;
    project->removeNoteById(secondNote.getId());

    if (undoManager)
        undoManager->addAction(std::make_unique<NoteMergeAction>(
            project, firstNote, secondNote, mergedNote, nullptr,
            std::move(neighboursBefore), std::move(neighboursAfter)));

    if (onNoteSplit)
        onNoteSplit();

    return true;
}
