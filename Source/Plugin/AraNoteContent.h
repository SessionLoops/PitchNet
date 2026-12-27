#pragma once

// Notes PitchNet offers the ARA host (kARAContentTypeNotes), as plain data with
// no JUCE and no ARA types so the time mapping can be unit-tested.
//
// Hosts such as Recorder 8 / Tracktion read notes in this order: playback
// region (times on the host timeline), audio modification (times in the
// modification), audio source. They use them for features that need to know
// what was sung or played (align to a lead, harmonies, MIDI export), so the
// notes handed out must be the edited ones, in the right time base.
#include <algorithm>
#include <cmath>
#include <vector>

namespace pitchnet::ara {

/// A note in modification seconds, as the Project holds it.
struct PublishedNote {
  double startSec = 0.0;
  double endSec = 0.0;
  double pitch = 60.0;    // MIDI note number, fractional (pitch correction included)
  float volume = 0.8f;    // 0..1; the Project carries no per-note loudness yet
};

/// Where a playback region sits: which part of the modification it plays, and
/// where and how long on the host timeline (a different length means stretch).
struct RegionWindow {
  double modStart = 0.0;
  double modDuration = 0.0;
  double playStart = 0.0;
  double playDuration = 0.0;
};

/// One note in the shape of ARAContentNote (frequency, pitchNumber, volume,
/// startPosition, attackDuration, noteDuration, signalDuration).
struct HostNote {
  double frequency = 440.0;
  int pitchNumber = 69;
  float volume = 0.8f;
  double startPosition = 0.0;
  double attackDuration = 0.0;
  double noteDuration = 0.0;
  double signalDuration = 0.0;
};

inline double frequencyOfPitch(double midiPitch) {
  return 440.0 * std::pow(2.0, (midiPitch - 69.0) / 12.0);
}

inline HostNote makeHostNote(const PublishedNote &n, double start, double duration) {
  HostNote h;
  h.frequency = frequencyOfPitch(n.pitch);
  h.pitchNumber = std::clamp(static_cast<int>(std::lround(n.pitch)), 0, 127);
  h.volume = std::clamp(n.volume, 0.0f, 1.0f);
  h.startPosition = start;
  h.noteDuration = duration;
  h.signalDuration = duration;
  return h;
}

/// Notes of a whole modification (times in modification seconds), in time order.
inline std::vector<HostNote> forModification(std::vector<PublishedNote> notes) {
  std::sort(notes.begin(), notes.end(), [](const PublishedNote &a, const PublishedNote &b) {
    return a.startSec < b.startSec;
  });
  std::vector<HostNote> out;
  for (const auto &n : notes)
    if (n.endSec > n.startSec)
      out.push_back(makeHostNote(n, n.startSec, n.endSec - n.startSec));
  return out;
}

/// Notes a playback region plays, on the host timeline: only the part of each
/// note inside the region, moved and stretched with it.
inline std::vector<HostNote> forRegion(std::vector<PublishedNote> notes,
                                       const RegionWindow &w) {
  std::vector<HostNote> out;
  if (!(w.modDuration > 0.0) || !(w.playDuration > 0.0))
    return out;
  std::sort(notes.begin(), notes.end(), [](const PublishedNote &a, const PublishedNote &b) {
    return a.startSec < b.startSec;
  });
  const double modEnd = w.modStart + w.modDuration;
  const double scale = w.playDuration / w.modDuration;
  for (const auto &n : notes) {
    const double s = std::max(n.startSec, w.modStart);
    const double e = std::min(n.endSec, modEnd);
    if (!(e > s))
      continue;
    out.push_back(makeHostNote(n, w.playStart + (s - w.modStart) * scale, (e - s) * scale));
  }
  return out;
}

} // namespace pitchnet::ara
