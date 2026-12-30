#pragma once

#include "../../JuceHeader.h"
#include "../../Models/Project.h"
#include "../../Utils/TransformParams.h"

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <vector>

class PianoRollComponent;

namespace AccessibilityUI
{

/**
 * Approach B Accessibility Controller for PianoRollComponent.
 *
 * Provides keyboard-only navigation, note selection, multi-property pitch/timing/expression
 * editing, coalesced undo/resynthesis commits, and live screen-reader announcements
 * (via ScreenReaderAnnouncer without stealing keyboard focus)
 * with zero visual changes to the existing interface.
 */
class PianoRollAccessibilityController final : private juce::Timer
{
public:
    enum class PropertyMode
    {
        Pitch = 0,
        FinePitch,
        NoteStart,
        NoteEnd,
        NoteDuration,
        PitchDrift,
        Vibrato,
        Formant,
        Amplitude,
        SibilantBalance,
        TiltLeft,
        TiltRight,
        SmoothLeft,
        SmoothRight
    };

    explicit PianoRollAccessibilityController(PianoRollComponent& owner);
    ~PianoRollAccessibilityController() override;

    /** Creates the single Approach B AccessibilityHandler for PianoRollComponent. */
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler();

    /** Handles piano-roll keyboard navigation and editing. Returns true if consumed. */
    bool handleKeyPress(const juce::KeyPress& key);

    /** Executes an accessibility CommandID registered in ApplicationCommandManager. */
    bool executeCommand(juce::CommandID commandID);

    /** Flushes any in-progress coalesced nudge edit (call before undo/redo/project change). */
    void flushPendingCommit();

    /** Called when PianoRollComponent binds a new Project*. */
    void onProjectChanged();

    /** Speaks a message associated with the piano roll. */
    void announce(const juce::String& message, bool interrupt = true) const;

    /** What the selected scale does to keyboard editing, spoken when it changes. */
    juce::String getScaleHint() const;

    /** Names the modifier keys as they are on this platform (Cmd, Option on macOS). */
    static juce::String localizeModifierNames(juce::String text);

    /** Concise live status string read when NVDA queries current focus (NVDA+Tab). */
    juce::String getFocusSummaryString() const;

    // Host / MainComponent integration callbacks
    std::function<void(double projectSeconds)> onRequestSeek;
    std::function<void()> onRequestPitchMacroPopup;
    std::function<void(bool reverse)> onCycleLandmarkFocus;

private:
    enum class PendingKind
    {
        None,
        VocalMidiNudge,
        VocalPitchTool,
        PolyPitchShift,
        PolyGain
    };

    void timerCallback() override;

    // Navigation & selection
    bool navigateNotes(int direction, bool extendSelection);
    bool navigateFirstOrLast(bool toLast);
    bool navigateOutOfTuneNotes(int direction);
    bool navigatePolyphonicChordGroup(int direction);
    bool stepPlayhead(int direction, bool fullBar);
    bool movePlayheadToSelectedNote();
    bool selectNoteAtPlayhead();
    bool navigateChords(int direction);
    bool activateFocusedChordEditor();
    bool navigateBreaths(int direction);

    // Property selection & adjustment
    std::vector<PropertyMode> availableProperties() const;
    void cycleProperty(int direction);
    void setPropertyMode(PropertyMode mode, bool speak = true);
    bool adjustActiveProperty(int direction, const juce::ModifierKeys& mods);
    bool adjustVocalPitchSemitones(float deltaSemitones, bool fineCents, bool bypassScaleSnap = false);
    bool adjustPitchChromaticStep(int direction);
    bool adjustVocalTiming(bool moveStart, bool moveEnd, int direction, bool coarse, bool bypassSnap);
    bool adjustVocalTransform(PropertyMode mode, int direction, bool coarse, bool fine);
    bool adjustVocalGainOrSibilant(bool sibilant, int direction, bool coarse, bool fine);
    bool adjustBreathGain(int direction, bool coarse, bool fine);
    bool adjustPolyphonicProperty(PropertyMode mode, int direction, bool coarse, bool fine);

    // Direct musical commands
    bool auditionSelectedNote();
    void playSingleNoteAutoPreview(int startFrame, int endFrame);
    bool quickSnapSelectedNotes();
    bool splitOrMergeSelectedNotes(bool merge);
    bool speakReferenceComparison() const;
    double getEffectiveCursorProjectSeconds() const;
    bool resetSelectedNotes(bool restoreAll);
    bool openRestoreContextMenu();

    // Spoken readouts
    void speakSelectedPitchAndCents() const;
    void speakFullNoteInspector() const;
    void speakTimelineStatus() const;
    void speakShortcutHelp() const;

    // Helpers
    std::vector<Note*> getOrderedVocalNotes() const;
    int findFocusedVocalIndex(const std::vector<Note*>& ordered) const;
    void ensureNoteVisibleInViewport(double startSeconds, double endSeconds, float midi);
    juce::String propertyName(PropertyMode mode) const;
    juce::String currentPropertyValueString(PropertyMode mode) const;
    juce::String formatProjectSeconds(double projectSeconds) const;
    juce::String buildReferenceSummary(double noteStartSec, double noteEndSec,
                                       float noteMidi, int refHz, bool brief) const;
    juce::String buildReferenceEdgeHint(double noteStartSec, double noteEndSec,
                                        bool isStartEdge) const;

    void beginVocalMidiCoalesce(const std::vector<Note*>& notes);
    void beginVocalToolCoalesce(const std::vector<Note*>& notes);

    PianoRollComponent& owner_;
    PropertyMode activeProperty_ = PropertyMode::Pitch;

    // Anchor & focus tracking (stored by chronological index / key, never raw Note*)
    int vocalAnchorIndex_ = -1;
    int vocalFocusIndex_ = -1;
    int polyAnchorOrderIndex_ = -1;
    int polyFocusOrderIndex_ = -1;
    int focusedBreathKey_ = -1;
    int focusedChordIndex_ = -1;

    bool breathNavigationMode_ = false;
    bool chordNavigationMode_ = false;
    bool autoPreviewOnNavigate_ = true;

    // Coalesced keyboard nudge commit state (prevents vocoder/undo thrashing on key repeat)
    struct PendingVocalNote
    {
        size_t noteIndex = 0;
        int srcStartFrame = 0;
        int srcEndFrame = 0;
        float oldMidi = 0.0f;
        TransformParams oldParams;
    };

    static constexpr int kCoalesceDelayMs = 280;
    PendingKind pendingKind_ = PendingKind::None;
    Project* pendingProject_ = nullptr;
    std::vector<PendingVocalNote> pendingVocalNotes_;
    std::set<int> pendingPolySelection_;
    float pendingPolySemitoneDelta_ = 0.0f;
    float pendingPolyTargetGainDb_ = 0.0f;
};

} // namespace AccessibilityUI
