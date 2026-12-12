// A detector locking onto the 2nd harmonic for part of a held note left a
// block an octave above the note in the piano roll (SwiftF0 on a sustained
// C#5: 3.15-3.44 s read ~1113 Hz between frames at ~550 Hz).
// octaverepair::repairOctaveJumps folds such stretches back.

#include "../Source/Audio/OctaveErrorRepair.h"
#include "TestAssert.h"
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
constexpr double kHop = 256.0 / 16000.0; // SwiftF0

bool near(float a, float b) { return std::abs(a - b) < 0.5f; }

std::vector<float> held(size_t n, float hz) { return std::vector<float>(n, hz); }

// n frames gliding geometrically from `from` to `to` Hz.
std::vector<float> glide(size_t n, float from, float to)
{
  std::vector<float> v(n);
  for (size_t i = 0; i < n; ++i)
    v[i] = from * std::pow(to / from, n > 1 ? static_cast<float>(i) / (n - 1) : 0.0f);
  return v;
}

void append(std::vector<float> &a, const std::vector<float> &b)
{
  a.insert(a.end(), b.begin(), b.end());
}

// The reported case: an octave-up plateau inside a sustained note.
void foldsOctaveUpExcursion()
{
  auto f0 = held(20, 553.0f);
  append(f0, held(19, 1113.0f));
  append(f0, held(12, 548.0f));
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 19);
  for (size_t i = 20; i < 39; ++i)
    CHECK(near(f0[i], 556.5f));
  CHECK(near(f0[0], 553.0f) && near(f0[45], 548.0f));
}

// Sub-octave errors (common on breathy low notes) go the other way.
void foldsOctaveDownExcursion()
{
  auto f0 = held(30, 220.0f);
  append(f0, held(10, 110.0f));
  append(f0, held(30, 220.0f));
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 10);
  for (float v : f0)
    CHECK(near(v, 220.0f));
}

// A short wrong-octave onset or release is pulled onto the note.
void foldsShortEdges()
{
  auto f0 = held(4, 880.0f);
  append(f0, held(40, 440.0f));
  append(f0, held(3, 220.0f));
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 7);
  for (float v : f0)
    CHECK(near(v, 440.0f));
}

// A real octave leap across a breath is two runs: left alone.
void keepsLeapAcrossUnvoiced()
{
  auto f0 = held(30, 220.0f);
  append(f0, held(5, 0.0f));
  append(f0, held(10, 440.0f));
  append(f0, held(5, 0.0f));
  append(f0, held(30, 220.0f));
  const auto before = f0;
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 0);
  CHECK(f0 == before);
}

// A leap up that is held (no return) is a sung octave: left alone.
void keepsHeldLeap()
{
  auto f0 = held(30, 220.0f);
  append(f0, held(60, 440.0f));
  const auto before = f0;
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 0);
  CHECK(f0 == before);
}

// An excursion longer than kMaxExcursionSeconds is not second-guessed.
void keepsLongExcursion()
{
  const size_t longRun =
      static_cast<size_t>(octaverepair::kMaxExcursionSeconds / kHop) + 5;
  auto f0 = held(30, 220.0f);
  append(f0, held(longRun, 440.0f));
  append(f0, held(30, 220.0f));
  const auto before = f0;
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 0);
  CHECK(f0 == before);
}

// A fifth or a glide is not an octave.
void keepsNonOctaveSteps()
{
  auto f0 = held(20, 440.0f);
  append(f0, held(10, 659.3f)); // fifth up
  append(f0, held(20, 440.0f));
  const auto before = f0;
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 0);
  CHECK(f0 == before);
}

// An excursion that starts on an octave-low onset is fixed too.
void foldsOnsetThenExcursion()
{
  auto f0 = held(3, 220.0f);
  append(f0, held(30, 440.0f));
  append(f0, held(10, 880.0f));
  append(f0, held(30, 440.0f));
  octaverepair::repairOctaveJumps(f0, kHop);
  for (float v : f0)
    CHECK(near(v, 440.0f));
}

// vocadito 33 at 8.48 s: the detector drops to the sub-octave while the
// singer glides up and leaves it while gliding down, so the leaps in and out
// are about 10.5 and 9.8 semitones - the glide adds to the octave.
void foldsExcursionDuringGlide()
{
  auto f0 = glide(20, 200.0f, 226.0f);
  append(f0, glide(13, 123.0f, 110.0f));  // ~-10.5 st in
  append(f0, glide(10, 194.7f, 180.0f));  // ~+9.8 st out
  octaverepair::repairOctaveJumps(f0, kHop);
  for (size_t i = 20; i < 33; ++i)
    CHECK(f0[i] > 200.0f);
}

// A tail still sounding the previous note hides the entry leap (15 st), but
// the exit is an octave and folding makes both sides continuous.
void foldsExcursionAfterTail()
{
  auto f0 = held(20, 245.0f);
  append(f0, held(10, 102.0f)); // -15.2 st in, +12.7 st out
  append(f0, held(20, 211.0f));
  octaverepair::repairOctaveJumps(f0, kHop);
  for (size_t i = 20; i < 30; ++i)
    CHECK(near(f0[i], 204.0f));
}

// vocadito 15 at 16.13 s: a 3-frame fragment between two consonant gaps,
// mostly an octave low. The edge rule alone would pull its one right frame
// down to the wrong majority; the island step puts all three on the notes
// around it.
void foldsIsland()
{
  auto f0 = held(30, 195.0f);
  append(f0, held(6, 0.0f));
  append(f0, {108.4f, 107.6f, 215.8f});
  append(f0, held(2, 0.0f));
  append(f0, held(30, 205.0f));
  octaverepair::repairOctaveJumps(f0, kHop);
  CHECK(near(f0[36], 216.8f) && near(f0[37], 215.2f) && near(f0[38], 215.8f));
  CHECK(near(f0[0], 195.0f) && near(f0[70], 205.0f));
}

// The same fragment with a note on one side only is left alone.
void keepsOneSidedIsland()
{
  auto f0 = held(30, 0.0f);
  append(f0, held(3, 108.0f));
  append(f0, held(2, 0.0f));
  append(f0, held(30, 205.0f));
  const auto before = f0;
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 0);
  CHECK(f0 == before);
}

// A fragment longer than kMaxIslandSeconds is a note: left alone.
void keepsLongFragment()
{
  const size_t n =
      static_cast<size_t>(octaverepair::kMaxIslandSeconds / kHop) + 2;
  auto f0 = held(30, 220.0f);
  append(f0, held(3, 0.0f));
  append(f0, held(n, 110.0f));
  append(f0, held(3, 0.0f));
  append(f0, held(30, 220.0f));
  const auto before = f0;
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 0);
  CHECK(f0 == before);
}

// part2.wav at 41.09 s: SwiftF0 reads ~1399 Hz, the 11th harmonic, for three
// frames inside a 126 Hz note - a spike far above the note, not an octave.
void bridgesHarmonicSpike()
{
  auto f0 = held(20, 126.0f);
  append(f0, held(3, 1399.0f));
  append(f0, held(20, 125.0f));
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 3);
  for (size_t i = 20; i < 23; ++i)
    CHECK(f0[i] > 126.0f && f0[i] < 128.0f); // 1399 / 11
}

// vocadito 2 at 5.17 s: the 4th harmonic (+24.2 st) for 176 ms, with vibrato.
// Longer than a spike, so it is divided by 4, which keeps the vibrato.
void dividesLongHarmonicExcursion()
{
  auto f0 = held(20, 411.0f);
  std::vector<float> wrong(11);
  for (size_t i = 0; i < wrong.size(); ++i)
    wrong[i] = 4.0f * 411.0f * std::pow(2.0f, 0.3f * std::sin(0.6f * i) / 12.0f);
  append(f0, wrong);
  append(f0, held(20, 414.0f));
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 11);
  for (size_t i = 0; i < wrong.size(); ++i)
    CHECK(near(f0[20 + i], wrong[i] / 4.0f));
}

// A jump that is neither an octave nor a whole harmonic (16.5 st), held that
// long, is not second-guessed.
void keepsLongNonHarmonicExcursion()
{
  auto f0 = held(20, 300.0f);
  append(f0, held(11, 300.0f * std::pow(2.0f, 16.5f / 12.0f)));
  append(f0, held(20, 300.0f));
  const auto before = f0;
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 0);
  CHECK(f0 == before);
}

// A subharmonic spike below the note is bridged the same way.
void bridgesSubharmonicSpike()
{
  auto f0 = held(20, 600.0f);
  append(f0, held(2, 200.0f)); // a third of the pitch, -19 st
  append(f0, held(20, 600.0f));
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 2);
  for (float v : f0)
    CHECK(near(v, 600.0f));
}

// A quick fifth up and back is sung: below kSpikeMinSemitones, left alone.
void keepsQuickFifth()
{
  auto f0 = held(20, 300.0f);
  append(f0, held(4, 449.5f));
  append(f0, held(20, 300.0f));
  const auto before = f0;
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 0);
  CHECK(f0 == before);
}

// A big leap that lands on another note (no return) is not a spike.
void keepsLeapToNewNote()
{
  auto f0 = held(20, 200.0f);
  append(f0, held(3, 700.0f));
  append(f0, held(20, 400.0f)); // 12 st from 200: the neighbours disagree
  octaverepair::repairOctaveJumps(f0, kHop);
  for (size_t i = 20; i < 23; ++i)
    CHECK(near(f0[i], 700.0f));
}

// Longer than kMaxExcursionSeconds: left for a person to judge.
void keepsLongSpike()
{
  const size_t longRun =
      static_cast<size_t>(octaverepair::kMaxExcursionSeconds / kHop) + 2;
  auto f0 = held(20, 126.0f);
  append(f0, held(longRun, 1399.0f));
  append(f0, held(20, 126.0f));
  const auto before = f0;
  CHECK(octaverepair::repairOctaveJumps(f0, kHop) == 0);
  CHECK(f0 == before);
}
} // namespace

int main()
{
  foldsOctaveUpExcursion();
  foldsOctaveDownExcursion();
  foldsShortEdges();
  keepsLeapAcrossUnvoiced();
  keepsHeldLeap();
  keepsLongExcursion();
  keepsNonOctaveSteps();
  foldsOnsetThenExcursion();
  foldsExcursionDuringGlide();
  foldsExcursionAfterTail();
  foldsIsland();
  keepsOneSidedIsland();
  keepsLongFragment();
  bridgesHarmonicSpike();
  bridgesSubharmonicSpike();
  keepsQuickFifth();
  keepsLeapToNewNote();
  keepsLongSpike();
  dividesLongHarmonicExcursion();
  keepsLongNonHarmonicExcursion();
  std::puts("OctaveErrorRepairTests passed");
  return 0;
}
