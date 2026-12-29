#pragma once

#include "../Audio/Polyphonic/NoteShape.h"
#include "../JuceHeader.h"
#include <vector>

/**
 * Represents a single note/pitch segment.
 *
 * Timing model:
 * - srcStartFrame/srcEndFrame: Position in original waveform (fixed after detection)
 * - startFrame/endFrame: Position in output timeline
 *
 * Pitch model:
 * - midiNote: The base pitch of the note (can be changed by dragging)
 * - deltaPitch: Per-frame deviation from base pitch (preserved during drag)
 * - f0Values: Original F0 values from detection (for reference)
 *
 * When dragging a note up/down:
 * - midiNote changes
 * - deltaPitch stays the same
 * - Actual pitch = midiNote + deltaPitch[frame]
 *
 */
class Note
{
public:
    Note() = default;
    Note(int startFrame, int endFrame, float midiNote);

    // Identifies the note within its project for as long as it exists: it
    // survives edits, a split (the left part keeps it, the right part gets a
    // new one), a merge (the first note's stays), undo and saving. A new Note
    // gets a new id; a copy keeps its original's, so a snapshot put back by
    // undo is the same note again. Project::addNote() keeps ids unique within
    // a project. Hold a note by id (NoteRef), never by pointer, wherever the
    // note list may change in between.
    juce::int64 getId() const { return id; }
    // For loading a saved note; later new notes get ids above it.
    void setId(juce::int64 savedId);
    void assignNewId() { id = nextId(); }

    // Source frame range (position in original waveform, fixed after detection)
    int getSrcStartFrame() const { return srcStartFrame; }
    int getSrcEndFrame() const { return srcEndFrame; }
    void setSrcStartFrame(int frame) { srcStartFrame = frame; }
    void setSrcEndFrame(int frame) { srcEndFrame = frame; }
    int getSrcDurationFrames() const { return srcEndFrame - srcStartFrame; }

    // Destination frame range (position in output timeline, can be changed)
    int getStartFrame() const { return startFrame; }
    int getEndFrame() const { return endFrame; }
    void setStartFrame(int frame) { startFrame = frame; }
    void setEndFrame(int frame) { endFrame = frame; }
    int getDurationFrames() const { return endFrame - startFrame; }

    // Sub-frame timing preview used while dragging timing boundaries. These
    // values are deliberately transient: only mouse-up commits integer frame
    // positions to the project and undo history.
    float getVisualStartFrame() const
    {
        return timingPreviewStartActive
                   ? timingPreviewStartFrame
                   : static_cast<float>(startFrame);
    }
    float getVisualEndFrame() const
    {
        return timingPreviewEndActive
                   ? timingPreviewEndFrame
                   : static_cast<float>(endFrame);
    }
    float getVisualDurationFrames() const
    {
        return getVisualEndFrame() - getVisualStartFrame();
    }
    void setTimingPreviewStartFrame(float frame)
    {
        timingPreviewStartFrame = frame;
        timingPreviewStartActive = true;
    }
    void setTimingPreviewEndFrame(float frame)
    {
        timingPreviewEndFrame = frame;
        timingPreviewEndActive = true;
    }
    void clearTimingPreview()
    {
        timingPreviewStartActive = false;
        timingPreviewEndActive = false;
    }
    bool hasTimingPreview() const
    {
        return timingPreviewStartActive || timingPreviewEndActive;
    }

    // Pitch
    float getMidiNote() const { return midiNote; }
    // Regular pitch edits become the source for the next Pitch Center macro
    // pass. The macro uses the dedicated setter below so that repeatedly
    // previewing/applying correction never compounds its own output.
    void setMidiNote(float note)
    {
        midiNote = note;
        lastNonMacroMidiNote = note;
        macroPitchCenter = 0.0f; // The new pitch is uncorrected source material.
    }
    float getLastNonMacroMidiNote() const { return lastNonMacroMidiNote; }
    void setLastNonMacroMidiNote(float note) { lastNonMacroMidiNote = note; }
    void setMidiNoteFromPitchCorrection(float note) { midiNote = note; }
    // Pitch Center strength (0-100%) the macro last applied to this note, so
    // the macro popup can show the targets' actual state (or their range).
    float getMacroPitchCenter() const { return macroPitchCenter; }
    void setMacroPitchCenter(float amount) { macroPitchCenter = juce::jlimit(0.0f, 100.0f, amount); }
    float getOriginalMidiNote() const { return originalMidiNote; }
    void setOriginalMidiNote(float note) { originalMidiNote = note; }
    float getPitchOffset() const { return pitchOffset; }
    void setPitchOffset(float offset) { pitchOffset = offset; }
    float getAdjustedMidiNote() const { return midiNote + pitchOffset; }
    float getFormantShift() const { return formantShift; }
    void setFormantShift(float st) { formantShift = juce::jlimit(-12.0f, 12.0f, st); }
    float getVolumeDb() const { return volumeDb; }
    void setVolumeDb(float db) { volumeDb = db; }
    /** Fades and attack speed. */
    const NoteShape& getShape() const { return shape; }
    void setShape(const NoteShape& s) { shape = s; }

    // Sibilant balance, -1..1 (shown as -100%..+100%; 0 = unchanged), like
    // Melodyne's: below 0 the note's hatched sibilant/breath frames get
    // quieter, above 0 the rest of the note does. It only ever cuts.
    float getSibilantBalance() const { return sibilantBalance; }
    void setSibilantBalance(float balance)
    {
        sibilantBalance = juce::jlimit(-1.0f, 1.0f, balance);
    }

    // RMS of pristine source audio; gain edits are applied separately.
    float getSourceAmplitude() const { return sourceAmplitude; }
    void setSourceAmplitude(float rms) { sourceAmplitude = rms; }

    // Delta pitch (per-frame deviation from base pitch in semitones)
    const std::vector<float>& getDeltaPitch() const { return deltaPitch; }
    void setDeltaPitch(std::vector<float> delta) { deltaPitch = std::move(delta); }
    bool hasDeltaPitch() const { return !deltaPitch.empty(); }

    // Original delta pitch (pristine curve from analysis, never modified)
    const std::vector<float>& getOriginalDeltaPitch() const { return originalDeltaPitch; }
    void setOriginalDeltaPitch(std::vector<float> delta) { originalDeltaPitch = std::move(delta); }
    bool hasOriginalDeltaPitch() const { return !originalDeltaPitch.empty(); }

    // Optional committed per-frame contour. This is the editable source used
    // by pitch tools after a destructive/baked curve operation, while
    // originalDeltaPitch remains the immutable analysis result.
    const std::vector<float>& getBakedDeltaPitch() const { return bakedDeltaPitch; }
    void setBakedDeltaPitch(std::vector<float> delta) { bakedDeltaPitch = std::move(delta); }
    void clearBakedDeltaPitch() { bakedDeltaPitch.clear(); }
    bool hasBakedDeltaPitch() const { return !bakedDeltaPitch.empty(); }
    const std::vector<float>& getActiveDeltaPitch() const
    {
        if (hasBakedDeltaPitch())
            return bakedDeltaPitch;
        if (hasOriginalDeltaPitch())
            return originalDeltaPitch;
        return deltaPitch;
    }

    // Pitch tool transformation parameters (non-destructive)
    float getTiltLeft() const { return tiltLeft; }
    void setTiltLeft(float tilt) { tiltLeft = tilt; }
    float getTiltRight() const { return tiltRight; }
    void setTiltRight(float tilt) { tiltRight = tilt; }
    // Scales deviations from the note center: 1.0 preserves the recorded
    // contour, 0.0 flattens it, and negative values invert it. The range is
    // limited to -10.0 through 10.0 (-1000% through 1000%).
    float getVibrato() const { return vibrato; }
    void setVibrato(float scale) { vibrato = juce::jlimit(-10.0f, 10.0f, scale); }
    // Slow pitch-trend scale: 100% original, 0% removed, negative inverted.
    float getPitchDrift() const { return pitchDrift; }
    void setPitchDrift(float scale) { pitchDrift = juce::jlimit(-10.0f, 10.0f, scale); }
    int getSmoothLeftFrames() const { return smoothLeftFrames; }
    void setSmoothLeftFrames(int frames) { smoothLeftFrames = frames; }
    int getSmoothRightFrames() const { return smoothRightFrames; }
    void setSmoothRightFrames(int frames) { smoothRightFrames = frames; }

    // Delta scale/offset (post-transformation, from delta control handles)
    float getDeltaScale() const { return deltaScale; }
    void setDeltaScale(float scale) { deltaScale = scale; }
    float getDeltaOffset() const { return deltaOffset; }
    void setDeltaOffset(float offset) { deltaOffset = offset; }

    // F0 values (original detected values)
    const std::vector<float>& getF0Values() const { return f0Values; }
    void setF0Values(std::vector<float> values) { f0Values = std::move(values); }
    std::vector<float> getAdjustedF0() const;

    // Get F0 values based on current midiNote + deltaPitch
    std::vector<float> computeF0FromDelta() const;

    // True after this note has contributed to the rendered composite waveform.
    // This lightweight state replaces the former per-note audio cache and lets
    // incremental synthesis refresh connected edited-note clusters.
    bool hasRenderedEdit() const { return renderedEdit; }
    void setRenderedEdit(bool rendered)
    {
        renderedEdit = rendered;
        renderedStartFrame = startFrame;
        renderedEndFrame = endFrame;
    }
    int getRenderedStartFrame() const { return renderedStartFrame; }
    int getRenderedEndFrame() const { return renderedEndFrame; }
    // Relocate the rendered bounds together with the note. Anything that moves
    // a note's timeline coordinates wholesale (non-ARA capture padding/merge)
    // must move these too, or the synthesizer mistakes the relocation for a
    // pending timing edit and clears audio before the region's first note.
    void setRenderedFrames(int start, int end)
    {
        renderedStartFrame = start;
        renderedEndFrame = end;
    }

    // Synth dirty flag (needs re-synthesis; separate from display dirty flag)
    bool isSynthDirty() const { return synthDirty; }
    void setSynthDirty(bool d) { synthDirty = d; }
    void markSynthDirty() { synthDirty = true; }

    // Selection
    bool isSelected() const { return selected; }
    void setSelected(bool sel) { selected = sel; }

    // Dirty flag (for incremental synthesis)
    bool isDirty() const { return dirty; }
    void setDirty(bool d) { dirty = d; }
    void markDirty() { dirty = true; }
    void clearDirty() { dirty = false; }

    // Rest note (no pitch, just a placeholder for silence)
    bool isRest() const { return rest; }
    void setRest(bool r) { rest = r; }

    // Lyric (character/syllable for this note)
    juce::String getLyric() const { return lyric; }
    void setLyric(const juce::String& text) { lyric = text; }
    bool hasLyric() const { return lyric.isNotEmpty(); }

    // Phoneme (pronunciation for this note)
    juce::String getPhoneme() const { return phoneme; }
    void setPhoneme(const juce::String& ph) { phoneme = ph; }
    bool hasPhoneme() const { return phoneme.isNotEmpty(); }

    // Check if frame is within note
    bool containsFrame(int frame) const;
    bool isNeutralForOriginalWaveform() const;

private:
    static juce::int64 nextId();
    juce::int64 id = nextId();

    // Source position (in original waveform, fixed after detection)
    int srcStartFrame = 0;
    int srcEndFrame = 0;

    // Destination position in the output timeline
    int startFrame = 0;
    int endFrame = 0;
    float timingPreviewStartFrame = 0.0f;
    float timingPreviewEndFrame = 0.0f;
    bool timingPreviewStartActive = false;
    bool timingPreviewEndActive = false;

    float midiNote = 60.0f;
    float lastNonMacroMidiNote = 60.0f;
    float macroPitchCenter = 0.0f;
    float originalMidiNote = 60.0f;
    float pitchOffset = 0.0f;
    float formantShift = 0.0f; // Semitones, independent of F0
    float sourceAmplitude = 0.0f;
    NoteShape shape;
    float volumeDb = 0.0f; // Per-note gain in dB (0 = unity)
    float sibilantBalance = 0.0f; // -1..1, see getSibilantBalance()

    std::vector<float> deltaPitch;  // Per-frame deviation from midiNote in semitones
    std::vector<float> originalDeltaPitch;  // Pristine curve from analysis (never modified)
    std::vector<float> bakedDeltaPitch; // Optional committed editable contour

    // Pitch tool transformation parameters (non-destructive, stored as parameters)
    float tiltLeft = 0.0f;           // Tilt amount at left edge (semitones)
    float tiltRight = 0.0f;          // Tilt amount at right edge (semitones)
    float vibrato = 1.0f;            // 1.0=original, 0.0=flat, >1.0=amplify, <0.0=invert
    float pitchDrift = 1.0f;
    int smoothLeftFrames = 0;        // Smoothing transition length at left boundary
    int smoothRightFrames = 0;       // Smoothing transition length at right boundary

    // Post-transformation scale/offset from delta control handles
    float deltaScale = 1.0f;        // Applied after all other transformations (1.0=unchanged)
    float deltaOffset = 0.0f;       // Added after scale (0.0=unchanged)

    std::vector<float> f0Values;
    bool renderedEdit = false; // Audio for this note is present in the composite
    // Timeline bounds represented by the current composite waveform. These can
    // differ from both the immutable source bounds and the next pending edit.
    int renderedStartFrame = 0;
    int renderedEndFrame = 0;
    bool selected = false;
    bool dirty = false;       // For incremental synthesis (display/trigger)
    bool synthDirty = true;   // Needs re-synthesis (separate from display dirty)
    bool rest = false;        // Rest note (silence placeholder)

    juce::String lyric;   // Lyric text (e.g., "a", "SP" for silence)
    juce::String phoneme; // Phoneme (e.g., "a", "sp", for pronunciation)
};
