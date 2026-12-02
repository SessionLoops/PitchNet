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
  std::puts("OctaveErrorRepairTests passed");
  return 0;
}
