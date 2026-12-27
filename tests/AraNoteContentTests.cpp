// The notes PitchNet offers an ARA host: time mapping for a playback region
// (moved, trimmed, stretched) and for the whole modification, pitch and order.
#include "../Source/Plugin/AraNoteContent.h"
#include "TestAssert.h"
#include <cmath>
#include <iostream>

using namespace pitchnet::ara;

static bool near(double a, double b) { return std::abs(a - b) < 1.0e-9; }

int main() {
  const std::vector<PublishedNote> notes{{2.0, 3.0, 64.0, 0.8f}, {0.5, 1.5, 60.0, 0.6f}, {4.0, 5.0, 67.4, 1.5f}};

  // Whole modification: time order, times untouched, pitch and frequency.
  auto mod = forModification(notes);
  CHECK(mod.size() == 3);
  CHECK(near(mod[0].startPosition, 0.5) && near(mod[0].noteDuration, 1.0) && mod[0].pitchNumber == 60);
  CHECK(near(mod[1].startPosition, 2.0) && mod[1].pitchNumber == 64);
  CHECK(mod[2].pitchNumber == 67 && mod[2].volume == 1.0f);   // 67.4 rounds down; volume clamps
  CHECK(near(mod[0].frequency, 261.6255653) || std::abs(mod[0].frequency - 261.6255653) < 1e-5);
  CHECK(near(frequencyOfPitch(69.0), 440.0) && near(frequencyOfPitch(81.0), 880.0));

  // Region that plays the whole modification at the same speed, 10 s later.
  auto moved = forRegion(notes, {0.0, 6.0, 10.0, 6.0});
  CHECK(moved.size() == 3 && near(moved[0].startPosition, 10.5) && near(moved[1].startPosition, 12.0));

  // Region that plays only 1.0 to 4.5 of the modification, starting at 20 s:
  // the first note (0.5 to 1.5) is cut to 1.0 to 1.5, the last (4.0 to 5.0) to 4.0 to 4.5.
  auto trimmed = forRegion(notes, {1.0, 3.5, 20.0, 3.5});
  CHECK(trimmed.size() == 3);
  CHECK(near(trimmed[0].startPosition, 20.0) && near(trimmed[0].noteDuration, 0.5));
  CHECK(near(trimmed[1].startPosition, 21.0) && near(trimmed[1].noteDuration, 1.0));
  CHECK(near(trimmed[2].startPosition, 23.0) && near(trimmed[2].noteDuration, 0.5));

  // Stretched to twice as long: starts and lengths double from the region start.
  auto slow = forRegion(notes, {0.0, 6.0, 0.0, 12.0});
  CHECK(near(slow[1].startPosition, 4.0) && near(slow[1].noteDuration, 2.0));

  // A window with no notes in it, and a degenerate window, give nothing.
  CHECK(forRegion(notes, {1.6, 0.3, 0.0, 0.3}).empty());
  CHECK(forRegion(notes, {0.0, 0.0, 0.0, 1.0}).empty());
  CHECK(forRegion({}, {0.0, 1.0, 0.0, 1.0}).empty());

  // Zero-length or reversed notes are dropped.
  CHECK(forModification({{1.0, 1.0, 60.0, 0.8f}, {2.0, 1.5, 60.0, 0.8f}}).empty());

  std::cout << "ARA note content tests passed\n";
}
