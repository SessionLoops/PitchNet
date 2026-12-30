#pragma once

#include "../JuceHeader.h"

/**
 * Pitch detector types available for F0 extraction.
 */
enum class PitchDetectorType
{
    RMVPE = 0,  // Robust Model for Vocal Pitch Estimation
    FCPE,       // Fast Context-aware Pitch Estimation
    SwiftF0,    // SwiftF0 (lars76/swift-f0), CPU-only, 16 ms hop
    AstraF0     // Default - AstraF0 (KdaiP/AstraF0), CPU-only, 10 ms hop
};

/**
 * Convert PitchDetectorType to string for display/storage.
 */
inline const char* pitchDetectorTypeToString(PitchDetectorType type)
{
    switch (type)
    {
        case PitchDetectorType::RMVPE: return "RMVPE";
        case PitchDetectorType::FCPE:  return "FCPE";
        case PitchDetectorType::SwiftF0: return "SwiftF0";
        case PitchDetectorType::AstraF0: return "AstraF0";
        default: return "AstraF0";
    }
}

/**
 * Convert string to PitchDetectorType.
 */
inline PitchDetectorType stringToPitchDetectorType(const juce::String& str)
{
    if (str == "FCPE")  return PitchDetectorType::FCPE;
    if (str == "SwiftF0") return PitchDetectorType::SwiftF0;
    return PitchDetectorType::AstraF0;  // Default
}
