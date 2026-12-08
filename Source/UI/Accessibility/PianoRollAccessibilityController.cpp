#include "PianoRollAccessibilityController.h"

#include "MusicalSpeechFormatter.h"
#include "ScreenReaderAnnouncer.h"
#include "../PianoRollComponent.h"
#include "../PianoRoll/States/TimingHandler.h"
#include "../../Audio/BreathNotes.h"
#include "../../Undo/AmplitudeAction.h"
#include "../../Undo/GainEditAction.h"
#include "../../Undo/NoteActions.h"
#include "../../Undo/PitchToolAction.h"
#include "../../Undo/DragActions.h"
#include "../../Utils/Localization.h"
#include "../../Utils/PitchCurveProcessor.h"
#include "../../Utils/ScaleUtils.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace AccessibilityUI
{

namespace
{
class PianoRollValueInterface final : public juce::AccessibilityTextValueInterface
{
public:
    explicit PianoRollValueInterface(const PianoRollAccessibilityController& controller)
        : controller_(controller) {}

    bool isReadOnly() const override { return true; }

    juce::String getCurrentValueAsString() const override
    {
        const auto last = ScreenReaderAnnouncer::getLastAnnouncement();
        if (last.isNotEmpty())
            return last;
        return controller_.getFocusSummaryString();
    }

    void setValueAsString(const juce::String&) override {}

private:
    const PianoRollAccessibilityController& controller_;
};

class PianoRollAccessibilityHandler final : public juce::AccessibilityHandler
{
public:
    PianoRollAccessibilityHandler(PianoRollComponent& component,
                                  PianoRollAccessibilityController& controller)
        : juce::AccessibilityHandler(
              component,
              juce::AccessibilityRole::group,
              makeActions(component),
              juce::AccessibilityHandler::Interfaces{
                  std::make_unique<PianoRollValueInterface>(controller)
              })
    {
    }

    juce::String getTitle() const override
    {
        return TR("titlebar.pitch_editor");
    }

    juce::String getHelp() const override
    {
        return TR("a11y.help_short");
    }

private:
    static juce::AccessibilityActions makeActions(PianoRollComponent& component)
    {
        juce::AccessibilityActions actions;
        actions.addAction(juce::AccessibilityActionType::focus, [&component]
        {
            component.grabKeyboardFocus();
        });
        return actions;
    }
};

float stepInScale(float currentMidi, int stepDirection, ScaleMode mode, int rootNote, int referenceHz)
{
    if (mode == ScaleMode::Chromatic || mode == ScaleMode::None || stepDirection == 0)
        return currentMidi + static_cast<float>(stepDirection);

    const float refOffset = ScaleUtils::getReferenceOffsetSemitones(referenceHz);
    const int currentNearest = static_cast<int>(std::lround(currentMidi - refOffset));
    const float fractionalRemainder = (currentMidi - refOffset) - static_cast<float>(currentNearest);

    const int sign = stepDirection > 0 ? 1 : -1;
    int remainingSteps = std::abs(stepDirection);
    int candidate = currentNearest;

    for (int guard = 0; guard < 48 && remainingSteps > 0; ++guard)
    {
        candidate += sign;
        if (ScaleUtils::isPitchClassInScale(mode, candidate, rootNote))
            --remainingSteps;
    }

    return static_cast<float>(candidate) + fractionalRemainder + refOffset;
}

std::vector<breathnotes::Placement> collectDrawnBreathNotes(const Project& project)
{
    std::vector<breathnotes::Placement> out;
    for (const auto& placement : breathnotes::place(project, breathnotes::Layout::committed))
    {
        if (placement.drawn && placement.breath)
            out.push_back(placement);
    }
    return out;
}

float breathGainDbByKey(const Project& project, int key)
{
    const auto placements = breathnotes::place(project, breathnotes::Layout::committed);
    if (const auto* placement = breathnotes::find(placements, key))
        return breathnotes::gainDb(project.getAudioData(), *placement);
    return 0.0f;
}
} // namespace

PianoRollAccessibilityController::PianoRollAccessibilityController(PianoRollComponent& owner)
    : owner_(owner)
{
}

PianoRollAccessibilityController::~PianoRollAccessibilityController()
{
    stopTimer();
}

std::unique_ptr<juce::AccessibilityHandler>
PianoRollAccessibilityController::createAccessibilityHandler()
{
    return std::make_unique<PianoRollAccessibilityHandler>(owner_, *this);
}

void PianoRollAccessibilityController::announce(const juce::String& message, bool interrupt) const
{
    ScreenReaderAnnouncer::announce(owner_, message, interrupt);
}

void PianoRollAccessibilityController::onProjectChanged()
{
    stopTimer();
    pendingKind_ = PendingKind::None;
    pendingProject_ = nullptr;
    pendingVocalStartFrames_.clear();
    pendingOldMidis_.clear();
    pendingOldParams_.clear();
    pendingPolySelection_.clear();
    pendingPolySemitoneDelta_ = 0.0f;
    pendingPolyTargetGainDb_ = 0.0f;

    vocalAnchorIndex_ = -1;
    vocalFocusIndex_ = -1;
    polyAnchorOrderIndex_ = -1;
    polyFocusOrderIndex_ = -1;
    focusedBreathKey_ = -1;
    focusedChordIndex_ = -1;
    chordNavigationMode_ = false;
}

void PianoRollAccessibilityController::timerCallback()
{
    flushPendingCommit();
}

void PianoRollAccessibilityController::flushPendingCommit()
{
    stopTimer();

    if (pendingKind_ == PendingKind::None)
        return;

    const auto kind = pendingKind_;
    Project* proj = pendingProject_;
    pendingKind_ = PendingKind::None;
    pendingProject_ = nullptr;

    if (proj == nullptr || proj != owner_.getProject())
    {
        pendingVocalStartFrames_.clear();
        pendingOldMidis_.clear();
        pendingOldParams_.clear();
        pendingPolySelection_.clear();
        pendingPolySemitoneDelta_ = 0.0f;
        pendingPolyTargetGainDb_ = 0.0f;
        return;
    }

    if (kind == PendingKind::VocalMidiNudge || kind == PendingKind::VocalPitchTool)
    {
        std::vector<Note*> notes;
        std::vector<float> matchedOldMidis;
        std::vector<TransformParams> matchedOldParams;
        notes.reserve(pendingVocalStartFrames_.size());

        for (size_t i = 0; i < pendingVocalStartFrames_.size(); ++i)
        {
            const int startFrame = pendingVocalStartFrames_[i];
            Note* matched = nullptr;
            for (auto& n : proj->getNotes())
            {
                if (!n.isRest() && n.getStartFrame() == startFrame)
                {
                    matched = &n;
                    break;
                }
            }
            if (matched != nullptr)
            {
                notes.push_back(matched);
                if (kind == PendingKind::VocalMidiNudge && i < pendingOldMidis_.size())
                    matchedOldMidis.push_back(pendingOldMidis_[i]);
                else if (kind == PendingKind::VocalPitchTool && i < pendingOldParams_.size())
                    matchedOldParams.push_back(pendingOldParams_[i]);
            }
        }

        if (!notes.empty())
        {
            int dirtyStart = std::numeric_limits<int>::max();
            int dirtyEnd = std::numeric_limits<int>::min();
            for (auto* note : notes)
            {
                note->markDirty();
                note->markSynthDirty();
                dirtyStart = std::min(dirtyStart, note->getStartFrame());
                dirtyEnd = std::max(dirtyEnd, note->getEndFrame());
            }

            PitchCurveProcessor::rebuildBaseFromNotes(*proj);
            owner_.invalidateBasePitchCache();
            proj->markNoteEditDirtyRange(dirtyStart, dirtyEnd);

            if (owner_.undoManager != nullptr)
            {
                if (kind == PendingKind::VocalMidiNudge &&
                    matchedOldMidis.size() == notes.size())
                {
                    std::vector<float> newMidis;
                    newMidis.reserve(notes.size());
                    bool anyChanged = false;
                    for (size_t i = 0; i < notes.size(); ++i)
                    {
                        newMidis.push_back(notes[i]->getMidiNote());
                        if (std::abs(newMidis[i] - matchedOldMidis[i]) > 1.0e-5f)
                            anyChanged = true;
                    }

                    if (anyChanged)
                    {
                        auto action = std::make_unique<MultiNoteMidiNudgeAction>(
                            notes, matchedOldMidis, newMidis,
                            [proj, dirtyStart, dirtyEnd](const std::vector<Note*>& changedNotes)
                            {
                                PitchCurveProcessor::rebuildBaseFromNotes(*proj);
                                for (auto* n : changedNotes)
                                    if (n)
                                        n->markSynthDirty();
                                proj->markNoteEditDirtyRange(dirtyStart, dirtyEnd);
                            });
                        owner_.undoManager->addAction(std::move(action));
                    }
                }
                else if (kind == PendingKind::VocalPitchTool &&
                         matchedOldParams.size() == notes.size())
                {
                    std::vector<TransformParams> newParams;
                    newParams.reserve(notes.size());
                    bool anyChanged = false;
                    for (size_t i = 0; i < notes.size(); ++i)
                    {
                        newParams.push_back(TransformParams::fromNote(*notes[i]));
                        if (newParams[i] != matchedOldParams[i])
                            anyChanged = true;
                    }

                    if (anyChanged)
                    {
                        auto action = std::make_unique<PitchToolAction>(
                            proj, notes, matchedOldParams, newParams, nullptr);
                        owner_.undoManager->addAction(std::move(action));
                    }
                }
            }

            if (owner_.onNoteDragAuditionFinished)
                owner_.onNoteDragAuditionFinished();
            if (owner_.onPitchEdited)
                owner_.onPitchEdited();
            if (owner_.onPitchEditFinished)
                owner_.onPitchEditFinished();
            owner_.repaint();
        }
        else if (!pendingVocalStartFrames_.empty())
        {
            // Fallback: if start frames changed before flush, still mark synth dirty
            // and notify listeners so audio resynthesis is never silently skipped.
            int dirtyStart = std::numeric_limits<int>::max();
            int dirtyEnd = std::numeric_limits<int>::min();
            for (auto& n : proj->getNotes())
            {
                if (!n.isRest())
                {
                    n.markDirty();
                    n.markSynthDirty();
                    dirtyStart = std::min(dirtyStart, n.getStartFrame());
                    dirtyEnd = std::max(dirtyEnd, n.getEndFrame());
                }
            }
            PitchCurveProcessor::rebuildBaseFromNotes(*proj);
            owner_.invalidateBasePitchCache();
            if (dirtyStart <= dirtyEnd)
                proj->markNoteEditDirtyRange(dirtyStart, dirtyEnd);
            if (owner_.onNoteDragAuditionFinished)
                owner_.onNoteDragAuditionFinished();
            if (owner_.onPitchEdited)
                owner_.onPitchEdited();
            if (owner_.onPitchEditFinished)
                owner_.onPitchEditFinished();
            owner_.repaint();
        }

        pendingVocalStartFrames_.clear();
        pendingOldMidis_.clear();
        pendingOldParams_.clear();
        return;
    }

    if (kind == PendingKind::PolyPitchShift && owner_.isPolyphonicActive())
    {
        auto& layer = owner_.getPolyphonicLayer();
        const float delta = pendingPolySemitoneDelta_;
        const auto targetSelection = std::move(pendingPolySelection_);
        pendingPolySelection_.clear();
        pendingPolySemitoneDelta_ = 0.0f;
        layer.endPreview();
        if (std::abs(delta) > 1.0e-5f &&
            !targetSelection.empty() &&
            layer.getSelection() == targetSelection)
        {
            const bool isFine = std::abs(delta - std::round(delta)) > 1.0e-4f;
            layer.shiftSelectionSemitones(delta, isFine ? "Detune Notes" : "Transpose Notes");
        }
        if (owner_.onPolyphonicDragFinished)
            owner_.onPolyphonicDragFinished();
        owner_.repaint();
        return;
    }

    if (kind == PendingKind::PolyGain && owner_.isPolyphonicActive())
    {
        auto& layer = owner_.getPolyphonicLayer();
        const float targetDb = pendingPolyTargetGainDb_;
        const auto targetSelection = std::move(pendingPolySelection_);
        pendingPolySelection_.clear();
        pendingPolyTargetGainDb_ = 0.0f;
        layer.endPreview();
        if (!targetSelection.empty() && layer.getSelection() == targetSelection)
            layer.setSelectionGainDb(targetDb);
        if (owner_.onPolyphonicDragFinished)
            owner_.onPolyphonicDragFinished();
        owner_.repaint();
    }
}

void PianoRollAccessibilityController::beginVocalMidiCoalesce(const std::vector<Note*>& notes)
{
    if (pendingKind_ == PendingKind::VocalMidiNudge &&
        pendingProject_ == owner_.getProject() &&
        pendingVocalStartFrames_.size() == notes.size())
    {
        bool sameNotes = true;
        for (size_t i = 0; i < notes.size(); ++i)
        {
            if (notes[i]->getStartFrame() != pendingVocalStartFrames_[i])
            {
                sameNotes = false;
                break;
            }
        }
        if (sameNotes)
            return;
    }

    flushPendingCommit();
    pendingKind_ = PendingKind::VocalMidiNudge;
    pendingProject_ = owner_.getProject();
    pendingVocalStartFrames_.clear();
    pendingOldMidis_.clear();
    for (const auto* n : notes)
    {
        pendingVocalStartFrames_.push_back(n->getStartFrame());
        pendingOldMidis_.push_back(n->getMidiNote());
    }
}

void PianoRollAccessibilityController::beginVocalToolCoalesce(const std::vector<Note*>& notes)
{
    if (pendingKind_ == PendingKind::VocalPitchTool &&
        pendingProject_ == owner_.getProject() &&
        pendingVocalStartFrames_.size() == notes.size())
    {
        bool sameNotes = true;
        for (size_t i = 0; i < notes.size(); ++i)
        {
            if (notes[i]->getStartFrame() != pendingVocalStartFrames_[i])
            {
                sameNotes = false;
                break;
            }
        }
        if (sameNotes)
            return;
    }

    flushPendingCommit();
    pendingKind_ = PendingKind::VocalPitchTool;
    pendingProject_ = owner_.getProject();
    pendingVocalStartFrames_.clear();
    pendingOldParams_.clear();
    for (const auto* n : notes)
    {
        pendingVocalStartFrames_.push_back(n->getStartFrame());
        pendingOldParams_.push_back(TransformParams::fromNote(*n));
    }
}

std::vector<Note*> PianoRollAccessibilityController::getOrderedVocalNotes() const
{
    std::vector<Note*> notes;
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return notes;

    for (auto& note : proj->getNotes())
    {
        if (!note.isRest())
            notes.push_back(&note);
    }

    std::stable_sort(notes.begin(), notes.end(),
                     [](const Note* a, const Note* b)
                     {
                         if (a->getStartFrame() != b->getStartFrame())
                             return a->getStartFrame() < b->getStartFrame();
                         return a->getAdjustedMidiNote() < b->getAdjustedMidiNote();
                     });
    return notes;
}

int PianoRollAccessibilityController::findFocusedVocalIndex(const std::vector<Note*>& ordered) const
{
    if (ordered.empty())
        return -1;

    if (vocalFocusIndex_ >= 0 && vocalFocusIndex_ < static_cast<int>(ordered.size()) &&
        ordered[static_cast<size_t>(vocalFocusIndex_)]->isSelected())
    {
        return vocalFocusIndex_;
    }

    for (size_t i = 0; i < ordered.size(); ++i)
    {
        if (ordered[i]->isSelected())
            return static_cast<int>(i);
    }
    return -1;
}

void PianoRollAccessibilityController::ensureNoteVisibleInViewport(double startSeconds,
                                                                   double endSeconds,
                                                                   float midi)
{
    const float pps = owner_.getPixelsPerSecond();
    const int visibleWidth = owner_.getVisibleContentWidth();
    if (pps > 0.0f && visibleWidth > 0)
    {
        const double noteLeftX = startSeconds * pps;
        const double noteRightX = endSeconds * pps;
        const double viewLeft = owner_.getScrollX();
        const double viewRight = viewLeft + static_cast<double>(visibleWidth);
        const double margin = std::min(60.0, static_cast<double>(visibleWidth) * 0.15);

        if (noteLeftX < viewLeft + margin || noteRightX > viewRight - margin)
        {
            const double noteCenter = 0.5 * (noteLeftX + noteRightX);
            owner_.setScrollX(noteCenter - static_cast<double>(visibleWidth) * 0.5);
            if (owner_.onScrollChanged)
                owner_.onScrollChanged(owner_.getScrollX());
        }
    }

    const int visibleHeight = owner_.getVisibleContentHeight();
    const float noteY = owner_.midiToY(midi);
    if (visibleHeight > 0)
    {
        const double viewTop = owner_.getScrollY();
        const double viewBottom = viewTop + static_cast<double>(visibleHeight);
        const double marginY = std::min(40.0, static_cast<double>(visibleHeight) * 0.15);
        if (noteY < viewTop + marginY || noteY + owner_.getPixelsPerSemitone() > viewBottom - marginY)
            owner_.centerOnPitchRange(midi - 2.0f, midi + 2.0f);
    }
}

juce::String PianoRollAccessibilityController::formatProjectSeconds(double projectSeconds) const
{
    const double timelineSec = owner_.projectToTimeline(projectSeconds);
    const double beatGridSec = owner_.coordMapper != nullptr
                                   ? owner_.coordMapper->projectToBeatGrid(projectSeconds)
                                   : timelineSec;
    return MusicalSpeechFormatter::formatTimelinePosition(
        owner_.timelineDisplayMode,
        timelineSec,
        beatGridSec,
        owner_.timelineTempoBpm,
        owner_.timelineBeatNumerator,
        owner_.timelineBeatDenominator);
}

juce::String PianoRollAccessibilityController::propertyName(PropertyMode mode) const
{
    switch (mode)
    {
        case PropertyMode::Pitch:           return TR("param.pitch");
        case PropertyMode::FinePitch:       return TR("handle.fine_pitch");
        case PropertyMode::NoteStart:       return TR("a11y.prop.note_start");
        case PropertyMode::NoteEnd:         return TR("a11y.prop.note_end");
        case PropertyMode::NoteDuration:    return TR("a11y.prop.note_duration");
        case PropertyMode::PitchDrift:      return TR("handle.pitch_drift");
        case PropertyMode::Vibrato:         return TR("handle.vibrato");
        case PropertyMode::Formant:         return TR("handle.formant");
        case PropertyMode::Amplitude:       return TR("handle.amplitude");
        case PropertyMode::SibilantBalance: return TR("handle.sibilant_balance");
        case PropertyMode::TiltLeft:        return TR("handle.tilt_left");
        case PropertyMode::TiltRight:       return TR("handle.tilt_right");
        case PropertyMode::SmoothLeft:      return TR("a11y.prop.smooth_left");
        case PropertyMode::SmoothRight:     return TR("a11y.prop.smooth_right");
    }
    return TR("param.pitch");
}

std::vector<PianoRollAccessibilityController::PropertyMode>
PianoRollAccessibilityController::availableProperties() const
{
    if (breathNavigationMode_ && focusedBreathKey_ >= 0 && !owner_.isPolyphonicActive())
        return { PropertyMode::Amplitude };

    if (owner_.isPolyphonicActive())
    {
        return {
            PropertyMode::Pitch,
            PropertyMode::FinePitch,
            PropertyMode::NoteStart,
            PropertyMode::NoteEnd,
            PropertyMode::NoteDuration,
            PropertyMode::Amplitude
        };
    }

    return {
        PropertyMode::Pitch,
        PropertyMode::FinePitch,
        PropertyMode::NoteStart,
        PropertyMode::NoteEnd,
        PropertyMode::NoteDuration,
        PropertyMode::PitchDrift,
        PropertyMode::Vibrato,
        PropertyMode::Formant,
        PropertyMode::Amplitude,
        PropertyMode::SibilantBalance,
        PropertyMode::TiltLeft,
        PropertyMode::TiltRight,
        PropertyMode::SmoothLeft,
        PropertyMode::SmoothRight
    };
}

juce::String PianoRollAccessibilityController::currentPropertyValueString(PropertyMode mode) const
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return TR("a11y.no_project");

    const int refHz = proj->getPitchReferenceHz();

    if (breathNavigationMode_ && focusedBreathKey_ >= 0 && !owner_.isPolyphonicActive())
    {
        return MusicalSpeechFormatter::formatDecibels(
            breathGainDbByKey(*proj, focusedBreathKey_));
    }

    if (owner_.isPolyphonicActive())
    {
        const auto& layer = owner_.getPolyphonicLayer();
        const auto& sel = layer.getSelection();
        if (sel.empty())
            return TR("param.no_selection");

        const auto ordered = layer.getOrderedNotesForNavigation();
        int primaryKey = *sel.begin();
        if (polyFocusOrderIndex_ >= 0 && polyFocusOrderIndex_ < static_cast<int>(ordered.size()) &&
            sel.count(ordered[static_cast<size_t>(polyFocusOrderIndex_)].key) > 0)
        {
            primaryKey = ordered[static_cast<size_t>(polyFocusOrderIndex_)].key;
        }
        const auto info = layer.getNoteInfo(primaryKey);
        if (!info)
            return TR("param.no_selection");

        const float previewShift = (pendingKind_ == PendingKind::PolyPitchShift)
                                       ? pendingPolySemitoneDelta_
                                       : 0.0f;

        switch (mode)
        {
            case PropertyMode::Pitch:
            case PropertyMode::FinePitch:
                return MusicalSpeechFormatter::formatPitchAndCents(info->midi + previewShift, refHz);
            case PropertyMode::NoteStart:
                return formatProjectSeconds(info->startSeconds);
            case PropertyMode::NoteEnd:
                return formatProjectSeconds(info->endSeconds);
            case PropertyMode::NoteDuration:
                return MusicalSpeechFormatter::formatDuration(info->endSeconds - info->startSeconds);
            case PropertyMode::Amplitude:
                return MusicalSpeechFormatter::formatDecibels(
                    pendingKind_ == PendingKind::PolyGain ? pendingPolyTargetGainDb_ : info->gainDb);
            default:
                return MusicalSpeechFormatter::formatPitchAndCents(info->midi + previewShift, refHz);
        }
    }

    const auto ordered = getOrderedVocalNotes();
    const int idx = findFocusedVocalIndex(ordered);
    if (idx < 0 || idx >= static_cast<int>(ordered.size()))
        return TR("param.no_selection");

    const Note* note = ordered[static_cast<size_t>(idx)];
    const double startSec = framesToSeconds(note->getStartFrame());
    const double endSec = framesToSeconds(note->getEndFrame());

    switch (mode)
    {
        case PropertyMode::Pitch:
        case PropertyMode::FinePitch:
            return MusicalSpeechFormatter::formatPitchAndCents(note->getAdjustedMidiNote(), refHz);
        case PropertyMode::NoteStart:
            return formatProjectSeconds(startSec);
        case PropertyMode::NoteEnd:
            return formatProjectSeconds(endSec);
        case PropertyMode::NoteDuration:
            return MusicalSpeechFormatter::formatDuration(endSec - startSec);
        case PropertyMode::PitchDrift:
            return MusicalSpeechFormatter::formatPercent(note->getPitchDrift());
        case PropertyMode::Vibrato:
            return MusicalSpeechFormatter::formatPercent(note->getVibrato());
        case PropertyMode::Formant:
            return MusicalSpeechFormatter::formatSemitones(note->getFormantShift(), 1);
        case PropertyMode::Amplitude:
            return MusicalSpeechFormatter::formatDecibels(note->getVolumeDb());
        case PropertyMode::SibilantBalance:
            return MusicalSpeechFormatter::formatPercent(note->getSibilantBalance(), true);
        case PropertyMode::TiltLeft:
            return MusicalSpeechFormatter::formatSemitones(note->getTiltLeft(), 2);
        case PropertyMode::TiltRight:
            return MusicalSpeechFormatter::formatSemitones(note->getTiltRight(), 2);
        case PropertyMode::SmoothLeft:
            return TR("a11y.frames").replace("{count}", juce::String(note->getSmoothLeftFrames()));
        case PropertyMode::SmoothRight:
            return TR("a11y.frames").replace("{count}", juce::String(note->getSmoothRightFrames()));
    }
    return {};
}

juce::String PianoRollAccessibilityController::getFocusSummaryString() const
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return TR("a11y.no_audio");

    const int refHz = proj->getPitchReferenceHz();
    if (owner_.isPolyphonicActive())
    {
        const auto ordered = owner_.getPolyphonicLayer().getOrderedNotesForNavigation();
        const auto& sel = owner_.getPolyphonicLayer().getSelection();
        if (ordered.empty())
            return TR("a11y.poly_mode_empty");
        if (sel.empty())
            return TR("a11y.poly_mode_none_selected").replace("{count}", juce::String(ordered.size()));

        const auto info = owner_.getPolyphonicLayer().getNoteInfo(*sel.begin());
        if (!info)
            return TR("a11y.poly_mode");
        return MusicalSpeechFormatter::formatPitchAndCents(info->midi, refHz) +
               ", " + propertyName(activeProperty_);
    }

    const auto ordered = getOrderedVocalNotes();
    if (ordered.empty())
        return TR("a11y.vocal_mode_empty");

    const int idx = findFocusedVocalIndex(ordered);
    if (idx < 0)
        return TR("a11y.vocal_mode_none_selected").replace("{count}", juce::String(ordered.size()));

    const Note* note = ordered[static_cast<size_t>(idx)];
    return TR("a11y.note_of")
               .replace("{index}", juce::String(idx + 1))
               .replace("{total}", juce::String(ordered.size())) + ", " +
           MusicalSpeechFormatter::formatPitchAndCents(note->getAdjustedMidiNote(), refHz) +
           ", " + propertyName(activeProperty_);
}

bool PianoRollAccessibilityController::handleKeyPress(const juce::KeyPress& key)
{
    if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr)
        return false;

    const auto mods = key.getModifiers();
    const bool ctrl = mods.isCommandDown() || mods.isCtrlDown();
    const bool alt = mods.isAltDown();
    const bool shift = mods.isShiftDown();
    const int keyCode = key.getKeyCode();
    const juce::juce_wchar textChar = static_cast<juce::juce_wchar>(
        juce::CharacterFunctions::toUpperCase(key.getTextCharacter()));

    // Landmark focus cycle (F6 / Shift+F6)
    if (keyCode == juce::KeyPress::F6Key && !ctrl && !alt)
    {
        flushPendingCommit();
        if (onCycleLandmarkFocus)
        {
            onCycleLandmarkFocus(shift);
            return true;
        }
    }

    // Help shortcut (F1 or Ctrl+/ or unmodified H)
    if ((keyCode == juce::KeyPress::F1Key && !ctrl && !alt) ||
        (ctrl && !alt && (textChar == '/' || textChar == '?')) ||
        (!ctrl && !alt && !shift && (textChar == 'H' || keyCode == 'H' || keyCode == 'h')))
    {
        speakShortcutHelp();
        return true;
    }

    // Context / Restore menu (Shift+F10, Applications key 0x5D, or Ctrl+R)
    if ((!ctrl && !alt && shift && keyCode == juce::KeyPress::F10Key) ||
        (!ctrl && !alt && keyCode == 0x5D) ||
        (ctrl && !alt && !shift && (keyCode == 'R' || keyCode == 'r')))
    {
        flushPendingCommit();
        return openRestoreContextMenu();
    }

    // Ctrl-based navigation & fine-pitch aliases (leave standard Ctrl+Z/Y/A/S/O/E/X/C/V untouched!)
    if (ctrl && !alt)
    {
        if (keyCode == juce::KeyPress::homeKey)
        {
            flushPendingCommit();
            return navigateFirstOrLast(false);
        }
        if (keyCode == juce::KeyPress::endKey)
        {
            flushPendingCommit();
            return navigateFirstOrLast(true);
        }
        if (keyCode == juce::KeyPress::pageUpKey)
        {
            flushPendingCommit();
            return stepPlayhead(-1, true);
        }
        if (keyCode == juce::KeyPress::pageDownKey)
        {
            flushPendingCommit();
            return stepPlayhead(1, true);
        }
        if (keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey)
        {
            const int dir = keyCode == juce::KeyPress::upKey ? 1 : -1;
            if (activeProperty_ == PropertyMode::NoteDuration)
            {
                flushPendingCommit();
                return adjustVocalTiming(true, true, dir, shift, false);
            }
            // Alias Ctrl+Up/Down for Fine Pitch (1 cent, or 10 cents with Shift)
            const float cents = shift ? 10.0f : 1.0f;
            if (owner_.isPolyphonicActive())
                return adjustPolyphonicProperty(PropertyMode::FinePitch, dir, shift, !shift);
            return adjustVocalPitchSemitones(static_cast<float>(dir) * (cents / 100.0f), true);
        }
        return false;
    }

    // Alt+1..9, Alt+0 direct property jump + Alt+Arrows boundary/fine-pitch shortcuts
    if (alt && !ctrl)
    {
        if (!shift)
        {
            switch (keyCode)
            {
                case '1': setPropertyMode(PropertyMode::Pitch); return true;
                case '2': setPropertyMode(PropertyMode::FinePitch); return true;
                case '3': setPropertyMode(PropertyMode::NoteStart); return true;
                case '4': setPropertyMode(PropertyMode::NoteEnd); return true;
                case '5': setPropertyMode(PropertyMode::NoteDuration); return true;
                case '6': setPropertyMode(PropertyMode::PitchDrift); return true;
                case '7': setPropertyMode(PropertyMode::Vibrato); return true;
                case '8': setPropertyMode(PropertyMode::Formant); return true;
                case '9': setPropertyMode(PropertyMode::Amplitude); return true;
                case '0': setPropertyMode(PropertyMode::SibilantBalance); return true;
                default: break;
            }
        }

        if (keyCode == juce::KeyPress::leftKey || keyCode == juce::KeyPress::rightKey)
        {
            flushPendingCommit();
            const int dir = keyCode == juce::KeyPress::rightKey ? 1 : -1;
            // Alt+Left/Right = Note Start; Alt+Shift+Left/Right = Note End
            const bool editStart = !shift;
            const bool editEnd = shift;
            if (owner_.isPolyphonicActive())
            {
                return adjustPolyphonicProperty(
                    editStart ? PropertyMode::NoteStart : PropertyMode::NoteEnd, dir, false, false);
            }
            return adjustVocalTiming(editStart, editEnd, dir, false, false);
        }

        if (keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey)
        {
            const int dir = keyCode == juce::KeyPress::upKey ? 1 : -1;
            return adjustActiveProperty(dir, mods);
        }

        return false;
    }

    // Unmodified or Shift-only keys inside the Piano Roll:
    if (keyCode == juce::KeyPress::leftKey || keyCode == juce::KeyPress::rightKey)
    {
        flushPendingCommit();
        const int dir = keyCode == juce::KeyPress::rightKey ? 1 : -1;
        if (chordNavigationMode_ && owner_.isPolyphonicActive() && owner_.isChordLaneVisible())
            return navigateChords(dir);
        if (breathNavigationMode_ && !owner_.isPolyphonicActive() && !shift)
            return navigateBreaths(dir);
        return navigateNotes(dir, shift);
    }

    if (keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey)
    {
        const int dir = keyCode == juce::KeyPress::upKey ? 1 : -1;
        return adjustActiveProperty(dir, mods);
    }

    if (keyCode == juce::KeyPress::pageUpKey || keyCode == juce::KeyPress::pageDownKey)
    {
        flushPendingCommit();
        const int dir = keyCode == juce::KeyPress::pageDownKey ? 1 : -1;
        return stepPlayhead(dir, shift);
    }

    if (keyCode == juce::KeyPress::returnKey)
    {
        flushPendingCommit();
        if (chordNavigationMode_ && owner_.isPolyphonicActive() && owner_.isChordLaneVisible())
            return activateFocusedChordEditor();
        return auditionSelectedNote();
    }

    if (keyCode == juce::KeyPress::deleteKey || keyCode == juce::KeyPress::backspaceKey)
    {
        flushPendingCommit();
        if (owner_.isPolyphonicActive())
        {
            auto& layer = owner_.getPolyphonicLayer();
            if (layer.getSelection().empty())
            {
                announce(TR("param.no_selection"));
                return true;
            }
            layer.toggleMuteSelection();
            owner_.repaint();
            if (layer.isAssignmentMode())
            {
                announce(TR("a11y.deactivated_notes"));
            }
            else if (!layer.getSelection().empty())
            {
                const auto info = layer.getNoteInfo(*layer.getSelection().begin());
                announce(info && info->muted ? TR("a11y.muted") : TR("a11y.unmuted"));
            }
            else
            {
                announce(TR("a11y.deleted_copy"));
            }
            return true;
        }
        return false;
    }

    // Character-based shortcuts
    const juce::juce_wchar rawChar = key.getTextCharacter();
    if (rawChar == '[' || rawChar == '{')
    {
        flushPendingCommit();
        return stepPlayhead(-1, shift || rawChar == '{');
    }
    if (rawChar == ']' || rawChar == '}')
    {
        flushPendingCommit();
        return stepPlayhead(1, shift || rawChar == '}');
    }
    if (rawChar == ',' || rawChar == '<')
    {
        flushPendingCommit();
        cycleProperty(-1);
        return true;
    }
    if (rawChar == '.' || rawChar == '>')
    {
        flushPendingCommit();
        cycleProperty(1);
        return true;
    }

    switch (textChar)
    {
        case 'S':
            speakSelectedPitchAndCents();
            return true;

        case 'F':
            flushPendingCommit();
            setPropertyMode(activeProperty_ == PropertyMode::FinePitch
                                ? PropertyMode::Pitch
                                : PropertyMode::FinePitch);
            return true;

        case 'I':
            speakFullNoteInspector();
            return true;

        case 'T':
            speakTimelineStatus();
            return true;

        case 'P':
            flushPendingCommit();
            if (shift)
            {
                autoPreviewOnNavigate_ = !autoPreviewOnNavigate_;
                announce(autoPreviewOnNavigate_ ? TR("a11y.auto_preview_on")
                                                : TR("a11y.auto_preview_off"));
                return true;
            }
            return auditionSelectedNote();

        case 'G':
            flushPendingCommit();
            return shift ? selectNoteAtPlayhead() : movePlayheadToSelectedNote();

        case 'Q':
            flushPendingCommit();
            if (shift)
            {
                if (onRequestPitchMacroPopup && !owner_.isPolyphonicActive())
                {
                    onRequestPitchMacroPopup();
                    announce(TR("tooltip.quantize_macro"));
                    return true;
                }
                return false;
            }
            return quickSnapSelectedNotes();

        case 'K':
            flushPendingCommit();
            return splitOrMergeSelectedNotes(shift);

        case 'R':
            flushPendingCommit();
            return resetSelectedNotes(shift);

        case 'B':
            flushPendingCommit();
            if (owner_.isPolyphonicActive() && owner_.isPolyphonicAssignmentMode())
            {
                announce(TR("a11y.candidates_included"));
                return true;
            }
            breathNavigationMode_ = !breathNavigationMode_;
            focusedBreathKey_ = -1;
            if (!breathNavigationMode_ && activeProperty_ == PropertyMode::Amplitude)
                activeProperty_ = PropertyMode::Pitch;
            announce(breathNavigationMode_ ? TR("a11y.breath_mode_on")
                                           : TR("a11y.breath_mode_off"));
            return true;

        case 'C':
            flushPendingCommit();
            if (owner_.isPolyphonicActive() && owner_.isChordLaneVisible())
            {
                chordNavigationMode_ = !chordNavigationMode_;
                focusedChordIndex_ = -1;
                announce(chordNavigationMode_ ? TR("a11y.chord_mode_on")
                                              : TR("a11y.chord_mode_off"));
                return true;
            }
            return false;

        default:
            break;
    }

    return false;
}

bool PianoRollAccessibilityController::navigateNotes(int direction, bool extendSelection)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
    {
        announce(TR("a11y.no_audio"));
        return true;
    }

    const int refHz = proj->getPitchReferenceHz();

    // Polyphonic mode navigation
    if (owner_.isPolyphonicActive())
    {
        auto& layer = owner_.getPolyphonicLayer();
        const auto ordered = layer.getOrderedNotesForNavigation();
        if (ordered.empty())
        {
            announce(TR("a11y.no_notes"));
            return true;
        }

        const auto& currentSel = layer.getSelection();
        int curIdx = polyFocusOrderIndex_;
        if (curIdx < 0 || curIdx >= static_cast<int>(ordered.size()) ||
            currentSel.count(ordered[static_cast<size_t>(curIdx)].key) == 0)
        {
            curIdx = -1;
            if (!currentSel.empty())
            {
                for (size_t i = 0; i < ordered.size(); ++i)
                {
                    if (currentSel.count(ordered[i].key) > 0)
                    {
                        curIdx = static_cast<int>(i);
                        break;
                    }
                }
            }
        }

        int nextIdx = 0;
        if (curIdx < 0)
        {
            const double cursor = owner_.getCursorTime();
            if (direction >= 0)
            {
                nextIdx = 0;
                for (size_t i = 0; i < ordered.size(); ++i)
                {
                    if (ordered[i].startSeconds >= cursor - 1.0e-3)
                    {
                        nextIdx = static_cast<int>(i);
                        break;
                    }
                }
            }
            else
            {
                nextIdx = static_cast<int>(ordered.size()) - 1;
                for (int i = static_cast<int>(ordered.size()) - 1; i >= 0; --i)
                {
                    if (ordered[static_cast<size_t>(i)].startSeconds <= cursor + 1.0e-3)
                    {
                        nextIdx = i;
                        break;
                    }
                }
            }
            polyAnchorOrderIndex_ = nextIdx;
        }
        else
        {
            nextIdx = juce::jlimit(0, static_cast<int>(ordered.size()) - 1, curIdx + direction);
        }

        if (!extendSelection || polyAnchorOrderIndex_ < 0 ||
            polyAnchorOrderIndex_ >= static_cast<int>(ordered.size()))
        {
            polyAnchorOrderIndex_ = nextIdx;
            polyFocusOrderIndex_ = nextIdx;
            layer.select(ordered[static_cast<size_t>(nextIdx)].key, false);
        }
        else
        {
            polyFocusOrderIndex_ = nextIdx;
            layer.clearSelection();
            const int lo = std::min(polyAnchorOrderIndex_, polyFocusOrderIndex_);
            const int hi = std::max(polyAnchorOrderIndex_, polyFocusOrderIndex_);
            for (int i = lo; i <= hi; ++i)
                layer.select(ordered[static_cast<size_t>(i)].key, true);
        }

        const auto& target = ordered[static_cast<size_t>(nextIdx)];
        ensureNoteVisibleInViewport(target.startSeconds, target.endSeconds, target.midi);
        owner_.repaint();

        if (autoPreviewOnNavigate_ && !target.muted)
        {
            const int startFrame = std::max(0, secondsToFrames(static_cast<float>(target.startSeconds)));
            const int endFrame = std::max(startFrame + 1, secondsToFrames(static_cast<float>(target.endSeconds)));
            playSingleNoteAutoPreview(startFrame, endFrame);
        }

        juce::String msg = MusicalSpeechFormatter::formatPitchAndCents(target.midi, refHz);
        if (target.muted)
            msg += ", " + TR("a11y.muted");
        if (extendSelection && layer.getSelection().size() > 1)
            msg = TR("a11y.notes_prefix")
                      .replace("{count}", juce::String(layer.getSelection().size()))
                      .replace("{info}", msg);
        announce(msg);
        return true;
    }

    // Vocal mode navigation
    const auto ordered = getOrderedVocalNotes();
    if (ordered.empty())
    {
        announce(TR("a11y.no_notes"));
        return true;
    }

    const int curIdx = findFocusedVocalIndex(ordered);
    int nextIdx = 0;

    if (curIdx < 0)
    {
        const double cursor = owner_.getCursorTime();
        if (direction >= 0)
        {
            nextIdx = 0;
            for (size_t i = 0; i < ordered.size(); ++i)
            {
                if (framesToSeconds(ordered[i]->getStartFrame()) >= cursor - 1.0e-3)
                {
                    nextIdx = static_cast<int>(i);
                    break;
                }
            }
        }
        else
        {
            nextIdx = static_cast<int>(ordered.size()) - 1;
            for (int i = static_cast<int>(ordered.size()) - 1; i >= 0; --i)
            {
                if (framesToSeconds(ordered[static_cast<size_t>(i)]->getStartFrame()) <= cursor + 1.0e-3)
                {
                    nextIdx = i;
                    break;
                }
            }
        }
        vocalAnchorIndex_ = nextIdx;
    }
    else
    {
        nextIdx = juce::jlimit(0, static_cast<int>(ordered.size()) - 1, curIdx + direction);
    }

    proj->deselectAllNotes();
    if (!extendSelection || vocalAnchorIndex_ < 0 ||
        vocalAnchorIndex_ >= static_cast<int>(ordered.size()))
    {
        vocalAnchorIndex_ = nextIdx;
        vocalFocusIndex_ = nextIdx;
        ordered[static_cast<size_t>(nextIdx)]->setSelected(true);
    }
    else
    {
        vocalFocusIndex_ = nextIdx;
        const int lo = std::min(vocalAnchorIndex_, vocalFocusIndex_);
        const int hi = std::max(vocalAnchorIndex_, vocalFocusIndex_);
        for (int i = lo; i <= hi; ++i)
            ordered[static_cast<size_t>(i)]->setSelected(true);
    }

    Note* focusedNote = ordered[static_cast<size_t>(nextIdx)];
    const double startSec = framesToSeconds(focusedNote->getStartFrame());
    const double endSec = framesToSeconds(focusedNote->getEndFrame());
    ensureNoteVisibleInViewport(startSec, endSec, focusedNote->getAdjustedMidiNote());

    owner_.updatePitchToolHandlesFromSelection();
    owner_.updatePreviewButtonBounds();
    if (owner_.onNoteSelected)
        owner_.onNoteSelected(focusedNote);
    owner_.repaint();

    if (autoPreviewOnNavigate_)
        playSingleNoteAutoPreview(focusedNote->getStartFrame(), focusedNote->getEndFrame());

    juce::String msg = MusicalSpeechFormatter::formatPitchAndCents(
        focusedNote->getAdjustedMidiNote(), refHz);
    if (focusedNote->hasLyric())
        msg += ", " + focusedNote->getLyric();
    if (activeProperty_ != PropertyMode::Pitch && activeProperty_ != PropertyMode::FinePitch)
        msg += ", " + propertyName(activeProperty_) + " " + currentPropertyValueString(activeProperty_);
    if (extendSelection)
    {
        const int selCount = std::abs(vocalFocusIndex_ - vocalAnchorIndex_) + 1;
        if (selCount > 1)
            msg = TR("a11y.notes_prefix")
                      .replace("{count}", juce::String(selCount))
                      .replace("{info}", msg);
    }
    announce(msg);
    return true;
}

bool PianoRollAccessibilityController::navigateFirstOrLast(bool toLast)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
    {
        announce(TR("a11y.no_audio"));
        return true;
    }

    const int refHz = proj->getPitchReferenceHz();
    if (owner_.isPolyphonicActive())
    {
        auto& layer = owner_.getPolyphonicLayer();
        const auto ordered = layer.getOrderedNotesForNavigation();
        if (ordered.empty())
        {
            announce(TR("a11y.no_notes"));
            return true;
        }
        const int idx = toLast ? static_cast<int>(ordered.size()) - 1 : 0;
        polyAnchorOrderIndex_ = idx;
        polyFocusOrderIndex_ = idx;
        layer.select(ordered[static_cast<size_t>(idx)].key, false);
        ensureNoteVisibleInViewport(ordered[static_cast<size_t>(idx)].startSeconds,
                                    ordered[static_cast<size_t>(idx)].endSeconds,
                                    ordered[static_cast<size_t>(idx)].midi);
        owner_.repaint();
        if (autoPreviewOnNavigate_ && !ordered[static_cast<size_t>(idx)].muted)
        {
            const int startFrame = std::max(0, secondsToFrames(static_cast<float>(ordered[static_cast<size_t>(idx)].startSeconds)));
            const int endFrame = std::max(startFrame + 1, secondsToFrames(static_cast<float>(ordered[static_cast<size_t>(idx)].endSeconds)));
            playSingleNoteAutoPreview(startFrame, endFrame);
        }
        announce(TR(toLast ? "a11y.last_note" : "a11y.first_note")
                     .replace("{info}",
                              MusicalSpeechFormatter::formatPitchAndCents(
                                  ordered[static_cast<size_t>(idx)].midi, refHz)));
        return true;
    }

    const auto ordered = getOrderedVocalNotes();
    if (ordered.empty())
    {
        announce(TR("a11y.no_notes"));
        return true;
    }

    const int idx = toLast ? static_cast<int>(ordered.size()) - 1 : 0;
    proj->deselectAllNotes();
    vocalAnchorIndex_ = idx;
    vocalFocusIndex_ = idx;
    Note* note = ordered[static_cast<size_t>(idx)];
    note->setSelected(true);
    ensureNoteVisibleInViewport(framesToSeconds(note->getStartFrame()),
                                framesToSeconds(note->getEndFrame()),
                                note->getAdjustedMidiNote());
    owner_.updatePitchToolHandlesFromSelection();
    owner_.updatePreviewButtonBounds();
    if (owner_.onNoteSelected)
        owner_.onNoteSelected(note);
    owner_.repaint();

    if (autoPreviewOnNavigate_)
        playSingleNoteAutoPreview(note->getStartFrame(), note->getEndFrame());

    announce(TR(toLast ? "a11y.last_note" : "a11y.first_note")
                 .replace("{info}",
                          MusicalSpeechFormatter::formatPitchAndCents(note->getAdjustedMidiNote(), refHz)));
    return true;
}

bool PianoRollAccessibilityController::navigateBreaths(int direction)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    const auto breaths = collectDrawnBreathNotes(*proj);
    if (breaths.empty())
    {
        announce(TR("a11y.no_breaths"));
        return true;
    }

    int curIdx = -1;
    for (size_t i = 0; i < breaths.size(); ++i)
    {
        if (breaths[i].key() == focusedBreathKey_)
        {
            curIdx = static_cast<int>(i);
            break;
        }
    }

    int nextIdx = 0;
    if (curIdx < 0)
        nextIdx = direction >= 0 ? 0 : static_cast<int>(breaths.size()) - 1;
    else
        nextIdx = juce::jlimit(0, static_cast<int>(breaths.size()) - 1, curIdx + direction);

    const auto& breath = breaths[static_cast<size_t>(nextIdx)];
    focusedBreathKey_ = breath.key();
    activeProperty_ = PropertyMode::Amplitude;

    const double startSec = framesToSeconds(breath.left);
    const double endSec = framesToSeconds(breath.right);
    const float midi = breath.anchor != nullptr ? breath.anchor->getAdjustedMidiNote() : 60.0f;
    ensureNoteVisibleInViewport(startSec, endSec, midi);

    const float db = breathnotes::gainDb(proj->getAudioData(), breath);
    announce(TR("a11y.breath_of")
                 .replace("{index}", juce::String(nextIdx + 1))
                 .replace("{total}", juce::String(breaths.size()))
                 .replace("{gain}", MusicalSpeechFormatter::formatDecibels(db))
                 .replace("{time}", formatProjectSeconds(startSec)));
    return true;
}

bool PianoRollAccessibilityController::navigateChords(int direction)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr || owner_.chordLane == nullptr)
        return false;

    const auto& spans = owner_.chordLane->getChords(owner_.getChordGrid());
    if (spans.empty())
    {
        announce(TR("a11y.no_chords"));
        return true;
    }

    int nextIdx = 0;
    if (focusedChordIndex_ < 0 || focusedChordIndex_ >= static_cast<int>(spans.size()))
        nextIdx = direction >= 0 ? 0 : static_cast<int>(spans.size()) - 1;
    else
        nextIdx = juce::jlimit(0, static_cast<int>(spans.size()) - 1, focusedChordIndex_ + direction);

    focusedChordIndex_ = nextIdx;
    const auto& span = spans[static_cast<size_t>(nextIdx)];
    const double startSec = std::isfinite(span.startSeconds) ? span.startSeconds : 0.0;
    const double endSec = std::isfinite(span.endSeconds) ? span.endSeconds : (startSec + 1.0);
    ensureNoteVisibleInViewport(startSec, endSec, 60.0f);

    const juce::String chordLabel = polyphonic::chordName(span.chord, owner_.chordLane->prefersFlats());
    announce(TR("a11y.chord_item")
                 .replace("{chord}", chordLabel.isEmpty() ? TR("a11y.chord_none") : chordLabel)
                 .replace("{time}", formatProjectSeconds(startSec)));
    return true;
}

bool PianoRollAccessibilityController::activateFocusedChordEditor()
{
    auto* proj = owner_.getProject();
    if (proj == nullptr || owner_.chordLane == nullptr)
        return false;

    const auto& spans = owner_.chordLane->getChords(owner_.getChordGrid());
    if (spans.empty())
    {
        announce(TR("a11y.no_chords_to_edit"));
        return true;
    }
    if (owner_.chordLane->showsHostChords())
    {
        announce(TR("a11y.host_chords_readonly"));
        return true;
    }

    const int idx = juce::jlimit(0, static_cast<int>(spans.size()) - 1,
                                 focusedChordIndex_ < 0 ? 0 : focusedChordIndex_);
    focusedChordIndex_ = idx;
    const auto& span = spans[static_cast<size_t>(idx)];
    const double startSec = std::isfinite(span.startSeconds) ? span.startSeconds : 0.0;
    const double endSec = std::isfinite(span.endSeconds) ? span.endSeconds : (startSec + 1.0);
    const double midTime = 0.5 * (startSec + endSec);
    owner_.showChordEditor(midTime);
    announce(TR("a11y.edit_chord_prompt"));
    return true;
}

bool PianoRollAccessibilityController::stepPlayhead(int direction, bool fullBar)
{
    double stepSeconds = 0.1;
    if (owner_.timelineDisplayMode == TimelineDisplayMode::Beats)
    {
        stepSeconds = fullBar ? owner_.getTimelineBarSeconds()
                              : owner_.getTimelineGridSeconds();
        if (stepSeconds <= 1.0e-4)
            stepSeconds = 0.25;
    }
    else
    {
        stepSeconds = fullBar ? 1.0 : 0.1;
    }

    const double minTime = owner_.getTimelineStart();
    const double maxTime = std::max(minTime, owner_.getTimelineDuration());
    double targetTime = owner_.getCursorTime() + static_cast<double>(direction) * stepSeconds;
    if (owner_.timelineDisplayMode == TimelineDisplayMode::Beats && owner_.coordMapper != nullptr)
    {
        targetTime = owner_.coordMapper->snapProjectTimeToTimelineGrid(targetTime, stepSeconds);
    }
    targetTime = juce::jlimit(minTime, maxTime, targetTime);

    if (onRequestSeek)
        onRequestSeek(targetTime);
    else
        owner_.setCursorTime(targetTime);

    juce::String msg = formatProjectSeconds(targetTime);
    if (auto* proj = owner_.getProject())
    {
        const int refHz = proj->getPitchReferenceHz();
        if (owner_.isPolyphonicActive())
        {
            const auto ordered = owner_.getPolyphonicLayer().getOrderedNotesForNavigation();
            int soundingCount = 0;
            juce::String firstPitch;
            for (const auto& info : ordered)
            {
                if (!info.muted && targetTime >= info.startSeconds && targetTime < info.endSeconds)
                {
                    if (soundingCount == 0)
                        firstPitch = MusicalSpeechFormatter::formatPitchAndCents(info.midi, refHz);
                    ++soundingCount;
                }
            }
            if (soundingCount == 1)
                msg += ", " + firstPitch;
            else if (soundingCount > 1)
                msg += ", " + TR("a11y.playhead_notes")
                                  .replace("{count}", juce::String(soundingCount))
                                  .replace("{pitch}", firstPitch);
        }
        else
        {
            const int frame = secondsToFrames(static_cast<float>(targetTime));
            if (Note* note = proj->getNoteAtFrame(frame); note != nullptr && !note->isRest())
            {
                msg += ", " + MusicalSpeechFormatter::formatPitchAndCents(
                                  note->getAdjustedMidiNote(), refHz);
            }
        }
    }

    announce(msg);
    return true;
}

bool PianoRollAccessibilityController::movePlayheadToSelectedNote()
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    double targetSec = -1.0;
    juce::String noteDesc;
    const int refHz = proj->getPitchReferenceHz();

    if (owner_.isPolyphonicActive())
    {
        const auto& sel = owner_.getPolyphonicLayer().getSelection();
        if (!sel.empty())
        {
            if (const auto info = owner_.getPolyphonicLayer().getNoteInfo(*sel.begin()))
            {
                targetSec = info->startSeconds;
                noteDesc = MusicalSpeechFormatter::formatPitchAndCents(info->midi, refHz);
            }
        }
    }
    else
    {
        const auto ordered = getOrderedVocalNotes();
        const int idx = findFocusedVocalIndex(ordered);
        if (idx >= 0)
        {
            targetSec = framesToSeconds(ordered[static_cast<size_t>(idx)]->getStartFrame());
            noteDesc = MusicalSpeechFormatter::formatPitchAndCents(
                ordered[static_cast<size_t>(idx)]->getAdjustedMidiNote(), refHz);
        }
    }

    if (targetSec < 0.0)
    {
        announce(TR("param.no_selection"));
        return true;
    }

    if (onRequestSeek)
        onRequestSeek(targetSec);
    else
        owner_.setCursorTime(targetSec);

    announce(TR("a11y.playhead_at")
                 .replace("{note}", noteDesc)
                 .replace("{time}", formatProjectSeconds(targetSec)));
    return true;
}

bool PianoRollAccessibilityController::selectNoteAtPlayhead()
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    const double cursor = owner_.getCursorTime();
    const int refHz = proj->getPitchReferenceHz();

    if (owner_.isPolyphonicActive())
    {
        auto& layer = owner_.getPolyphonicLayer();
        const auto ordered = layer.getOrderedNotesForNavigation();
        if (ordered.empty())
        {
            announce(TR("a11y.no_notes"));
            return true;
        }

        int bestIdx = 0;
        double bestDist = std::numeric_limits<double>::max();
        for (size_t i = 0; i < ordered.size(); ++i)
        {
            const auto& info = ordered[i];
            const double dist = (cursor >= info.startSeconds && cursor <= info.endSeconds)
                                    ? 0.0
                                    : std::min(std::abs(cursor - info.startSeconds),
                                               std::abs(cursor - info.endSeconds));
            if (dist < bestDist)
            {
                bestDist = dist;
                bestIdx = static_cast<int>(i);
            }
        }

        polyAnchorOrderIndex_ = bestIdx;
        polyFocusOrderIndex_ = bestIdx;
        layer.select(ordered[static_cast<size_t>(bestIdx)].key, false);
        ensureNoteVisibleInViewport(ordered[static_cast<size_t>(bestIdx)].startSeconds,
                                    ordered[static_cast<size_t>(bestIdx)].endSeconds,
                                    ordered[static_cast<size_t>(bestIdx)].midi);
        owner_.repaint();
        announce(MusicalSpeechFormatter::formatPitchAndCents(
            ordered[static_cast<size_t>(bestIdx)].midi, refHz));
        return true;
    }

    const auto ordered = getOrderedVocalNotes();
    if (ordered.empty())
    {
        announce(TR("a11y.no_notes"));
        return true;
    }

    int bestIdx = 0;
    double bestDist = std::numeric_limits<double>::max();
    for (size_t i = 0; i < ordered.size(); ++i)
    {
        const double s = framesToSeconds(ordered[i]->getStartFrame());
        const double e = framesToSeconds(ordered[i]->getEndFrame());
        const double dist = (cursor >= s && cursor <= e)
                                ? 0.0
                                : std::min(std::abs(cursor - s), std::abs(cursor - e));
        if (dist < bestDist)
        {
            bestDist = dist;
            bestIdx = static_cast<int>(i);
        }
    }

    proj->deselectAllNotes();
    vocalAnchorIndex_ = bestIdx;
    vocalFocusIndex_ = bestIdx;
    Note* note = ordered[static_cast<size_t>(bestIdx)];
    note->setSelected(true);
    ensureNoteVisibleInViewport(framesToSeconds(note->getStartFrame()),
                                framesToSeconds(note->getEndFrame()),
                                note->getAdjustedMidiNote());
    owner_.updatePitchToolHandlesFromSelection();
    owner_.updatePreviewButtonBounds();
    if (owner_.onNoteSelected)
        owner_.onNoteSelected(note);
    owner_.repaint();
    if (autoPreviewOnNavigate_)
        playSingleNoteAutoPreview(note->getStartFrame(), note->getEndFrame());
    announce(MusicalSpeechFormatter::formatPitchAndCents(note->getAdjustedMidiNote(), refHz));
    return true;
}

void PianoRollAccessibilityController::playSingleNoteAutoPreview(int startFrame, int endFrame)
{
    const int safeStart = std::max(0, startFrame);
    const int safeEnd = std::max(safeStart, endFrame);
    if (safeEnd <= safeStart)
        return;

    owner_.setPreviewPlaybackState(true, safeStart, safeEnd);
    if (owner_.onPreviewRegionRequested)
        owner_.onPreviewRegionRequested(safeStart, safeEnd);
}

void PianoRollAccessibilityController::cycleProperty(int direction)
{
    const auto props = availableProperties();
    if (props.empty())
        return;

    int cur = 0;
    for (size_t i = 0; i < props.size(); ++i)
    {
        if (props[i] == activeProperty_)
        {
            cur = static_cast<int>(i);
            break;
        }
    }
    const int count = static_cast<int>(props.size());
    const int next = ((cur + direction) % count + count) % count;
    setPropertyMode(props[static_cast<size_t>(next)], true);
}

void PianoRollAccessibilityController::setPropertyMode(PropertyMode mode, bool speak)
{
    const auto props = availableProperties();
    if (std::find(props.begin(), props.end(), mode) == props.end())
    {
        if (speak)
            announce(TR("a11y.prop_unavailable").replace("{property}", propertyName(mode)));
        return;
    }

    activeProperty_ = mode;
    if (speak)
        announce(propertyName(activeProperty_) + ", " + currentPropertyValueString(activeProperty_));
}

bool PianoRollAccessibilityController::adjustActiveProperty(int direction,
                                                            const juce::ModifierKeys& mods)
{
    const bool shift = mods.isShiftDown();
    const bool alt = mods.isAltDown();

    if (breathNavigationMode_ && focusedBreathKey_ >= 0 && !owner_.isPolyphonicActive())
        return adjustBreathGain(direction, shift, alt);

    if (owner_.isPolyphonicActive())
    {
        PropertyMode effectiveMode = activeProperty_;
        bool coarse = shift;
        bool fine = alt;
        if (effectiveMode == PropertyMode::Pitch && alt)
        {
            effectiveMode = PropertyMode::FinePitch;
            coarse = shift; // Alt+Shift = 10 cents, Alt = 1 cent
            fine = !shift;
        }
        return adjustPolyphonicProperty(effectiveMode, direction, coarse, fine);
    }

    switch (activeProperty_)
    {
        case PropertyMode::Pitch:
        {
            if (alt)
            {
                const float cents = shift ? 10.0f : 1.0f;
                return adjustVocalPitchSemitones(static_cast<float>(direction) * (cents / 100.0f), true);
            }
            const int steps = shift ? 12 : 1;
            return adjustVocalPitchSemitones(static_cast<float>(direction * steps), false);
        }

        case PropertyMode::FinePitch:
        {
            const float cents = alt ? 50.0f : (shift ? 10.0f : 1.0f);
            return adjustVocalPitchSemitones(static_cast<float>(direction) * (cents / 100.0f), true);
        }

        case PropertyMode::NoteStart:
            return adjustVocalTiming(true, false, direction, shift, alt);

        case PropertyMode::NoteEnd:
            return adjustVocalTiming(false, true, direction, shift, alt);

        case PropertyMode::NoteDuration:
            return adjustVocalTiming(false, true, direction, shift, alt);

        case PropertyMode::Amplitude:
            return adjustVocalGainOrSibilant(false, direction, shift, alt);

        case PropertyMode::SibilantBalance:
            return adjustVocalGainOrSibilant(true, direction, shift, alt);

        case PropertyMode::PitchDrift:
        case PropertyMode::Vibrato:
        case PropertyMode::Formant:
        case PropertyMode::TiltLeft:
        case PropertyMode::TiltRight:
        case PropertyMode::SmoothLeft:
        case PropertyMode::SmoothRight:
            return adjustVocalTransform(activeProperty_, direction, shift, alt);
    }
    return false;
}

bool PianoRollAccessibilityController::adjustVocalPitchSemitones(float deltaSemitones, bool fineCents)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr || std::abs(deltaSemitones) < 1.0e-6f)
        return false;

    auto selected = proj->getSelectedNotes();
    if (selected.empty())
    {
        announce(TR("param.no_selection"));
        return true;
    }

    beginVocalMidiCoalesce(selected);

    constexpr float minMidi = static_cast<float>(MIN_MIDI_NOTE);
    constexpr float maxMidi = static_cast<float>(MAX_MIDI_NOTE);
    const int refHz = proj->getPitchReferenceHz();
    const bool useScaleSteps = !fineCents &&
                               std::abs(std::abs(deltaSemitones) - 1.0f) < 1.0e-4f &&
                               owner_.snapToSemitoneDrag &&
                               owner_.dragSnapMode == DragSnapMode::Scale &&
                               owner_.selectedScaleMode != ScaleMode::Chromatic &&
                               owner_.selectedScaleMode != ScaleMode::None;

    bool anyMoved = false;
    int minFrame = std::numeric_limits<int>::max();
    int maxFrame = std::numeric_limits<int>::min();

    for (auto* note : selected)
    {
        if (!note || note->isRest())
            continue;

        const float oldMidi = note->getMidiNote();
        const float offset = note->getPitchOffset();
        const float oldAdjusted = oldMidi + offset;
        const float targetAdjusted = useScaleSteps
                                         ? stepInScale(oldAdjusted,
                                                       deltaSemitones > 0.0f ? 1 : -1,
                                                       owner_.selectedScaleMode,
                                                       owner_.selectedScaleRootNote,
                                                       refHz)
                                         : (oldAdjusted + deltaSemitones);
        const float clampedAdjusted = juce::jlimit(minMidi, maxMidi, targetAdjusted);
        const float newMidi = clampedAdjusted - offset;

        if (std::abs(newMidi - oldMidi) > 1.0e-6f)
        {
            note->setMidiNote(newMidi);
            note->markDirty();
            anyMoved = true;
            minFrame = std::min(minFrame, note->getStartFrame());
            maxFrame = std::max(maxFrame, note->getEndFrame());
        }
    }

    if (!anyMoved)
    {
        announce(MusicalSpeechFormatter::formatPitchAndCents(
            selected.front()->getAdjustedMidiNote(), refHz));
        return true;
    }

    PitchCurveProcessor::rebuildBaseFromNotes(*proj);
    owner_.invalidateBasePitchCache();
    proj->markNoteEditDirtyRange(minFrame, maxFrame);
    owner_.updatePitchToolHandlesFromSelection();
    owner_.updatePreviewButtonBounds();

    if (owner_.onNoteDragAudition)
        owner_.onNoteDragAudition(*selected.front());
    if (owner_.onPitchEdited)
        owner_.onPitchEdited();
    owner_.repaint();

    startTimer(kCoalesceDelayMs);

    const auto ordered = getOrderedVocalNotes();
    const int focusIdx = findFocusedVocalIndex(ordered);
    const Note* primary = (focusIdx >= 0 && focusIdx < static_cast<int>(ordered.size()))
                              ? ordered[static_cast<size_t>(focusIdx)]
                              : selected.front();
    ensureNoteVisibleInViewport(framesToSeconds(primary->getStartFrame()),
                                framesToSeconds(primary->getEndFrame()),
                                primary->getAdjustedMidiNote());
    announce(MusicalSpeechFormatter::formatPitchAndCents(primary->getAdjustedMidiNote(), refHz));
    return true;
}

bool PianoRollAccessibilityController::adjustVocalTiming(bool moveStart,
                                                         bool moveEnd,
                                                         int direction,
                                                         bool coarse,
                                                         bool bypassSnap)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr || owner_.timingHandler_ == nullptr)
        return false;

    auto selected = proj->getSelectedNotes();
    if (selected.empty())
    {
        announce(TR("param.no_selection"));
        return true;
    }

    int frameStep = 1;
    if (coarse)
    {
        if (owner_.timelineDisplayMode == TimelineDisplayMode::Beats)
            frameStep = std::max(1, secondsToFrames(static_cast<float>(owner_.getTimelineBeatSeconds())));
        else
            frameStep = 10;
    }
    else if (owner_.timelineDragSnap && !bypassSnap &&
             owner_.timelineDisplayMode == TimelineDisplayMode::Beats)
    {
        frameStep = std::max(1, secondsToFrames(static_cast<float>(owner_.getTimelineGridSeconds())));
    }

    const bool changed = owner_.timingHandler_->nudgeNotesTiming(
        selected, moveStart, moveEnd, direction * frameStep);

    const auto ordered = getOrderedVocalNotes();
    const int idx = findFocusedVocalIndex(ordered);
    const Note* primary = (idx >= 0 && idx < static_cast<int>(ordered.size()))
                              ? ordered[static_cast<size_t>(idx)]
                              : selected.front();
    const double startSec = framesToSeconds(primary->getStartFrame());
    const double endSec = framesToSeconds(primary->getEndFrame());

    ensureNoteVisibleInViewport(startSec, endSec, primary->getAdjustedMidiNote());

    juce::String msg;
    if (moveStart && moveEnd)
        msg = TR("a11y.timing_start").replace("{time}", formatProjectSeconds(startSec));
    else if (moveStart)
        msg = TR("a11y.timing_start_duration")
                  .replace("{time}", formatProjectSeconds(startSec))
                  .replace("{duration}", MusicalSpeechFormatter::formatDuration(endSec - startSec));
    else
        msg = TR("a11y.timing_end_duration")
                  .replace("{time}", formatProjectSeconds(endSec))
                  .replace("{duration}", MusicalSpeechFormatter::formatDuration(endSec - startSec));

    if (!changed)
        msg += " " + TR("a11y.limit");
    announce(msg);
    return true;
}

bool PianoRollAccessibilityController::adjustVocalTransform(PropertyMode mode,
                                                            int direction,
                                                            bool coarse,
                                                            bool fine)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    auto selected = proj->getSelectedNotes();
    if (selected.empty())
    {
        announce(TR("param.no_selection"));
        return true;
    }

    beginVocalToolCoalesce(selected);

    const float dir = static_cast<float>(direction);
    int minFrame = std::numeric_limits<int>::max();
    int maxFrame = std::numeric_limits<int>::min();

    for (auto* note : selected)
    {
        if (!note || note->isRest())
            continue;

        switch (mode)
        {
            case PropertyMode::PitchDrift:
            {
                const float step = fine ? 0.01f : (coarse ? 0.20f : 0.05f);
                note->setPitchDrift(note->getPitchDrift() + dir * step);
                break;
            }
            case PropertyMode::Vibrato:
            {
                const float step = fine ? 0.01f : (coarse ? 0.20f : 0.05f);
                note->setVibrato(note->getVibrato() + dir * step);
                break;
            }
            case PropertyMode::Formant:
            {
                const float step = fine ? 0.1f : (coarse ? 2.0f : 0.5f);
                note->setFormantShift(std::round((note->getFormantShift() + dir * step) * 10.0f) / 10.0f);
                break;
            }
            case PropertyMode::TiltLeft:
            {
                const float step = fine ? 0.05f : (coarse ? 1.0f : 0.25f);
                const float oldMean = 0.5f * (note->getTiltLeft() + note->getTiltRight());
                const float baselineMidi = note->getMidiNote() - oldMean;
                note->setTiltLeft(juce::jlimit(-12.0f, 12.0f, note->getTiltLeft() + dir * step));
                const float newMean = 0.5f * (note->getTiltLeft() + note->getTiltRight());
                note->setMidiNote(baselineMidi + newMean);
                break;
            }
            case PropertyMode::TiltRight:
            {
                const float step = fine ? 0.05f : (coarse ? 1.0f : 0.25f);
                const float oldMean = 0.5f * (note->getTiltLeft() + note->getTiltRight());
                const float baselineMidi = note->getMidiNote() - oldMean;
                note->setTiltRight(juce::jlimit(-12.0f, 12.0f, note->getTiltRight() + dir * step));
                const float newMean = 0.5f * (note->getTiltLeft() + note->getTiltRight());
                note->setMidiNote(baselineMidi + newMean);
                break;
            }
            case PropertyMode::SmoothLeft:
            {
                const int step = fine ? 1 : (coarse ? 10 : 2);
                int next = note->getSmoothLeftFrames() + direction * step;
                if (direction > 0 && next > 0 && next < 5)
                    next = 5;
                if (direction < 0 && next < 5)
                    next = 0;
                note->setSmoothLeftFrames(juce::jlimit(0, 50, next));
                break;
            }
            case PropertyMode::SmoothRight:
            {
                const int step = fine ? 1 : (coarse ? 10 : 2);
                int next = note->getSmoothRightFrames() + direction * step;
                if (direction > 0 && next > 0 && next < 5)
                    next = 5;
                if (direction < 0 && next < 5)
                    next = 0;
                note->setSmoothRightFrames(juce::jlimit(0, 50, next));
                break;
            }
            default:
                break;
        }

        note->markDirty();
        minFrame = std::min(minFrame, note->getStartFrame());
        maxFrame = std::max(maxFrame, note->getEndFrame());
    }

    PitchCurveProcessor::rebuildDeltaForNotes(*proj, selected);
    if (minFrame <= maxFrame)
        proj->markNoteEditDirtyRange(minFrame, maxFrame);
    owner_.updatePitchToolHandlesFromSelection();
    if (owner_.onPitchEdited)
        owner_.onPitchEdited();
    owner_.repaint();

    startTimer(kCoalesceDelayMs);
    announce(currentPropertyValueString(mode));
    return true;
}

bool PianoRollAccessibilityController::adjustVocalGainOrSibilant(bool sibilant,
                                                                 int direction,
                                                                 bool coarse,
                                                                 bool fine)
{
    flushPendingCommit();
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    auto selected = proj->getSelectedNotes();
    if (selected.empty())
    {
        announce(TR("param.no_selection"));
        return true;
    }

    if (!sibilant)
    {
        const float stepDb = fine ? 0.1f : (coarse ? 3.0f : 0.5f);
        std::vector<float> before, after;
        before.reserve(selected.size());
        after.reserve(selected.size());
        for (const auto* n : selected)
        {
            const float oldDb = n->getVolumeDb();
            const float newDb = juce::jlimit(
                -60.0f, 24.0f, std::round((oldDb + static_cast<float>(direction) * stepDb) * 10.0f) / 10.0f);
            before.push_back(oldDb);
            after.push_back(newDb);
        }
        if (before != after)
        {
            auto action = std::make_unique<AmplitudeAction>(
                *proj, selected, before, after, owner_.onAmplitudeEdited);
            action->redo();
            if (owner_.undoManager != nullptr)
                owner_.undoManager->addAction(std::move(action));
            owner_.invalidateWaveformCache();
            owner_.updatePitchToolHandlesFromSelection();
            owner_.repaint();
        }
        announce(currentPropertyValueString(PropertyMode::Amplitude));
        return true;
    }

    const float stepBal = fine ? 0.01f : (coarse ? 0.20f : 0.05f);
    std::vector<float> volumes, before, after;
    volumes.reserve(selected.size());
    before.reserve(selected.size());
    after.reserve(selected.size());
    for (const auto* n : selected)
    {
        volumes.push_back(n->getVolumeDb());
        const float oldBal = n->getSibilantBalance();
        const float newBal = juce::jlimit(
            -1.0f, 1.0f, std::round((oldBal + static_cast<float>(direction) * stepBal) * 100.0f) / 100.0f);
        before.push_back(oldBal);
        after.push_back(newBal);
    }
    if (before != after)
    {
        auto action = gainedit::noteGains(
            *proj, selected, volumes, volumes, before, after,
            owner_.onAmplitudeEdited, "Change Sibilant Balance");
        action->redo();
        if (owner_.undoManager != nullptr)
            owner_.undoManager->addAction(std::move(action));
        owner_.invalidateWaveformCache();
        owner_.updatePitchToolHandlesFromSelection();
        owner_.repaint();
    }
    announce(currentPropertyValueString(PropertyMode::SibilantBalance));
    return true;
}

bool PianoRollAccessibilityController::adjustBreathGain(int direction, bool coarse, bool fine)
{
    flushPendingCommit();
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    const auto breaths = collectDrawnBreathNotes(*proj);
    auto it = std::find_if(breaths.begin(), breaths.end(),
                           [this](const breathnotes::Placement& p) { return p.key() == focusedBreathKey_; });
    if (it == breaths.end())
    {
        announce(TR("a11y.no_breath_selected"));
        return true;
    }

    const float stepDb = fine ? 0.1f : (coarse ? 3.0f : 0.5f);
    const float oldDb = breathnotes::gainDb(proj->getAudioData(), *it);
    const float newDb = juce::jlimit(
        -60.0f, 24.0f, std::round((oldDb + static_cast<float>(direction) * stepDb) * 10.0f) / 10.0f);

    if (std::abs(newDb - oldDb) > 1.0e-4f)
    {
        const int sourceFirst = static_cast<int>(std::lround(it->start - it->shift));
        const int sourceLast = static_cast<int>(std::lround(it->end - it->shift));
        gainedit::BreathChange change;
        change.sourceFirst = sourceFirst;
        change.sourceLast = sourceLast;
        change.firstSample = it->firstFrame() * HOP_SIZE;
        change.lastSample = it->lastFrame() * HOP_SIZE;
        change.before = oldDb;
        change.after = newDb;

        auto action = gainedit::breathGains(
            *proj, { change }, owner_.onAmplitudeEdited, "Change Breath Level");
        action->redo();
        if (owner_.undoManager != nullptr)
            owner_.undoManager->addAction(std::move(action));
        owner_.invalidateWaveformCache();
        owner_.repaint();
    }

    announce(TR("a11y.breath_gain")
                 .replace("{gain}", MusicalSpeechFormatter::formatDecibels(newDb)));
    return true;
}

bool PianoRollAccessibilityController::adjustPolyphonicProperty(PropertyMode mode,
                                                                int direction,
                                                                bool coarse,
                                                                bool fine)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr || !owner_.isPolyphonicActive())
        return false;

    auto& layer = owner_.getPolyphonicLayer();
    if (layer.getSelection().empty())
    {
        announce(TR("param.no_selection"));
        return true;
    }

    if (layer.isAssignmentMode())
    {
        announce(TR("a11y.leave_assignment_mode"));
        return true;
    }

    if (mode == PropertyMode::Pitch || mode == PropertyMode::FinePitch)
    {
        float deltaSemis = 0.0f;
        if (mode == PropertyMode::FinePitch)
        {
            const float cents = (!coarse && !fine) ? 1.0f : (coarse ? 10.0f : 1.0f);
            deltaSemis = static_cast<float>(direction) * (cents / 100.0f);
        }
        else
        {
            deltaSemis = static_cast<float>(direction * (coarse ? 12 : 1));
        }

        if (pendingKind_ != PendingKind::PolyPitchShift ||
            pendingProject_ != proj ||
            pendingPolySelection_ != layer.getSelection())
        {
            flushPendingCommit();
            pendingKind_ = PendingKind::PolyPitchShift;
            pendingProject_ = proj;
            pendingPolySelection_ = layer.getSelection();
            pendingPolySemitoneDelta_ = 0.0f;
        }

        pendingPolySemitoneDelta_ = juce::jlimit(-24.0f, 24.0f, pendingPolySemitoneDelta_ + deltaSemis);
        layer.previewSelectionShift(pendingPolySemitoneDelta_);
        if (owner_.onPolyphonicDragAudition)
        {
            std::vector<int> keys(layer.getSelection().begin(), layer.getSelection().end());
            owner_.onPolyphonicDragAudition(keys);
        }
        owner_.repaint();
        startTimer(kCoalesceDelayMs);
        announce(currentPropertyValueString(mode));
        return true;
    }

    if (mode == PropertyMode::Amplitude)
    {
        const float stepDb = fine ? 0.1f : (coarse ? 3.0f : 0.5f);
        if (pendingKind_ != PendingKind::PolyGain ||
            pendingProject_ != proj ||
            pendingPolySelection_ != layer.getSelection())
        {
            flushPendingCommit();
            pendingKind_ = PendingKind::PolyGain;
            pendingProject_ = proj;
            pendingPolySelection_ = layer.getSelection();
            const auto currentDb = layer.getSelectionGainDb();
            pendingPolyTargetGainDb_ = (currentDb && std::isfinite(*currentDb)) ? *currentDb : 0.0f;
        }
        pendingPolyTargetGainDb_ = juce::jlimit(
            -24.0f, 12.0f,
            std::round((pendingPolyTargetGainDb_ + static_cast<float>(direction) * stepDb) * 10.0f) / 10.0f);
        layer.previewSelectionGain(pendingPolyTargetGainDb_);
        owner_.repaint();
        startTimer(kCoalesceDelayMs);
        announce(MusicalSpeechFormatter::formatDecibels(pendingPolyTargetGainDb_));
        return true;
    }

    flushPendingCommit();
    double stepSec = 0.02;
    if (coarse)
    {
        stepSec = owner_.timelineDisplayMode == TimelineDisplayMode::Beats
                      ? owner_.getTimelineBeatSeconds()
                      : 0.10;
    }
    else if (owner_.timelineDragSnap && !fine &&
             owner_.timelineDisplayMode == TimelineDisplayMode::Beats)
    {
        stepSec = owner_.getTimelineGridSeconds();
    }

    bool changed = false;
    if (mode == PropertyMode::NoteStart)
        changed = layer.stretchSelectionEdgeSeconds(true, static_cast<double>(direction) * stepSec);
    else if (mode == PropertyMode::NoteEnd)
        changed = layer.stretchSelectionEdgeSeconds(false, static_cast<double>(direction) * stepSec);
    else if (mode == PropertyMode::NoteDuration)
        changed = layer.shiftSelectionTimeSeconds(static_cast<double>(direction) * stepSec);

    owner_.repaint();
    juce::String msg = propertyName(mode) + " " + currentPropertyValueString(mode);
    if (!changed)
        msg += " " + TR("a11y.limit");
    announce(msg);
    return true;
}

bool PianoRollAccessibilityController::auditionSelectedNote()
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    const int refHz = proj->getPitchReferenceHz();

    if (owner_.isPolyphonicActive())
    {
        const auto& sel = owner_.getPolyphonicLayer().getSelection();
        if (sel.empty())
        {
            announce(TR("param.no_selection"));
            return true;
        }
        if (const auto info = owner_.getPolyphonicLayer().getNoteInfo(*sel.begin()))
        {
            const int startFrame = std::max(0, secondsToFrames(static_cast<float>(info->startSeconds)));
            const int endFrame = std::max(startFrame + 1, secondsToFrames(static_cast<float>(info->endSeconds)));
            owner_.setPreviewPlaybackState(true, startFrame, endFrame);
            if (owner_.onPreviewRegionRequested)
                owner_.onPreviewRegionRequested(startFrame, endFrame);
            announce(TR("a11y.preview_pitch")
                         .replace("{pitch}",
                                  MusicalSpeechFormatter::formatPitchAndCents(info->midi, refHz)));
            return true;
        }
        return false;
    }

    const auto ordered = getOrderedVocalNotes();
    const int idx = findFocusedVocalIndex(ordered);
    if (idx < 0)
    {
        announce(TR("param.no_selection"));
        return true;
    }

    Note* note = ordered[static_cast<size_t>(idx)];
    owner_.triggerPreviewForNote(*note);
    announce(TR("a11y.preview_pitch")
                 .replace("{pitch}",
                          MusicalSpeechFormatter::formatPitchAndCents(note->getAdjustedMidiNote(), refHz)));
    return true;
}

bool PianoRollAccessibilityController::quickSnapSelectedNotes()
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    const int refHz = proj->getPitchReferenceHz();

    if (owner_.isPolyphonicActive())
    {
        auto& layer = owner_.getPolyphonicLayer();
        if (layer.getSelection().empty())
        {
            announce(TR("param.no_selection"));
            return true;
        }
        layer.snapSelectionPitch();
        owner_.repaint();
        announce(TR("a11y.snapped")
                     .replace("{pitch}", currentPropertyValueString(PropertyMode::Pitch)));
        return true;
    }

    auto selected = proj->getSelectedNotes();
    if (selected.empty())
    {
        announce(TR("param.no_selection"));
        return true;
    }

    std::vector<Note*> notesToSnap;
    std::vector<float> oldMidis, oldOffsets, newMidis;
    int dirtyStart = std::numeric_limits<int>::max();
    int dirtyEnd = std::numeric_limits<int>::min();

    for (auto* note : selected)
    {
        if (!note || note->isRest())
            continue;
        const float oldMidi = note->getMidiNote();
        const float oldOffset = note->getPitchOffset();
        const float adjusted = oldMidi + oldOffset;
        const float snapped = owner_.getDoubleClickSnapTarget(*note);
        if (std::abs(snapped - adjusted) <= 0.001f)
            continue;

        notesToSnap.push_back(note);
        oldMidis.push_back(oldMidi);
        oldOffsets.push_back(oldOffset);
        newMidis.push_back(snapped);
        dirtyStart = std::min(dirtyStart, note->getStartFrame());
        dirtyEnd = std::max(dirtyEnd, note->getEndFrame());
    }

    if (!notesToSnap.empty())
    {
        if (owner_.undoManager != nullptr)
        {
            auto action = std::make_unique<MultiNoteSnapToSemitoneAction>(
                notesToSnap, oldMidis, oldOffsets, newMidis,
                [proj, dirtyStart, dirtyEnd](const std::vector<Note*>& changedNotes)
                {
                    PitchCurveProcessor::rebuildBaseFromNotes(*proj);
                    for (auto* n : changedNotes)
                        if (n)
                            n->markSynthDirty();
                    proj->markNoteEditDirtyRange(dirtyStart, dirtyEnd);
                });
            owner_.undoManager->addAction(std::move(action));
        }

        for (size_t i = 0; i < notesToSnap.size(); ++i)
        {
            notesToSnap[i]->setMidiNote(newMidis[i]);
            notesToSnap[i]->setPitchOffset(0.0f);
            notesToSnap[i]->markDirty();
            notesToSnap[i]->markSynthDirty();
        }

        PitchCurveProcessor::rebuildBaseFromNotes(*proj);
        owner_.invalidateBasePitchCache();
        proj->markNoteEditDirtyRange(dirtyStart, dirtyEnd);
        owner_.updatePitchToolHandlesFromSelection();
        if (owner_.onPitchEdited)
            owner_.onPitchEdited();
        if (owner_.onPitchEditFinished)
            owner_.onPitchEditFinished();
        owner_.repaint();
    }

    announce(TR("a11y.snapped")
                 .replace("{pitch}",
                          MusicalSpeechFormatter::formatPitchAndCents(
                              selected.front()->getAdjustedMidiNote(), refHz)));
    return true;
}

bool PianoRollAccessibilityController::splitOrMergeSelectedNotes(bool merge)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr || owner_.isPolyphonicActive() || owner_.noteSplitter == nullptr)
        return false;

    auto selected = proj->getSelectedNotes();
    if (selected.empty())
    {
        announce(TR("param.no_selection"));
        return true;
    }

    const int refHz = proj->getPitchReferenceHz();

    if (merge)
    {
        if (selected.size() < 2)
        {
            announce(TR("a11y.merge_need_two"));
            return true;
        }
        std::sort(selected.begin(), selected.end(),
                  [](const Note* a, const Note* b) { return a->getStartFrame() < b->getStartFrame(); });

        if (!owner_.noteSplitter->mergeNotes(selected[0], selected[1]))
        {
            announce(TR("a11y.cannot_merge"));
            return true;
        }

        const int mergedStart = selected[0]->getStartFrame();
        proj->deselectAllNotes();
        const auto ordered = getOrderedVocalNotes();
        for (size_t i = 0; i < ordered.size(); ++i)
        {
            if (ordered[i]->getStartFrame() == mergedStart)
            {
                ordered[i]->setSelected(true);
                vocalAnchorIndex_ = static_cast<int>(i);
                vocalFocusIndex_ = static_cast<int>(i);
                owner_.updatePitchToolHandlesFromSelection();
                owner_.repaint();
                announce(TR("a11y.merged_notes_pitch")
                             .replace("{pitch}",
                                      MusicalSpeechFormatter::formatPitchAndCents(
                                          ordered[i]->getAdjustedMidiNote(), refHz)));
                return true;
            }
        }
        owner_.repaint();
        announce(TR("a11y.merged_notes"));
        return true;
    }

    Note* target = selected.front();
    const int startFrame = target->getStartFrame();
    const int endFrame = target->getEndFrame();
    if (endFrame - startFrame < 2)
    {
        announce(TR("a11y.note_too_short_split"));
        return true;
    }

    int splitFrame = secondsToFrames(static_cast<float>(owner_.getCursorTime()));
    if (splitFrame <= startFrame || splitFrame >= endFrame)
        splitFrame = startFrame + (endFrame - startFrame) / 2;

    if (!owner_.noteSplitter->splitNoteAtFrame(target, splitFrame))
    {
        announce(TR("a11y.could_not_split"));
        return true;
    }

    proj->deselectAllNotes();
    const auto ordered = getOrderedVocalNotes();
    for (size_t i = 0; i < ordered.size(); ++i)
    {
        if (ordered[i]->getStartFrame() == splitFrame)
        {
            ordered[i]->setSelected(true);
            vocalAnchorIndex_ = static_cast<int>(i);
            vocalFocusIndex_ = static_cast<int>(i);
            owner_.updatePitchToolHandlesFromSelection();
            owner_.repaint();
            announce(TR("a11y.split_note_pitch")
                         .replace("{pitch}",
                                  MusicalSpeechFormatter::formatPitchAndCents(
                                      ordered[i]->getAdjustedMidiNote(), refHz)));
            return true;
        }
    }

    owner_.repaint();
    announce(TR("a11y.split_note"));
    return true;
}

bool PianoRollAccessibilityController::resetSelectedNotes(bool restoreAll)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    if (breathNavigationMode_ && focusedBreathKey_ >= 0 && !owner_.isPolyphonicActive())
    {
        owner_.resetBreathLevel(focusedBreathKey_);
        announce(TR("a11y.reset_breath_level"));
        return true;
    }

    if (owner_.isPolyphonicActive())
    {
        auto& layer = owner_.getPolyphonicLayer();
        if (layer.getSelection().empty())
        {
            announce(TR("param.no_selection"));
            return true;
        }
        if (restoreAll)
        {
            layer.restoreSelection();
            owner_.repaint();
            announce(TR("a11y.restored_all"));
            return true;
        }
        if (activeProperty_ == PropertyMode::Amplitude)
            layer.restoreSelection(PolyphonicNoteLayer::RestoreAspect::amplitude);
        else if (activeProperty_ == PropertyMode::NoteStart ||
                 activeProperty_ == PropertyMode::NoteEnd ||
                 activeProperty_ == PropertyMode::NoteDuration)
            layer.restoreSelection(PolyphonicNoteLayer::RestoreAspect::timing);
        else
            layer.restoreSelection(PolyphonicNoteLayer::RestoreAspect::pitch);
        owner_.repaint();
        announce(TR("a11y.restored_property")
                     .replace("{property}", propertyName(activeProperty_))
                     .replace("{value}", currentPropertyValueString(activeProperty_)));
        return true;
    }

    auto selected = proj->getSelectedNotes();
    if (selected.empty())
    {
        announce(TR("param.no_selection"));
        return true;
    }

    Note* primary = selected.front();
    if (restoreAll)
    {
        owner_.resetNoteEdits(*primary, PianoRollComponent::NoteRestoreMode::All);
        announce(TR("a11y.restored_all_pitch")
                     .replace("{pitch}", currentPropertyValueString(PropertyMode::Pitch)));
        return true;
    }

    switch (activeProperty_)
    {
        case PropertyMode::NoteStart:
        case PropertyMode::NoteEnd:
        case PropertyMode::NoteDuration:
            owner_.resetNoteTiming(*primary);
            announce(TR("a11y.restored_timing")
                         .replace("{value}", currentPropertyValueString(activeProperty_)));
            return true;

        case PropertyMode::Formant:
            owner_.resetNoteEdits(*primary, PianoRollComponent::NoteRestoreMode::Formant);
            announce(TR("a11y.restored_formant"));
            return true;

        case PropertyMode::Amplitude:
        case PropertyMode::SibilantBalance:
            owner_.resetNoteEdits(*primary, PianoRollComponent::NoteRestoreMode::Amplitude);
            announce(TR("a11y.restored_amplitude"));
            return true;

        default:
            owner_.resetNoteEdits(*primary, PianoRollComponent::NoteRestoreMode::Pitch);
            announce(TR("a11y.restored_pitch")
                         .replace("{pitch}", currentPropertyValueString(PropertyMode::Pitch)));
            return true;
    }
}

bool PianoRollAccessibilityController::openRestoreContextMenu()
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    if (owner_.isPolyphonicActive())
    {
        const auto& sel = owner_.getPolyphonicLayer().getSelection();
        if (sel.empty())
        {
            announce(TR("param.no_selection"));
            return true;
        }
        if (const auto info = owner_.getPolyphonicLayer().getNoteInfo(*sel.begin()))
        {
            owner_.showPolyphonicMenu(owner_.timeToX(info->startSeconds),
                                      owner_.midiToY(info->midi));
            return true;
        }
        return false;
    }

    auto selected = proj->getSelectedNotes();
    if (selected.empty())
    {
        announce(TR("param.no_selection"));
        return true;
    }

    owner_.showResetMenu(*selected.front());
    return true;
}

void PianoRollAccessibilityController::speakSelectedPitchAndCents() const
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
    {
        announce(TR("a11y.no_audio"));
        return;
    }

    const int refHz = proj->getPitchReferenceHz();

    if (breathNavigationMode_ && focusedBreathKey_ >= 0 && !owner_.isPolyphonicActive())
    {
        announce(TR("a11y.breath_gain")
                     .replace("{gain}",
                              MusicalSpeechFormatter::formatDecibels(
                                  breathGainDbByKey(*proj, focusedBreathKey_))));
        return;
    }

    if (owner_.isPolyphonicActive())
    {
        const auto& sel = owner_.getPolyphonicLayer().getSelection();
        if (sel.empty())
        {
            announce(TR("param.no_selection"));
            return;
        }
        const auto ordered = owner_.getPolyphonicLayer().getOrderedNotesForNavigation();
        int primaryKey = *sel.begin();
        if (polyFocusOrderIndex_ >= 0 && polyFocusOrderIndex_ < static_cast<int>(ordered.size()) &&
            sel.count(ordered[static_cast<size_t>(polyFocusOrderIndex_)].key) > 0)
        {
            primaryKey = ordered[static_cast<size_t>(polyFocusOrderIndex_)].key;
        }
        if (const auto info = owner_.getPolyphonicLayer().getNoteInfo(primaryKey))
        {
            const float shift = (pendingKind_ == PendingKind::PolyPitchShift)
                                    ? pendingPolySemitoneDelta_
                                    : 0.0f;
            juce::String msg = MusicalSpeechFormatter::formatPitchAndCents(info->midi + shift, refHz);
            if (sel.size() > 1)
                msg = TR("a11y.notes_prefix")
                          .replace("{count}", juce::String(sel.size()))
                          .replace("{info}", msg);
            announce(msg);
            return;
        }
        announce(TR("param.no_selection"));
        return;
    }

    const auto ordered = getOrderedVocalNotes();
    const int idx = findFocusedVocalIndex(ordered);
    if (idx < 0)
    {
        announce(TR("param.no_selection"));
        return;
    }

    const Note* note = ordered[static_cast<size_t>(idx)];
    juce::String msg = MusicalSpeechFormatter::formatPitchAndCents(note->getAdjustedMidiNote(), refHz);
    const auto selected = proj->getSelectedNotes();
    if (selected.size() > 1)
        msg = TR("a11y.notes_prefix")
                  .replace("{count}", juce::String(selected.size()))
                  .replace("{info}", msg);
    announce(msg);
}

void PianoRollAccessibilityController::speakFullNoteInspector() const
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
    {
        announce(TR("a11y.no_audio"));
        return;
    }

    const int refHz = proj->getPitchReferenceHz();

    if (owner_.isPolyphonicActive())
    {
        const auto& layer = owner_.getPolyphonicLayer();
        const auto ordered = layer.getOrderedNotesForNavigation();
        const auto& sel = layer.getSelection();
        if (sel.empty() || ordered.empty())
        {
            announce(TR("a11y.poly_take_none_selected")
                         .replace("{count}", juce::String(ordered.size())));
            return;
        }

        int orderIdx = 0;
        for (size_t i = 0; i < ordered.size(); ++i)
        {
            if (sel.count(ordered[i].key) > 0)
            {
                orderIdx = static_cast<int>(i);
                break;
            }
        }
        if (polyFocusOrderIndex_ >= 0 && polyFocusOrderIndex_ < static_cast<int>(ordered.size()) &&
            sel.count(ordered[static_cast<size_t>(polyFocusOrderIndex_)].key) > 0)
        {
            orderIdx = polyFocusOrderIndex_;
        }

        const auto& info = ordered[static_cast<size_t>(orderIdx)];
        juce::String msg = TR("a11y.note_of")
                               .replace("{index}", juce::String(orderIdx + 1))
                               .replace("{total}", juce::String(ordered.size())) +
                           ", " + MusicalSpeechFormatter::formatPitchAndCents(info.midi, refHz) +
                           ", " + TR("a11y.inspector_original")
                                      .replace("{pitch}", MusicalSpeechFormatter::formatPitchAndCents(info.originalMidi, refHz)) +
                           ", " + formatProjectSeconds(info.startSeconds) +
                           ", " + TR("a11y.inspector_duration")
                                      .replace("{duration}", MusicalSpeechFormatter::formatDuration(info.endSeconds - info.startSeconds)) +
                           ", " + TR("a11y.inspector_level")
                                      .replace("{level}", MusicalSpeechFormatter::formatDecibels(info.gainDb));
        if (info.muted)
            msg += ", " + TR("a11y.muted");
        announce(msg);
        return;
    }

    const auto ordered = getOrderedVocalNotes();
    const int idx = findFocusedVocalIndex(ordered);
    if (idx < 0 || ordered.empty())
    {
        announce(TR("a11y.vocal_take_none_selected")
                     .replace("{count}", juce::String(ordered.size())));
        return;
    }

    const Note* note = ordered[static_cast<size_t>(idx)];
    const double startSec = framesToSeconds(note->getStartFrame());
    const double endSec = framesToSeconds(note->getEndFrame());

    juce::String msg = TR("a11y.note_of")
                           .replace("{index}", juce::String(idx + 1))
                           .replace("{total}", juce::String(ordered.size())) +
                       ", " + MusicalSpeechFormatter::formatPitchAndCents(note->getAdjustedMidiNote(), refHz) +
                       ", " + TR("a11y.inspector_detected")
                                  .replace("{pitch}", MusicalSpeechFormatter::formatPitchAndCents(note->getOriginalMidiNote(), refHz)) +
                       ", " + formatProjectSeconds(startSec) +
                       ", " + TR("a11y.inspector_duration")
                                  .replace("{duration}", MusicalSpeechFormatter::formatDuration(endSec - startSec));
    if (note->hasLyric())
        msg += ", " + TR("a11y.inspector_lyric").replace("{lyric}", note->getLyric());
    if (std::abs(note->getFormantShift()) > 0.01f)
        msg += ", " + TR("a11y.inspector_formant")
                          .replace("{value}", MusicalSpeechFormatter::formatSemitones(note->getFormantShift(), 1));
    if (std::abs(note->getVolumeDb()) > 0.01f)
        msg += ", " + TR("a11y.inspector_gain")
                          .replace("{value}", MusicalSpeechFormatter::formatDecibels(note->getVolumeDb()));
    if (std::abs(note->getPitchDrift() - 1.0f) > 0.01f)
        msg += ", " + TR("a11y.inspector_drift")
                          .replace("{value}", MusicalSpeechFormatter::formatPercent(note->getPitchDrift()));
    if (std::abs(note->getVibrato() - 1.0f) > 0.01f)
        msg += ", " + TR("a11y.inspector_modulation")
                          .replace("{value}", MusicalSpeechFormatter::formatPercent(note->getVibrato()));
    if (std::abs(note->getSibilantBalance()) > 0.01f)
        msg += ", " + TR("a11y.inspector_sibilant")
                          .replace("{value}", MusicalSpeechFormatter::formatPercent(note->getSibilantBalance(), true));

    announce(msg);
}

void PianoRollAccessibilityController::speakTimelineStatus() const
{
    auto* proj = owner_.getProject();
    juce::String msg = TR("a11y.timeline_playhead")
                           .replace("{time}", formatProjectSeconds(owner_.getCursorTime()));
    msg += ", " + juce::String(owner_.timelineTempoBpm, 1) + " BPM, " +
           juce::String(owner_.timelineBeatNumerator) + "/" +
           juce::String(owner_.timelineBeatDenominator);
    msg += ", " + TR("a11y.timeline_scale")
                      .replace("{scale}", MusicalSpeechFormatter::formatScale(
                                              owner_.selectedScaleMode, owner_.selectedScaleRootNote));
    msg += ", " + TR("a11y.timeline_property")
                      .replace("{property}", propertyName(activeProperty_));

    if (proj != nullptr)
    {
        if (owner_.isPolyphonicActive())
        {
            const auto count = owner_.getPolyphonicLayer().getOrderedNotesForNavigation().size();
            msg += ", " + TR("a11y.timeline_poly_notes").replace("{count}", juce::String(count));
        }
        else
        {
            msg += ", " + TR("a11y.timeline_vocal_notes")
                              .replace("{count}", juce::String(getOrderedVocalNotes().size()));
        }
    }
    announce(msg);
}

void PianoRollAccessibilityController::speakShortcutHelp() const
{
    announce(TR("a11y.help_full"));
}

} // namespace AccessibilityUI
