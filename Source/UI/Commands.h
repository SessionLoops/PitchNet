#pragma once

#include "../JuceHeader.h"

/**
 * Centralized command IDs for PitchNet.
 * 
 * IDs start at 0x2000 to avoid conflicts with JUCE's StandardApplicationCommandIDs.
 * JUCE reserves 0x0001-0x0FFF for internal use.
 */
namespace CommandIDs
{
    enum
    {
        // File Menu Commands (0x2000-0x200F)
        openFile            = 0x2001,
        saveProject         = 0x2002,
        saveProjectAs       = 0x2006,
        exportAudio         = 0x2003,
        exportMidi          = 0x2004,
        quit                = 0x2005,
        openFileMenu        = 0x2007,
        openEditMenu        = 0x2008,
        
        // Edit Menu Commands (0x2010-0x201F)
        undo                = 0x2010,
        redo                = 0x2011,
        selectAll           = 0x2012,
        cutNotes            = 0x2013, // polyphonic takes (PolyphonicNoteLayer's clipboard)
        copyNotes           = 0x2014,
        pasteNotes          = 0x2015,
        
        // View Menu Commands (0x2020-0x202F)
        showDeltaPitch      = 0x2020,
        showBasePitch       = 0x2021,
        showSettings        = 0x2022,
        showAbout           = 0x2023,
        
        // Transport Commands (0x2030-0x203F)
        playPause           = 0x2030,
        stop                = 0x2031,
        goToStart           = 0x2032,
        goToEnd             = 0x2033,
        
        // Edit Mode Commands (0x2040-0x204F)
        activateMainTool    = 0x2042,
        activateSplitTool   = 0x2043,
        activatePitchDrawingTool  = 0x2044,
        activateTimingTool  = 0x2045,
        
        // Pitch Tool Commands (0x2050-0x205F)
        fourierFilter       = 0x2050,

        // Accessibility Commands (0x2060-0x208F, registered only when a screen reader is active)
        a11yNextLandmark        = 0x2060,
        a11yPrevLandmark        = 0x2061,
        a11yToggleParameters    = 0x2062,
        a11ySpeakHelp           = 0x2063,
        a11yRestoreMenu         = 0x2064,
        a11yPrevProperty        = 0x2065,
        a11yNextProperty        = 0x2066,
        a11ySpeakPitch          = 0x2067,
        a11yToggleFinePitch     = 0x2068,
        a11ySpeakInspector      = 0x2069,
        a11ySpeakTimeline       = 0x206A,
        a11yPreviewNote         = 0x206B,
        a11yToggleAutoPreview   = 0x206C,
        a11yPlayheadToNote      = 0x206D,
        a11yNoteAtPlayhead      = 0x206E,
        a11ySnapPitch           = 0x206F,
        a11yCorrectPitchMacro   = 0x2070,
        a11ySplitNote           = 0x2071,
        a11yMergeNotes          = 0x2072,
        a11yResetProperty       = 0x2073,
        a11yResetAllEdits       = 0x2074,
        a11yToggleBreathMode    = 0x2075,
        a11yToggleChordMode     = 0x2076,
        a11yPropPitch           = 0x2080,
        a11yPropFinePitch       = 0x2081,
        a11yPropNoteStart       = 0x2082,
        a11yPropNoteEnd         = 0x2083,
        a11yPropNoteDuration    = 0x2084,
        a11yPropPitchDrift      = 0x2085,
        a11yPropVibrato         = 0x2086,
        a11yPropFormant         = 0x2087,
        a11yPropAmplitude       = 0x2088,
        a11yPropSibilantBalance = 0x2089,
        a11yNudgePitchUpChromatic   = 0x208A,
        a11yNudgePitchDownChromatic = 0x208B,
        a11yNextOutOfTuneNote       = 0x208C,
        a11yPrevOutOfTuneNote       = 0x208D,
        a11yCompareReference        = 0x208E,
        a11yNextChordGroup          = 0x208F,
        a11yPrevChordGroup          = 0x2090
    };
}
