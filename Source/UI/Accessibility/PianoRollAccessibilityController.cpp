#include "PianoRollAccessibilityController.h"

#include "MusicalSpeechFormatter.h"
#include "ScreenReaderAnnouncer.h"
#include "../Commands.h"
#include "../PianoRollComponent.h"
#include "../PianoRoll/States/TimingHandler.h"
#include "../../Audio/BreathNotes.h"
#include "../../Audio/Polyphonic/PolyEngine.h"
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
using PropertyMode = PianoRollAccessibilityController::PropertyMode;

void validateProperty(PropertyMode& active, const std::vector<PropertyMode>& available)
{
    if (std::find(available.begin(), available.end(), active) == available.end())
        active = PropertyMode::Pitch;
}

int getFocusedPolyNoteKey(const PolyphonicNoteLayer& layer, int index,
                          const std::vector<PolyphonicNoteLayer::AccessiblePolyNoteInfo>& ordered)
{
    const auto& sel = layer.getSelection();
    if (index >= 0 && index < static_cast<int>(ordered.size()))
    {
        const int key = ordered[static_cast<size_t>(index)].key;
        if (sel.count(key) != 0)
            return key;
    }
    return sel.empty() ? -1 : *sel.begin();
}

int getFocusedPolyNoteKey(const PolyphonicNoteLayer& layer, int index)
{
    return getFocusedPolyNoteKey(layer, index, layer.getOrderedNotesForNavigation());
}

juce::String localizeModifierNames(juce::String text)
{
#if JUCE_MAC
    text = text.replace("Ctrl+Alt", "Cmd+Option")
               .replace("Ctrl", "Cmd")
               .replace("Alt", "Option");
#endif
    return text;
}

class PianoRollAccessibilityHandler final : public juce::AccessibilityHandler
{
public:
    PianoRollAccessibilityHandler(PianoRollComponent& component,
                                  PianoRollAccessibilityController& controller)
        : juce::AccessibilityHandler(
              component,
              juce::AccessibilityRole::list,
              makeActions(component)),
          controller_(controller)
    {
    }

    juce::String getTitle() const override
    {
        // Expose the live piano-roll state in the title so screen readers speak the
        // current note and property on focus and NVDA+Tab without a read-only value.
        const auto summary = controller_.getFocusSummaryString();
        if (summary.isNotEmpty())
            return TR("titlebar.pitch_editor") + ", " + summary;
        return TR("titlebar.pitch_editor");
    }

    juce::String getHelp() const override
    {
        return PianoRollAccessibilityController::localizeModifierNames(TR("a11y.help_short"));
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

    const PianoRollAccessibilityController& controller_;
};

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

juce::String PianoRollAccessibilityController::localizeModifierNames(juce::String text)
{
#if JUCE_MAC
    text = text.replace("Ctrl+Alt", "Cmd+Option")
               .replace("Ctrl", "Cmd")
               .replace("Alt", "Option");
#endif
    return text;
}

juce::String PianoRollAccessibilityController::getScaleHint() const
{
    // In a polyphonic take the keyboard always moves notes by semitones.
    const bool followsScale = !owner_.isPolyphonicActive() &&
                              owner_.snapToSemitoneDrag &&
                              owner_.dragSnapMode == DragSnapMode::Scale;
    juce::String hint;
    if (followsScale)
        hint = TR("a11y.scale_followed");
    else if (!owner_.isPolyphonicActive())
        hint = TR("a11y.scale_not_followed");
    if (hint.isNotEmpty())
        hint += " ";
    return localizeModifierNames(hint + TR("a11y.scale_macro"));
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
    pendingVocalNotes_.clear();
    pendingPolySelection_.clear();
    pendingPolySemitoneDelta_ = 0.0f;
    pendingPolyTargetGainDb_ = 0.0f;

    vocalAnchorIndex_ = -1;
    vocalFocusIndex_ = -1;
    polyAnchorOrderIndex_ = -1;
    polyFocusOrderIndex_ = -1;
    focusedBreathKey_ = -1;
    breathNavigationMode_ = false;
    focusedChordIndex_ = -1;
    chordNavigationMode_ = false;
    validateProperty(activeProperty_, availableProperties());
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
        pendingVocalNotes_.clear();
        pendingPolySelection_.clear();
        pendingPolySemitoneDelta_ = 0.0f;
        pendingPolyTargetGainDb_ = 0.0f;
        return;
    }

    if (kind == PendingKind::VocalMidiNudge || kind == PendingKind::VocalPitchTool)
    {
        auto& projNotes = proj->getNotes();
        std::vector<Note*> notes;
        std::vector<float> matchedOldMidis;
        std::vector<TransformParams> matchedOldParams;
        notes.reserve(pendingVocalNotes_.size());

        for (const auto& entry : pendingVocalNotes_)
        {
            Note* matched = nullptr;
            if (entry.noteIndex < projNotes.size())
            {
                auto& candidate = projNotes[entry.noteIndex];
                if (!candidate.isRest() &&
                    candidate.getSrcStartFrame() == entry.srcStartFrame &&
                    candidate.getSrcEndFrame() == entry.srcEndFrame)
                {
                    matched = &candidate;
                }
            }
            if (matched == nullptr)
            {
                for (auto& n : projNotes)
                {
                    if (!n.isRest() &&
                        n.getSrcStartFrame() == entry.srcStartFrame &&
                        n.getSrcEndFrame() == entry.srcEndFrame)
                    {
                        matched = &n;
                        break;
                    }
                }
            }

            if (matched != nullptr)
            {
                notes.push_back(matched);
                if (kind == PendingKind::VocalMidiNudge)
                    matchedOldMidis.push_back(entry.oldMidi);
                else if (kind == PendingKind::VocalPitchTool)
                    matchedOldParams.push_back(entry.oldParams);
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
                            *proj, notes, matchedOldMidis, newMidis,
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

        pendingVocalNotes_.clear();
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
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return;

    const auto& projNotes = proj->getNotes();
    auto indexOf = [&projNotes](const Note* n) -> size_t
    {
        if (!projNotes.empty() && n >= projNotes.data() && n < projNotes.data() + projNotes.size())
            return static_cast<size_t>(n - projNotes.data());
        for (size_t idx = 0; idx < projNotes.size(); ++idx)
            if (&projNotes[idx] == n)
                return idx;
        return projNotes.size();
    };

    if (pendingKind_ == PendingKind::VocalMidiNudge &&
        pendingProject_ == proj &&
        pendingVocalNotes_.size() == notes.size())
    {
        bool sameNotes = true;
        for (size_t i = 0; i < notes.size(); ++i)
        {
            if (indexOf(notes[i]) != pendingVocalNotes_[i].noteIndex ||
                notes[i]->getSrcStartFrame() != pendingVocalNotes_[i].srcStartFrame ||
                notes[i]->getSrcEndFrame() != pendingVocalNotes_[i].srcEndFrame)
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
    pendingProject_ = proj;
    pendingVocalNotes_.clear();
    pendingVocalNotes_.reserve(notes.size());
    for (const auto* n : notes)
    {
        PendingVocalNote entry;
        entry.noteIndex = indexOf(n);
        entry.srcStartFrame = n->getSrcStartFrame();
        entry.srcEndFrame = n->getSrcEndFrame();
        entry.oldMidi = n->getMidiNote();
        pendingVocalNotes_.push_back(entry);
    }
}

void PianoRollAccessibilityController::beginVocalToolCoalesce(const std::vector<Note*>& notes)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return;

    const auto& projNotes = proj->getNotes();
    auto indexOf = [&projNotes](const Note* n) -> size_t
    {
        if (!projNotes.empty() && n >= projNotes.data() && n < projNotes.data() + projNotes.size())
            return static_cast<size_t>(n - projNotes.data());
        for (size_t idx = 0; idx < projNotes.size(); ++idx)
            if (&projNotes[idx] == n)
                return idx;
        return projNotes.size();
    };

    if (pendingKind_ == PendingKind::VocalPitchTool &&
        pendingProject_ == proj &&
        pendingVocalNotes_.size() == notes.size())
    {
        bool sameNotes = true;
        for (size_t i = 0; i < notes.size(); ++i)
        {
            if (indexOf(notes[i]) != pendingVocalNotes_[i].noteIndex ||
                notes[i]->getSrcStartFrame() != pendingVocalNotes_[i].srcStartFrame ||
                notes[i]->getSrcEndFrame() != pendingVocalNotes_[i].srcEndFrame)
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
    pendingProject_ = proj;
    pendingVocalNotes_.clear();
    pendingVocalNotes_.reserve(notes.size());
    for (const auto* n : notes)
    {
        PendingVocalNote entry;
        entry.noteIndex = indexOf(n);
        entry.srcStartFrame = n->getSrcStartFrame();
        entry.srcEndFrame = n->getSrcEndFrame();
        entry.oldParams = TransformParams::fromNote(*n);
        pendingVocalNotes_.push_back(entry);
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
    // The roll receives the new project before the polyphonic layer does.
    const auto* project = owner_.getProject();
    const bool polyphonic = project != nullptr && project->isPolyphonic();
    if (breathNavigationMode_ && focusedBreathKey_ >= 0 && !polyphonic)
        return { PropertyMode::Amplitude };

    if (polyphonic)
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

        const auto info = layer.getNoteInfo(getFocusedPolyNoteKey(layer, polyFocusOrderIndex_));
        if (!info)
            return TR("param.no_selection");

        switch (mode)
        {
            case PropertyMode::Pitch:
            case PropertyMode::FinePitch:
                return MusicalSpeechFormatter::formatPitchAndCents(info->midi, refHz);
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
                return MusicalSpeechFormatter::formatPitchAndCents(info->midi, refHz);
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
        const auto& layer = owner_.getPolyphonicLayer();
        const auto ordered = layer.getOrderedNotesForNavigation();
        const auto& sel = layer.getSelection();
        if (ordered.empty())
            return TR("a11y.poly_mode_empty");
        if (sel.empty())
            return TR("a11y.poly_mode_none_selected").replace("{count}", juce::String(ordered.size()));

        const auto info = layer.getNoteInfo(getFocusedPolyNoteKey(layer, polyFocusOrderIndex_, ordered));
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

bool PianoRollAccessibilityController::executeCommand(juce::CommandID commandID)
{
    if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr)
        return false;

    validateProperty(activeProperty_, availableProperties());
    switch (commandID)
    {
        case CommandIDs::a11yNextLandmark:
        case CommandIDs::a11yPrevLandmark:
            flushPendingCommit();
            if (onCycleLandmarkFocus)
            {
                onCycleLandmarkFocus(commandID == CommandIDs::a11yPrevLandmark);
                return true;
            }
            return false;

        case CommandIDs::a11ySpeakHelp:
            speakShortcutHelp();
            return true;

        case CommandIDs::a11yRestoreMenu:
            flushPendingCommit();
            return openRestoreContextMenu();

        case CommandIDs::a11yPrevProperty:
            flushPendingCommit();
            cycleProperty(-1);
            return true;

        case CommandIDs::a11yNextProperty:
            flushPendingCommit();
            cycleProperty(1);
            return true;

        case CommandIDs::a11ySpeakPitch:
            speakSelectedPitchAndCents();
            return true;

        case CommandIDs::a11yToggleFinePitch:
            flushPendingCommit();
            setPropertyMode(activeProperty_ == PropertyMode::FinePitch
                                ? PropertyMode::Pitch
                                : PropertyMode::FinePitch);
            return true;

        case CommandIDs::a11ySpeakInspector:
            speakFullNoteInspector();
            return true;

        case CommandIDs::a11ySpeakTimeline:
            speakTimelineStatus();
            return true;

        case CommandIDs::a11yPreviewNote:
            flushPendingCommit();
            return auditionSelectedNote();

        case CommandIDs::a11yToggleAutoPreview:
            flushPendingCommit();
            autoPreviewOnNavigate_ = !autoPreviewOnNavigate_;
            announce(autoPreviewOnNavigate_ ? TR("a11y.auto_preview_on")
                                            : TR("a11y.auto_preview_off"));
            return true;

        case CommandIDs::a11yPlayheadToNote:
            flushPendingCommit();
            return movePlayheadToSelectedNote();

        case CommandIDs::a11yNoteAtPlayhead:
            flushPendingCommit();
            return selectNoteAtPlayhead();

        case CommandIDs::a11ySnapPitch:
            flushPendingCommit();
            return quickSnapSelectedNotes();

        case CommandIDs::a11yCorrectPitchMacro:
            flushPendingCommit();
            if (onRequestPitchMacroPopup && !owner_.isPolyphonicActive())
            {
                onRequestPitchMacroPopup();
                return true;
            }
            return false;

        case CommandIDs::a11ySplitNote:
            flushPendingCommit();
            return splitOrMergeSelectedNotes(false);

        case CommandIDs::a11yMergeNotes:
            flushPendingCommit();
            return splitOrMergeSelectedNotes(true);

        case CommandIDs::a11yResetProperty:
            flushPendingCommit();
            return resetSelectedNotes(false);

        case CommandIDs::a11yResetAllEdits:
            flushPendingCommit();
            return resetSelectedNotes(true);

        case CommandIDs::a11yToggleBreathMode:
            flushPendingCommit();
            if (owner_.isPolyphonicActive())
            {
                announce(TR(owner_.isPolyphonicAssignmentMode()
                                ? "a11y.candidates_included"
                                : "a11y.no_breaths"));
                return true;
            }
            chordNavigationMode_ = false;
            focusedChordIndex_ = -1;
            breathNavigationMode_ = !breathNavigationMode_;
            focusedBreathKey_ = -1;
            if (!breathNavigationMode_ && activeProperty_ == PropertyMode::Amplitude)
                activeProperty_ = PropertyMode::Pitch;
            announce(breathNavigationMode_ ? TR("a11y.breath_mode_on")
                                           : TR("a11y.breath_mode_off"));
            return true;

        case CommandIDs::a11yToggleChordMode:
            flushPendingCommit();
            if (owner_.isChordLaneVisible())
            {
                breathNavigationMode_ = false;
                focusedBreathKey_ = -1;
                chordNavigationMode_ = !chordNavigationMode_;
                focusedChordIndex_ = -1;
                announce(chordNavigationMode_ ? TR("a11y.chord_mode_on")
                                              : TR("a11y.chord_mode_off"));
                return true;
            }
            return false;

        case CommandIDs::a11yPropPitch:           setPropertyMode(PropertyMode::Pitch); return true;
        case CommandIDs::a11yPropFinePitch:       setPropertyMode(PropertyMode::FinePitch); return true;
        case CommandIDs::a11yPropNoteStart:       setPropertyMode(PropertyMode::NoteStart); return true;
        case CommandIDs::a11yPropNoteEnd:         setPropertyMode(PropertyMode::NoteEnd); return true;
        case CommandIDs::a11yPropNoteDuration:    setPropertyMode(PropertyMode::NoteDuration); return true;
        case CommandIDs::a11yPropPitchDrift:      setPropertyMode(PropertyMode::PitchDrift); return true;
        case CommandIDs::a11yPropVibrato:         setPropertyMode(PropertyMode::Vibrato); return true;
        case CommandIDs::a11yPropFormant:         setPropertyMode(PropertyMode::Formant); return true;
        case CommandIDs::a11yPropAmplitude:       setPropertyMode(PropertyMode::Amplitude); return true;
        case CommandIDs::a11yPropSibilantBalance: setPropertyMode(PropertyMode::SibilantBalance); return true;

        case CommandIDs::a11yNudgePitchUpChromatic:
            return adjustPitchChromaticStep(1);

        case CommandIDs::a11yNudgePitchDownChromatic:
            return adjustPitchChromaticStep(-1);

        case CommandIDs::a11yNextOutOfTuneNote:
            flushPendingCommit();
            return navigateOutOfTuneNotes(1);

        case CommandIDs::a11yPrevOutOfTuneNote:
            flushPendingCommit();
            return navigateOutOfTuneNotes(-1);

        case CommandIDs::a11yCompareReference:
            flushPendingCommit();
            return speakReferenceComparison();

        case CommandIDs::a11yNextChordGroup:
            flushPendingCommit();
            return navigatePolyphonicChordGroup(1);

        case CommandIDs::a11yPrevChordGroup:
            flushPendingCommit();
            return navigatePolyphonicChordGroup(-1);

        default:
            return false;
    }
}

bool PianoRollAccessibilityController::handleKeyPress(const juce::KeyPress& key)
{
    if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr)
        return false;

    validateProperty(activeProperty_, availableProperties());
    const auto mods = key.getModifiers();
    const bool ctrl = mods.isCommandDown() || mods.isCtrlDown();
    const bool alt = mods.isAltDown();
    const bool shift = mods.isShiftDown();
    const int keyCode = key.getKeyCode();

    // Windows Applications / Menu key (VK_APPS == 0x5D) shares its virtual key
    // code with ASCII ']', so require textCharacter == 0 to avoid hijacking ']'.
    if (!ctrl && !alt && !shift && keyCode == 0x5D && key.getTextCharacter() == 0)
    {
        flushPendingCommit();
        return openRestoreContextMenu();
    }

    // Command/Ctrl-based navigation and editing (avoids conflicts with DAW cursor keys)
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
        // Ctrl+Left/Right = note end, Ctrl+Shift+Left/Right = note start
        if (keyCode == juce::KeyPress::leftKey || keyCode == juce::KeyPress::rightKey)
        {
            flushPendingCommit();
            const int dir = keyCode == juce::KeyPress::rightKey ? 1 : -1;
            const bool editStart = shift;
            const bool editEnd = !shift;
            if (owner_.isPolyphonicActive())
            {
                return adjustPolyphonicProperty(
                    editStart ? PropertyMode::NoteStart : PropertyMode::NoteEnd, dir, false, false);
            }
            return adjustVocalTiming(editStart, editEnd, dir, false, false);
        }
        // Ctrl+Up/Down = standard edit step, Ctrl+Shift+Up/Down = fine step (1 cent / fine)
        if (keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey)
        {
            const int dir = keyCode == juce::KeyPress::upKey ? 1 : -1;
            return adjustActiveProperty(dir, mods);
        }
        return false;
    }

    // Alt+Shift+Up/Down: coarse step (octave). Chromatic semitone is on the remappable
    // Ctrl+Alt+Up/Down command; Alt+Shift+Left/Right stay free for DAW grid cursor keys.
    if (alt && !ctrl)
    {
        if (shift && (keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey))
        {
            const int dir = keyCode == juce::KeyPress::upKey ? 1 : -1;
            return adjustActiveProperty(dir, mods);
        }

        return false;
    }

    if (ctrl || alt)
        return false;

    // Unmodified or Shift-only navigation & continuous keys inside the Piano Roll:
    if (!shift && (keyCode == juce::KeyPress::homeKey || keyCode == juce::KeyPress::endKey))
    {
        flushPendingCommit();
        return navigateFirstOrLast(keyCode == juce::KeyPress::endKey);
    }

    if (keyCode == juce::KeyPress::leftKey || keyCode == juce::KeyPress::rightKey)
    {
        flushPendingCommit();
        const int dir = keyCode == juce::KeyPress::rightKey ? 1 : -1;
        if (chordNavigationMode_ && owner_.isChordLaneVisible())
            return navigateChords(dir);
        if (breathNavigationMode_ && !owner_.isPolyphonicActive() && !shift)
            return navigateBreaths(dir);
        return navigateNotes(dir, shift);
    }

    if (keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey)
    {
        // Plain Up/Down do not edit notes accidentally; instead they remind the user
        // of the modifier shortcut.
        announce(localizeModifierNames(TR("a11y.hint_edit_modifier")));
        return true;
    }

    if (keyCode == juce::KeyPress::returnKey &&
        chordNavigationMode_ && owner_.isChordLaneVisible())
    {
        flushPendingCommit();
        return activateFocusedChordEditor();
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
                const auto info = layer.getNoteInfo(getFocusedPolyNoteKey(layer, polyFocusOrderIndex_));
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

    // Bracket keys for playhead stepping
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

    return false;
}

bool PianoRollAccessibilityController::navigateNotes(int direction, bool extendSelection)
{
    breathNavigationMode_ = false;
    focusedBreathKey_ = -1;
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
            // Stay silent at list boundaries; do not re-select or re-audition the same note.
            if (nextIdx == curIdx)
                return true;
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

        const double prevStartSec = (curIdx >= 0 && curIdx < static_cast<int>(ordered.size()))
                                        ? ordered[static_cast<size_t>(curIdx)].startSeconds
                                        : -1.0e9;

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
        // In polyphony, announce entering a new chord (note cluster within 30 ms) so
        // users can distinguish moving to a new chord from stepping within the same chord.
        if (std::abs(target.startSeconds - prevStartSec) > 0.03)
        {
            int clusterCount = 0;
            for (const auto& entry : ordered)
            {
                if (std::abs(entry.startSeconds - target.startSeconds) <= 0.03)
                    ++clusterCount;
            }
            if (clusterCount > 1)
                msg += ", " + TR("a11y.chord_group").replace("{count}", juce::String(clusterCount));
        }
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
        // Stay silent at list boundaries; do not re-select or re-audition the same note.
        if (nextIdx == curIdx)
            return true;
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
    breathNavigationMode_ = false;
    focusedBreathKey_ = -1;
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
    {
        nextIdx = juce::jlimit(0, static_cast<int>(breaths.size()) - 1, curIdx + direction);
        if (nextIdx == curIdx)
            return true;
    }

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
    {
        nextIdx = juce::jlimit(0, static_cast<int>(spans.size()) - 1, focusedChordIndex_ + direction);
        if (nextIdx == focusedChordIndex_)
            return true;
    }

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
        const auto& layer = owner_.getPolyphonicLayer();
        if (!layer.getSelection().empty())
        {
            if (const auto info = layer.getNoteInfo(getFocusedPolyNoteKey(layer, polyFocusOrderIndex_)))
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

double PianoRollAccessibilityController::getEffectiveCursorProjectSeconds() const
{
    return owner_.getCursorTime();
}

bool PianoRollAccessibilityController::navigateOutOfTuneNotes(int direction)
{
    breathNavigationMode_ = false;
    focusedBreathKey_ = -1;
    auto* proj = owner_.getProject();
    if (proj == nullptr)
    {
        announce(TR("a11y.no_audio"));
        return true;
    }

    const int refHz = proj->getPitchReferenceHz();
    const float refOffset = ScaleUtils::getReferenceOffsetSemitones(refHz);
    const int step = direction >= 0 ? 1 : -1;
    const double cursor = owner_.getCursorTime();

    struct OutOfTuneCheck
    {
        bool isOutOfTune = false;
        juce::String reason;
    };

    // Target cascade: visible MIDI reference note -> active scale -> nearest semitone.
    auto checkOutOfTune = [&](float midi, double startSec, double endSec, float threshold) -> OutOfTuneCheck
    {
        if (owner_.midiReferenceVisible && !owner_.midiReferenceNotes.empty())
        {
            const auto placement = owner_.getMidiReferencePlacement();
            const double s = std::max<double>(placement.start, startSec);
            const double e = std::min<double>(placement.end, endSec);
            if (e > s)
            {
                const auto refTarget = MidiReference::findPitchWithGreatestOverlap(
                    owner_.midiReferenceNotes, s - placement.origin, e - placement.origin);
                if (refTarget.has_value())
                {
                    const float targetMidi = static_cast<float>(*refTarget) + refOffset;
                    if (std::abs(midi - targetMidi) > threshold)
                    {
                        return {true, TR("a11y.ref_target")
                                          .replace("{note}", MusicalSpeechFormatter::midiNoteName(*refTarget))};
                    }
                    return {};
                }
            }
        }

        const bool hasScale = owner_.selectedScaleMode != ScaleMode::Chromatic &&
                              owner_.selectedScaleMode != ScaleMode::None &&
                              owner_.selectedScaleRootNote >= 0;
        if (hasScale)
        {
            const float targetMidi = ScaleUtils::snapMidiToScale(
                midi, owner_.selectedScaleMode, owner_.selectedScaleRootNote, refHz);
            if (std::abs(midi - targetMidi) > threshold)
            {
                const int roundedMidi = static_cast<int>(std::round(midi - refOffset));
                juce::String reason;
                if (!ScaleUtils::isPitchClassInScale(
                        owner_.selectedScaleMode, roundedMidi, owner_.selectedScaleRootNote))
                {
                    const int targetNote = static_cast<int>(std::round(targetMidi - refOffset));
                    reason = TR("a11y.out_of_scale_target")
                                 .replace("{note}", MusicalSpeechFormatter::midiNoteName(targetNote));
                }
                return {true, reason};
            }
            return {};
        }

        const float targetMidi = ScaleUtils::snapMidiToSemitone(midi, refHz);
        if (std::abs(midi - targetMidi) > threshold)
            return {true, {}};
        return {};
    };

    auto formatHitMessage = [&](int index, int total, float midi, const juce::String& reason, bool wrapped)
    {
        juce::String msg;
        if (wrapped)
            msg += TR(step > 0 ? "a11y.wrapped_from_start" : "a11y.wrapped_from_end") + ": ";
        msg += TR("a11y.note_of")
                   .replace("{index}", juce::String(index + 1))
                   .replace("{total}", juce::String(total)) +
               ", " + MusicalSpeechFormatter::formatPitchAndCents(midi, refHz);
        if (reason.isNotEmpty())
            msg += ", " + reason;
        return msg;
    };

    if (owner_.isPolyphonicActive())
    {
        auto& layer = owner_.getPolyphonicLayer();
        const auto ordered = layer.getOrderedNotesForNavigation();
        if (ordered.empty())
        {
            announce(TR("a11y.no_notes"));
            return true;
        }

        const int total = static_cast<int>(ordered.size());
        const bool hasFocus = polyFocusOrderIndex_ >= 0 && polyFocusOrderIndex_ < total;
        int startIdx = 0;
        if (hasFocus)
        {
            startIdx = polyFocusOrderIndex_ + step;
        }
        else if (step > 0)
        {
            startIdx = 0;
            for (int i = 0; i < total; ++i)
            {
                if (ordered[static_cast<size_t>(i)].startSeconds >= cursor - 1.0e-3)
                {
                    startIdx = i;
                    break;
                }
            }
        }
        else
        {
            startIdx = total - 1;
            for (int i = total - 1; i >= 0; --i)
            {
                if (ordered[static_cast<size_t>(i)].startSeconds <= cursor + 1.0e-3)
                {
                    startIdx = i;
                    break;
                }
            }
        }

        const int maxChecks = hasFocus ? (total - 1) : total;
        bool wrapped = false;
        int idx = startIdx;
        for (int checked = 0; checked < maxChecks; ++checked, idx += step)
        {
            if (idx >= total)
            {
                idx = 0;
                wrapped = true;
            }
            else if (idx < 0)
            {
                idx = total - 1;
                wrapped = true;
            }

            const auto& n = ordered[static_cast<size_t>(idx)];
            if (n.muted)
                continue;
            const auto res = checkOutOfTune(n.midi, n.startSeconds, n.endSeconds, 0.15f);
            if (res.isOutOfTune)
            {
                polyAnchorOrderIndex_ = idx;
                polyFocusOrderIndex_ = idx;
                layer.select(n.key, false);
                ensureNoteVisibleInViewport(n.startSeconds, n.endSeconds, n.midi);
                owner_.repaint();
                if (autoPreviewOnNavigate_)
                {
                    const int sf = std::max(0, secondsToFrames(static_cast<float>(n.startSeconds)));
                    const int ef = std::max(sf + 1, secondsToFrames(static_cast<float>(n.endSeconds)));
                    playSingleNoteAutoPreview(sf, ef);
                }
                announce(formatHitMessage(idx, total, n.midi, res.reason, wrapped));
                return true;
            }
        }

        announce(TR("a11y.all_notes_in_tune"));
        return true;
    }

    const auto ordered = getOrderedVocalNotes();
    if (ordered.empty())
    {
        announce(TR("a11y.no_notes"));
        return true;
    }

    const auto& audioData = proj->getAudioData();
    const int total = static_cast<int>(ordered.size());
    const int curIdx = findFocusedVocalIndex(ordered);
    const bool hasFocus = curIdx >= 0 && curIdx < total;

    int startIdx = 0;
    if (hasFocus)
    {
        startIdx = curIdx + step;
    }
    else if (step > 0)
    {
        startIdx = 0;
        for (int i = 0; i < total; ++i)
        {
            if (framesToSeconds(ordered[static_cast<size_t>(i)]->getStartFrame()) >= cursor - 1.0e-3)
            {
                startIdx = i;
                break;
            }
        }
    }
    else
    {
        startIdx = total - 1;
        for (int i = total - 1; i >= 0; --i)
        {
            if (framesToSeconds(ordered[static_cast<size_t>(i)]->getStartFrame()) <= cursor + 1.0e-3)
            {
                startIdx = i;
                break;
            }
        }
    }

    // Filter out short transients (< 60 ms) and mostly unvoiced/sibilant fragments.
    auto isMostlyUnvoicedOrSibilant = [&](const Note& note) -> bool
    {
        if (audioData.voicedMask.empty())
            return false;
        const int sf = std::max(0, note.getStartFrame());
        const int ef = std::min(static_cast<int>(audioData.voicedMask.size()), note.getEndFrame());
        const int len = ef - sf;
        if (len <= 0)
            return false;
        int cleanVoiced = 0;
        for (int f = sf; f < ef; ++f)
        {
            const bool voiced = audioData.voicedMask[static_cast<size_t>(f)];
            const bool cleanLabel = static_cast<size_t>(f) >= audioData.breathSibilance.size() ||
                                    audioData.breathSibilance[static_cast<size_t>(f)] == 0;
            if (voiced && cleanLabel)
                ++cleanVoiced;
        }
        return cleanVoiced < 3 && (static_cast<float>(cleanVoiced) / static_cast<float>(len)) < 0.35f;
    };

    const int maxChecks = hasFocus ? (total - 1) : total;
    bool wrapped = false;
    int idx = startIdx;
    for (int checked = 0; checked < maxChecks; ++checked, idx += step)
    {
        if (idx >= total)
        {
            idx = 0;
            wrapped = true;
        }
        else if (idx < 0)
        {
            idx = total - 1;
            wrapped = true;
        }

        Note* note = ordered[static_cast<size_t>(idx)];
        const double durSec = framesToSeconds(note->getDurationFrames());
        if (durSec < 0.06 || isMostlyUnvoicedOrSibilant(*note))
            continue;

        const float threshold = (durSec < 0.13) ? 0.30f : 0.15f;
        const float midi = note->getAdjustedMidiNote();
        const double startSec = framesToSeconds(note->getStartFrame());
        const double endSec = framesToSeconds(note->getEndFrame());
        const auto res = checkOutOfTune(midi, startSec, endSec, threshold);
        if (res.isOutOfTune)
        {
            proj->deselectAllNotes();
            vocalAnchorIndex_ = idx;
            vocalFocusIndex_ = idx;
            note->setSelected(true);
            ensureNoteVisibleInViewport(startSec, endSec, midi);
            owner_.updatePitchToolHandlesFromSelection();
            owner_.updatePreviewButtonBounds();
            if (owner_.onNoteSelected)
                owner_.onNoteSelected(note);
            owner_.repaint();
            if (autoPreviewOnNavigate_)
                playSingleNoteAutoPreview(note->getStartFrame(), note->getEndFrame());
            announce(formatHitMessage(idx, total, midi, res.reason, wrapped));
            return true;
        }
    }

    announce(TR("a11y.all_notes_in_tune"));
    return true;
}

bool PianoRollAccessibilityController::navigatePolyphonicChordGroup(int direction)
{
    auto* proj = owner_.getProject();
    if (proj == nullptr || !owner_.isPolyphonicActive())
        return false;

    auto& layer = owner_.getPolyphonicLayer();
    const auto ordered = layer.getOrderedNotesForNavigation();
    if (ordered.empty())
    {
        announce(TR("a11y.no_notes"));
        return true;
    }

    const int refHz = proj->getPitchReferenceHz();
    const int step = direction >= 0 ? 1 : -1;
    const int curIdx = (polyFocusOrderIndex_ >= 0 && polyFocusOrderIndex_ < static_cast<int>(ordered.size()))
                           ? polyFocusOrderIndex_
                           : (step > 0 ? -1 : static_cast<int>(ordered.size()));

    const double curStart = (curIdx >= 0 && curIdx < static_cast<int>(ordered.size()))
                                ? ordered[static_cast<size_t>(curIdx)].startSeconds
                                : -1.0e9;

    int targetIdx = -1;
    for (int i = curIdx + step; i >= 0 && i < static_cast<int>(ordered.size()); i += step)
    {
        if (std::abs(ordered[static_cast<size_t>(i)].startSeconds - curStart) > 0.03)
        {
            targetIdx = i;
            break;
        }
    }

    if (targetIdx < 0)
        return true; // Stay silent at chord list boundaries.

    // When stepping backward, land on the first note of the target cluster.
    if (step < 0)
    {
        const double clusterStart = ordered[static_cast<size_t>(targetIdx)].startSeconds;
        while (targetIdx > 0 &&
               std::abs(ordered[static_cast<size_t>(targetIdx - 1)].startSeconds - clusterStart) <= 0.03)
        {
            --targetIdx;
        }
    }

    const auto& target = ordered[static_cast<size_t>(targetIdx)];
    polyAnchorOrderIndex_ = targetIdx;
    polyFocusOrderIndex_ = targetIdx;
    layer.select(target.key, false);
    ensureNoteVisibleInViewport(target.startSeconds, target.endSeconds, target.midi);
    owner_.repaint();

    if (autoPreviewOnNavigate_ && !target.muted)
    {
        const int sf = std::max(0, secondsToFrames(static_cast<float>(target.startSeconds)));
        const int ef = std::max(sf + 1, secondsToFrames(static_cast<float>(target.endSeconds)));
        playSingleNoteAutoPreview(sf, ef);
    }

    int clusterCount = 0;
    for (const auto& entry : ordered)
    {
        if (std::abs(entry.startSeconds - target.startSeconds) <= 0.03)
            ++clusterCount;
    }

    juce::String msg = MusicalSpeechFormatter::formatPitchAndCents(target.midi, refHz);
    if (clusterCount > 1)
        msg += ", " + TR("a11y.chord_group").replace("{count}", juce::String(clusterCount));
    announce(msg);
    return true;
}

bool PianoRollAccessibilityController::selectNoteAtPlayhead()
{
    breathNavigationMode_ = false;
    focusedBreathKey_ = -1;
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return false;

    const double cursor = getEffectiveCursorProjectSeconds();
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
    // Ctrl/Cmd+Up/Down = standard step, Ctrl/Cmd+Shift = fine step (1 cent / fine),
    // Alt/Option+Shift+Up/Down = coarse step (octave / 10x).
    const bool shift = mods.isShiftDown();
    const bool alt = mods.isAltDown();
    const bool ctrl = mods.isCommandDown() || mods.isCtrlDown();
    const bool fine = ctrl && shift && !alt;
    const bool coarse = alt && shift;

    if (breathNavigationMode_ && focusedBreathKey_ >= 0 && !owner_.isPolyphonicActive())
        return adjustBreathGain(direction, coarse, fine);

    if (owner_.isPolyphonicActive())
    {
        PropertyMode effectiveMode = activeProperty_;
        if (effectiveMode == PropertyMode::Pitch && fine)
            effectiveMode = PropertyMode::FinePitch;
        return adjustPolyphonicProperty(effectiveMode, direction, coarse, fine);
    }

    switch (activeProperty_)
    {
        case PropertyMode::Pitch:
        {
            if (fine)
                return adjustVocalPitchSemitones(static_cast<float>(direction) * 0.01f, true);
            const int steps = coarse ? 12 : 1;
            return adjustVocalPitchSemitones(static_cast<float>(direction * steps), false);
        }

        case PropertyMode::FinePitch:
        {
            const float cents = coarse ? 10.0f : 1.0f;
            return adjustVocalPitchSemitones(static_cast<float>(direction) * (cents / 100.0f), true);
        }

        case PropertyMode::NoteStart:
            return adjustVocalTiming(true, false, direction, coarse, fine);

        case PropertyMode::NoteEnd:
            return adjustVocalTiming(false, true, direction, coarse, fine);

        case PropertyMode::NoteDuration:
            return adjustVocalTiming(false, true, direction, coarse, fine);

        case PropertyMode::Amplitude:
            return adjustVocalGainOrSibilant(false, direction, coarse, fine);

        case PropertyMode::SibilantBalance:
            return adjustVocalGainOrSibilant(true, direction, coarse, fine);

        case PropertyMode::PitchDrift:
        case PropertyMode::Vibrato:
        case PropertyMode::Formant:
        case PropertyMode::TiltLeft:
        case PropertyMode::TiltRight:
        case PropertyMode::SmoothLeft:
        case PropertyMode::SmoothRight:
            return adjustVocalTransform(activeProperty_, direction, coarse, fine);
    }
    return false;
}

bool PianoRollAccessibilityController::adjustPitchChromaticStep(int direction)
{
    const int dir = direction >= 0 ? 1 : -1;
    if (owner_.isPolyphonicActive())
        return adjustPolyphonicProperty(PropertyMode::Pitch, dir, false, false);
    return adjustVocalPitchSemitones(static_cast<float>(dir), false, /*bypassScaleSnap=*/true);
}

bool PianoRollAccessibilityController::adjustVocalPitchSemitones(float deltaSemitones,
                                                                 bool fineCents,
                                                                 bool bypassScaleSnap)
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

    const int refHz = proj->getPitchReferenceHz();
    const bool useScaleSteps = !fineCents &&
                               !bypassScaleSnap &&
                               std::abs(std::abs(deltaSemitones) - 1.0f) < 1.0e-4f &&
                               owner_.snapToSemitoneDrag &&
                               owner_.dragSnapMode == DragSnapMode::Scale &&
                               owner_.selectedScaleMode != ScaleMode::Chromatic &&
                               owner_.selectedScaleMode != ScaleMode::None;

    const bool anyMoved = owner_.nudgeSelectedNotesBySemitones(
        deltaSemitones, useScaleSteps, /*commitNow=*/false);

    if (!anyMoved)
    {
        announce(MusicalSpeechFormatter::formatPitchAndCents(
            selected.front()->getAdjustedMidiNote(), refHz));
        return true;
    }

    if (owner_.onNoteDragAudition)
        owner_.onNoteDragAudition(*selected.front());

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
    else if (moveStart != moveEnd)
    {
        if (const auto refHint = buildReferenceEdgeHint(startSec, endSec, moveStart);
            refHint.isNotEmpty())
            msg += ", " + refHint;
    }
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
    else if (mode == PropertyMode::NoteEnd || mode == PropertyMode::NoteDuration)
        changed = layer.stretchSelectionEdgeSeconds(false, static_cast<double>(direction) * stepSec);

    owner_.repaint();
    juce::String msg = propertyName(mode) + " " + currentPropertyValueString(mode);
    if (!changed)
        msg += " " + TR("a11y.limit");
    else if (mode == PropertyMode::NoteStart || mode == PropertyMode::NoteEnd)
    {
        if (const auto& sel = layer.getSelection(); !sel.empty())
        {
            if (const auto info = layer.getNoteInfo(getFocusedPolyNoteKey(layer, polyFocusOrderIndex_)))
            {
                if (const auto refHint = buildReferenceEdgeHint(
                        info->startSeconds, info->endSeconds, mode == PropertyMode::NoteStart);
                    refHint.isNotEmpty())
                    msg += ", " + refHint;
            }
        }
    }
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
        const auto& layer = owner_.getPolyphonicLayer();
        if (const auto info = layer.getNoteInfo(getFocusedPolyNoteKey(layer, polyFocusOrderIndex_)))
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
                *proj, notesToSnap, oldMidis, oldOffsets, newMidis,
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

    const double cursor = getEffectiveCursorProjectSeconds();
    Note* target = selected.front();
    if (selected.size() > 1)
    {
        const auto hit = std::find_if(selected.begin(), selected.end(), [cursor](const Note* note)
        {
            return cursor >= framesToSeconds(note->getStartFrame()) &&
                   cursor < framesToSeconds(note->getEndFrame());
        });
        if (hit != selected.end())
            target = *hit;
        else
        {
            const auto ordered = getOrderedVocalNotes();
            const int focus = findFocusedVocalIndex(ordered);
            if (focus >= 0)
                target = ordered[static_cast<size_t>(focus)];
        }
    }
    const int startFrame = target->getStartFrame();
    const int endFrame = target->getEndFrame();
    if (endFrame - startFrame < 2)
    {
        announce(TR("a11y.note_too_short_split"));
        return true;
    }

    int splitFrame = secondsToFrames(static_cast<float>(cursor));
    bool usedCursor = (splitFrame > startFrame + 1 && splitFrame < endFrame - 1);
    bool usedPitchJump = false;

    if (!usedCursor)
    {
        // When the playhead is outside the note, split at the largest voiced F0 pitch
        // jump inside the note rather than blindly bisecting it.
        const auto& f0 = proj->getAudioData().f0;
        const int margin = std::max(2, (endFrame - startFrame) / 8);
        const int searchStart = std::max(startFrame + margin, 1);
        const int searchEnd = std::min(endFrame - margin, static_cast<int>(f0.size()) - 1);
        double bestJumpSemitones = 0.05;
        int bestFrame = -1;
        for (int f = searchStart; f < searchEnd; ++f)
        {
            const float prev = f0[static_cast<size_t>(f - 1)];
            const float cur = f0[static_cast<size_t>(f)];
            if (prev > 20.0f && cur > 20.0f)
            {
                const double jump = std::abs(12.0 * std::log2(static_cast<double>(cur) / static_cast<double>(prev)));
                if (jump > bestJumpSemitones)
                {
                    bestJumpSemitones = jump;
                    bestFrame = f;
                }
            }
        }
        if (bestFrame > startFrame && bestFrame < endFrame)
        {
            splitFrame = bestFrame;
            usedPitchJump = true;
        }
        else
        {
            splitFrame = startFrame + (endFrame - startFrame) / 2;
        }
    }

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
            const auto pitchStr = MusicalSpeechFormatter::formatPitchAndCents(
                ordered[i]->getAdjustedMidiNote(), refHz);
            const char* key = usedCursor ? "a11y.split_at_cursor"
                                         : (usedPitchJump ? "a11y.split_at_pitch_jump"
                                                          : "a11y.split_note_pitch");
            announce(TR(key).replace("{pitch}", pitchStr));
            return true;
        }
    }

    owner_.repaint();
    announce(TR("a11y.split_note"));
    return true;
}

namespace
{
struct RefNoteEntry
{
    double startSec = 0.0;
    double endSec = 0.0;
    float midi = 0.0f;
};

struct RefTrackGroup
{
    juce::String groupKey;
    juce::String name;
    std::vector<RefNoteEntry> notes;
};

juce::String formatIntervalLabel(float diffSemitones)
{
    const int rounded = static_cast<int>(std::lround(diffSemitones));
    const int absSt = std::abs(rounded);
    if (absSt == 0)
    {
        const int cents = static_cast<int>(std::lround(diffSemitones * 100.0f));
        if (std::abs(cents) <= 2)
            return TR("a11y.ref.unison");
        const juce::String sign = cents > 0 ? "+" : "";
        return TR("a11y.ref.unison") + " (" + sign + juce::String(cents) + " " + TR("a11y.cents") + ")";
    }

    const juce::String sign = rounded > 0 ? "+" : "-";
    const char* key = nullptr;
    switch (absSt)
    {
        case 1:  key = "a11y.ref.interval_m2"; break;
        case 2:  key = "a11y.ref.interval_M2"; break;
        case 3:  key = "a11y.ref.interval_m3"; break;
        case 4:  key = "a11y.ref.interval_M3"; break;
        case 5:  key = "a11y.ref.interval_P4"; break;
        case 6:  key = "a11y.ref.interval_tritone"; break;
        case 7:  key = "a11y.ref.interval_P5"; break;
        case 8:  key = "a11y.ref.interval_m6"; break;
        case 9:  key = "a11y.ref.interval_M6"; break;
        case 10: key = "a11y.ref.interval_m7"; break;
        case 11: key = "a11y.ref.interval_M7"; break;
        case 12: key = "a11y.ref.interval_octave"; break;
        default: break;
    }
    if (key != nullptr)
        return sign + TR(key);
    return TR("a11y.ref.interval_semitones")
        .replace("{sign}", sign)
        .replace("{count}", juce::String(absSt));
}

juce::String formatEdgeDeltaDetailed(int diffMs, bool isStart)
{
    constexpr int kSyncThresholdMs = 10;
    if (std::abs(diffMs) <= kSyncThresholdMs)
        return TR(isStart ? "a11y.ref.start_sync" : "a11y.ref.end_sync");
    if (isStart)
        return TR(diffMs > 0 ? "a11y.ref.start_later" : "a11y.ref.start_earlier")
            .replace("{ms}", juce::String(std::abs(diffMs)));
    return TR(diffMs > 0 ? "a11y.ref.end_later" : "a11y.ref.end_earlier")
        .replace("{ms}", juce::String(std::abs(diffMs)));
}

juce::String formatEdgeDeltaShort(int diffMs)
{
    constexpr int kSyncThresholdMs = 10;
    if (std::abs(diffMs) <= kSyncThresholdMs)
        return TR("a11y.ref.in_sync");
    return TR("a11y.ref.ms_short")
        .replace("{sign}", diffMs > 0 ? "+" : "-")
        .replace("{ms}", juce::String(std::abs(diffMs)));
}

void collectReferenceTracks(const PianoRollComponent& owner,
                            bool trackViewMode,
                            const MainViewRegionPreviewList& regionPreviews,
                            bool midiReferenceVisible,
                            const std::vector<MidiReference::Note>& midiReferenceNotes,
                            const MidiReference::Placement& placement,
                            int refHz,
                            std::vector<RefTrackGroup>& outGroups)
{
    outGroups.clear();

    // 1. Pinned ARA reference tracks (active only in Track View).
    if (trackViewMode && regionPreviews != nullptr)
    {
        for (const auto& region : *regionPreviews)
        {
            if (!region.pinned)
                continue;
            const juce::String trackName =
                region.name.isNotEmpty() ? region.name : TR("tooltip.reference_track");
            const juce::String groupKey =
                region.trackKey.isNotEmpty() ? region.trackKey : trackName;
            RefTrackGroup* group = nullptr;
            for (auto& existing : outGroups)
            {
                if (existing.groupKey == groupKey)
                {
                    group = &existing;
                    break;
                }
            }
            if (group == nullptr)
            {
                outGroups.push_back({groupKey, trackName, {}});
                group = &outGroups.back();
            }
            if (!region.notes.empty())
            {
                for (const auto& n : region.notes)
                {
                    const double s = owner.timelineToProject(n.startSeconds);
                    const double e = owner.timelineToProject(n.endSeconds);
                    if (e > s + 1.0e-4)
                        group->notes.push_back({s, e, n.midi});
                }
            }
            else if (region.project != nullptr)
            {
                // Restored polyphonic takes keep drawing notes in region.project while
                // region.notes stays empty until full analysis runs.
                const double shift = region.projectHostOffsetSeconds;
                if (const auto take = region.project->getPolyphonicTake();
                    take != nullptr && take->hasAnalysis())
                {
                    const auto& analysis = *take->analysis;
                    const auto& edits = region.project->getPolyphonicEdits();
                    polyphonic::forEachNoteAsEdited(
                        analysis, edits, [&](int, int i, const polyphonic::NoteEdit& edit)
                        {
                            if (edit.mute)
                                return;
                            const auto& note = analysis.notes[static_cast<size_t>(i)];
                            const auto map = polyphonic::stretchMap(analysis, i, edit);
                            const double lastOut =
                                map.cuts() ? map.end + 1.0 : map.outputFrame(note.endFrame + 1.0);
                            const double hostStart = std::max(
                                region.startSeconds,
                                analysis.frameToSeconds(note.startFrame) + edit.timeOffsetSeconds + shift);
                            const double hostEnd = std::min(
                                region.endSeconds,
                                analysis.frameToSeconds(lastOut) + edit.timeOffsetSeconds + shift);
                            const double s = owner.timelineToProject(hostStart);
                            const double e = owner.timelineToProject(hostEnd);
                            if (e > s + 1.0e-4)
                                group->notes.push_back({s, e, note.medianMidi() + edit.semitones});
                        });
                }
                else
                {
                    for (const auto& note : region.project->getNotes())
                    {
                        if (note.isRest())
                            continue;
                        const double hostStart = std::max(
                            region.startSeconds, framesToSeconds(note.getVisualStartFrame()) + shift);
                        const double hostEnd = std::min(
                            region.endSeconds, framesToSeconds(note.getVisualEndFrame()) + shift);
                        const double s = owner.timelineToProject(hostStart);
                        const double e = owner.timelineToProject(hostEnd);
                        if (e > s + 1.0e-4)
                            group->notes.push_back({s, e, note.getAdjustedMidiNote()});
                    }
                }
            }
        }
    }

    // 2. MIDI Reference (when loaded and visible).
    if (midiReferenceVisible && !midiReferenceNotes.empty() &&
        owner.getProject() != nullptr)
    {
        const float refOffset = ScaleUtils::getReferenceOffsetSemitones(refHz);
        RefTrackGroup midiGroup { "midi", TR("param.midi_ref"), {} };
        for (const auto& n : midiReferenceNotes)
        {
            const double s = std::max(placement.start, n.startSeconds + placement.origin);
            const double e = std::min(placement.end, n.endSeconds + placement.origin);
            if (e > s + 1.0e-4)
                midiGroup.notes.push_back({s, e, static_cast<float>(n.midiPitch) + refOffset});
        }
        if (!midiGroup.notes.empty())
            outGroups.push_back(std::move(midiGroup));
    }
}
} // namespace

juce::String PianoRollAccessibilityController::buildReferenceSummary(double noteStartSec,
                                                                     double noteEndSec,
                                                                     float noteMidi,
                                                                     int refHz,
                                                                     bool brief) const
{
    std::vector<RefTrackGroup> groups;
    const auto placement = owner_.getProject() != nullptr
                               ? owner_.getMidiReferencePlacement()
                               : MidiReference::Placement{};
    collectReferenceTracks(owner_, owner_.trackViewMode, owner_.regionPreviews,
                           owner_.midiReferenceVisible, owner_.midiReferenceNotes,
                           placement, refHz, groups);
    if (groups.empty())
        return {};

    const double noteDur = std::max(0.001, noteEndSec - noteStartSec);
    const double minOverlap = std::min(0.015, noteDur * 0.15);

    juce::StringArray parts;
    for (const auto& group : groups)
    {
        std::vector<RefNoteEntry> overlapping;
        for (const auto& n : group.notes)
        {
            const double ov = std::min(noteEndSec, n.endSec) - std::max(noteStartSec, n.startSec);
            if (ov > minOverlap)
                overlapping.push_back(n);
        }

        if (overlapping.empty())
        {
            if (brief)
                continue;
            // Search for the nearest reference note within 150 ms to catch early/late entries.
            const RefNoteEntry* nearest = nullptr;
            double bestDist = 0.15;
            bool isLater = false;
            for (const auto& n : group.notes)
            {
                if (n.startSec >= noteEndSec && (n.startSec - noteEndSec) < bestDist)
                {
                    bestDist = n.startSec - noteEndSec;
                    nearest = &n;
                    isLater = true;
                }
                else if (n.endSec <= noteStartSec && (noteStartSec - n.endSec) < bestDist)
                {
                    bestDist = noteStartSec - n.endSec;
                    nearest = &n;
                    isLater = false;
                }
            }
            juce::String info = TR("a11y.ref.silence");
            if (nearest != nullptr)
            {
                const int ms = static_cast<int>(std::lround(bestDist * 1000.0));
                info += ", " + TR(isLater ? "a11y.ref.nearest_later" : "a11y.ref.nearest_earlier")
                                   .replace("{note}", MusicalSpeechFormatter::splitMidiToNoteAndCents(nearest->midi, refHz).noteName)
                                   .replace("{ms}", juce::String(ms));
            }
            parts.add(TR("a11y.ref.prefix").replace("{name}", group.name).replace("{info}", info));
            continue;
        }

        std::sort(overlapping.begin(), overlapping.end(),
                  [](const RefNoteEntry& a, const RefNoteEntry& b)
                  {
                      if (a.startSec != b.startSec)
                          return a.startSec < b.startSec;
                      return a.midi < b.midi;
                  });

        // Group notes starting within 35 ms into simultaneous clusters (chords) so
        // polyphonic reference chords are distinguished from consecutive syllables.
        std::vector<std::vector<RefNoteEntry>> clusters;
        for (const auto& n : overlapping)
        {
            if (clusters.empty() || (n.startSec - clusters.back().front().startSec) > 0.035)
                clusters.push_back({n});
            else
                clusters.back().push_back(n);
        }

        juce::String info;
        if (clusters.size() == 1 && clusters[0].size() == 1)
        {
            // Cases 1 and 3: 1-to-1 match or part of a longer reference note.
            const auto& ref = clusters[0][0];
            const juce::String refPitch = MusicalSpeechFormatter::splitMidiToNoteAndCents(ref.midi, refHz).noteName;
            const juce::String interval = formatIntervalLabel(noteMidi - ref.midi);
            const int startDiffMs = static_cast<int>(std::lround((noteStartSec - ref.startSec) * 1000.0));
            const int endDiffMs = static_cast<int>(std::lround((noteEndSec - ref.endSec) * 1000.0));

            if (brief)
            {
                info = refPitch + " " + interval + ", " + formatEdgeDeltaShort(startDiffMs);
            }
            else
            {
                info = refPitch + ", " + interval;
                if (startDiffMs > 150)
                    info += ", " + TR("a11y.ref.started_earlier").replace("{ms}", juce::String(startDiffMs));
                else
                    info += ", " + formatEdgeDeltaDetailed(startDiffMs, true);

                if (endDiffMs < -150)
                    info += ", " + TR("a11y.ref.extends_further").replace("{ms}", juce::String(-endDiffMs));
                else
                    info += ", " + formatEdgeDeltaDetailed(endDiffMs, false);
            }
        }
        else if (clusters.size() == 1 && clusters[0].size() > 1)
        {
            // Case 4: polyphonic reference chord.
            auto chord = clusters[0];
            std::sort(chord.begin(), chord.end(),
                      [](const RefNoteEntry& a, const RefNoteEntry& b) { return a.midi < b.midi; });
            juce::StringArray names;
            const RefNoteEntry* nearest = &chord[0];
            float bestDiff = std::abs(noteMidi - chord[0].midi);
            for (const auto& n : chord)
            {
                if (names.size() < 5)
                    names.add(MusicalSpeechFormatter::splitMidiToNoteAndCents(n.midi, refHz).noteName);
                const float d = std::abs(noteMidi - n.midi);
                if (d < bestDiff)
                {
                    bestDiff = d;
                    nearest = &n;
                }
            }
            const juce::String chordStr = names.joinIntoString(", ");
            const juce::String nearestName = MusicalSpeechFormatter::splitMidiToNoteAndCents(nearest->midi, refHz).noteName;
            if (bestDiff < 0.35f)
                info = TR("a11y.ref.chord_match")
                           .replace("{notes}", chordStr)
                           .replace("{note}", nearestName);
            else
                info = TR("a11y.ref.chord_nearest")
                           .replace("{notes}", chordStr)
                           .replace("{note}", nearestName)
                           .replace("{interval}", formatIntervalLabel(noteMidi - nearest->midi));
        }
        else
        {
            // Case 2: one selected note spans 2+ consecutive reference syllables.
            juce::StringArray noteNames;
            for (const auto& c : clusters)
            {
                if (noteNames.size() < 5)
                    noteNames.add(MusicalSpeechFormatter::splitMidiToNoteAndCents(c.front().midi, refHz).noteName);
            }
            const int firstSplitMs = std::max(
                0, static_cast<int>(std::lround((clusters[1].front().startSec - noteStartSec) * 1000.0)));
            if (brief)
            {
                info = TR("a11y.ref.multi_notes_brief")
                           .replace("{count}", juce::String(clusters.size()))
                           .replace("{notes}", noteNames.joinIntoString(", "));
            }
            else
            {
                const int startDiffMs = static_cast<int>(
                    std::lround((noteStartSec - clusters.front().front().startSec) * 1000.0));
                double lastEndSec = clusters.back().front().endSec;
                for (const auto& n : clusters.back())
                    lastEndSec = std::max(lastEndSec, n.endSec);
                const int endDiffMs = static_cast<int>(
                    std::lround((noteEndSec - lastEndSec) * 1000.0));
                info = TR("a11y.ref.multi_notes")
                           .replace("{count}", juce::String(clusters.size()))
                           .replace("{notes}", noteNames.joinIntoString(", "))
                           .replace("{ms}", juce::String(firstSplitMs)) +
                       ", " + formatEdgeDeltaDetailed(startDiffMs, true) +
                       ", " + formatEdgeDeltaDetailed(endDiffMs, false);
            }
        }

        parts.add(TR("a11y.ref.prefix").replace("{name}", group.name).replace("{info}", info));
    }

    return parts.joinIntoString("; ");
}

juce::String PianoRollAccessibilityController::buildReferenceEdgeHint(double noteStartSec,
                                                                      double noteEndSec,
                                                                      bool isStartEdge) const
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
        return {};
    std::vector<RefTrackGroup> groups;
    const auto placement = owner_.getMidiReferencePlacement();
    collectReferenceTracks(owner_, owner_.trackViewMode, owner_.regionPreviews,
                           owner_.midiReferenceVisible, owner_.midiReferenceNotes,
                           placement, proj->getPitchReferenceHz(), groups);
    if (groups.empty())
        return {};

    // Use the first pinned track with overlap for a concise timing delta ("+15 ms" / "in sync").
    const double noteDur = std::max(0.001, noteEndSec - noteStartSec);
    const double minOverlap = std::min(0.015, noteDur * 0.15);
    for (const auto& group : groups)
    {
        double firstStart = 1.0e18;
        double lastEnd = -1.0e18;
        bool found = false;
        for (const auto& n : group.notes)
        {
            const double ov = std::min(noteEndSec, n.endSec) - std::max(noteStartSec, n.startSec);
            if (ov > minOverlap)
            {
                firstStart = std::min(firstStart, n.startSec);
                lastEnd = std::max(lastEnd, n.endSec);
                found = true;
            }
        }
        if (found)
        {
            const int diffMs = static_cast<int>(std::lround(
                ((isStartEdge ? (noteStartSec - firstStart) : (noteEndSec - lastEnd)) * 1000.0)));
            return formatEdgeDeltaShort(diffMs);
        }
    }
    return {};
}

bool PianoRollAccessibilityController::speakReferenceComparison() const
{
    auto* proj = owner_.getProject();
    if (proj == nullptr)
    {
        announce(TR("a11y.no_audio"));
        return true;
    }

    const int refHz = proj->getPitchReferenceHz();
    double startSec = 0.0;
    double endSec = 0.0;
    float midi = 60.0f;

    if (owner_.isPolyphonicActive())
    {
        const auto& layer = owner_.getPolyphonicLayer();
        const auto& sel = layer.getSelection();
        if (sel.empty())
        {
            announce(TR("param.no_selection"));
            return true;
        }
        const auto info = layer.getNoteInfo(getFocusedPolyNoteKey(layer, polyFocusOrderIndex_));
        if (!info)
        {
            announce(TR("param.no_selection"));
            return true;
        }
        startSec = info->startSeconds;
        endSec = info->endSeconds;
        midi = info->midi;
    }
    else
    {
        const auto ordered = getOrderedVocalNotes();
        const int idx = findFocusedVocalIndex(ordered);
        if (idx < 0 || ordered.empty())
        {
            announce(TR("param.no_selection"));
            return true;
        }
        const Note* note = ordered[static_cast<size_t>(idx)];
        startSec = framesToSeconds(note->getStartFrame());
        endSec = framesToSeconds(note->getEndFrame());
        midi = note->getAdjustedMidiNote();
    }

    const auto summary = buildReferenceSummary(startSec, endSec, midi, refHz, /*brief=*/false);
    if (summary.isNotEmpty())
    {
        announce(summary);
        return true;
    }

    // In Clip View reference track previews are cleared to nullptr; prompt to enable Track View.
    if (!owner_.trackViewMode)
    {
        announce(TR("a11y.ref.need_track_view"));
        return true;
    }
    announce(TR("a11y.ref.none"));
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
        const auto& layer = owner_.getPolyphonicLayer();
        if (const auto info = layer.getNoteInfo(getFocusedPolyNoteKey(layer, polyFocusOrderIndex_)))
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

    if (!owner_.hasResettableEdits(*selected.front()))
    {
        announce(TR("a11y.no_edits_to_restore"));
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
        const auto& layer = owner_.getPolyphonicLayer();
        if (const auto info = layer.getNoteInfo(getFocusedPolyNoteKey(layer, polyFocusOrderIndex_)))
        {
            juce::String msg = MusicalSpeechFormatter::formatPitchAndCents(info->midi, refHz);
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

        const int key = getFocusedPolyNoteKey(layer, polyFocusOrderIndex_, ordered);
        const auto it = std::find_if(ordered.begin(), ordered.end(),
                                     [key](const auto& note) { return note.key == key; });
        if (it == ordered.end())
        {
            announce(TR("param.no_selection"));
            return;
        }
        const int orderIdx = static_cast<int>(it - ordered.begin());
        const auto& info = *it;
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
        if (const auto refBrief = buildReferenceSummary(info.startSeconds, info.endSeconds, info.midi, refHz, true);
            refBrief.isNotEmpty())
            msg += ", " + refBrief;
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
    if (const auto refBrief = buildReferenceSummary(startSec, endSec, note->getAdjustedMidiNote(), refHz, true);
        refBrief.isNotEmpty())
        msg += ", " + refBrief;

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
    announce(localizeModifierNames(TR("a11y.help_full")));
}

} // namespace AccessibilityUI
