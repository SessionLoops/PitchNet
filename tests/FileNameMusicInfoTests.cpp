#include "../Source/Utils/FileNameMusicInfo.h"
#include "TestAssert.h"
#include <cmath>

namespace {
using FileNameMusicInfo::parse;

bool key(const char* name, int root, bool minor) {
  const auto info = parse(name);
  return info.keyRoot && *info.keyRoot == root && info.keyMinor == minor;
}
bool noKey(const char* name) { return !parse(name).keyRoot; }
bool bpm(const char* name, double value) {
  const auto info = parse(name);
  return info.bpm && std::abs(*info.bpm - value) < 1.0e-9;
}
bool noBpm(const char* name) { return !parse(name).bpm; }
}

int main() {
  // Keys in the usual sample-pack spellings.
  CHECK(key("Pad_Am_120bpm", 9, true));
  CHECK(key("Guitar Loop - F# minor - 92.5 BPM", 6, true));
  CHECK(key("Keys_Ebmaj_bpm140", 3, false));
  CHECK(key("Bass-C#m-128BPM", 1, true));
  CHECK(key("Lead_Bb_100bpm", 10, false));
  CHECK(key("Choir A minor", 9, true));
  CHECK(key("vox_dmin", 2, true));
  CHECK(key("strings key G", 7, false));
  CHECK(key("Arp_Gbm", 6, true));
  CHECK(key("Pluck_C_major", 0, false));
  CHECK(key("Synth_Cb", 11, false));
  CHECK(key("Synth_F\xE2\x99\xAF" "m", 6, true));   // F♯m

  // Ordinary words and lone letters are not keys.
  CHECK(noKey("Vocal A"));
  CHECK(noKey("Take_B_final"));
  CHECK(noKey("i am here"));
  CHECK(noKey("Bbq_party"));
  CHECK(noKey("Ambient_pad"));
  CHECK(noKey("mix_v2"));

  // Tempo only next to "bpm".
  CHECK(bpm("Pad_Am_120bpm", 120.0));
  CHECK(bpm("Loop 92.5 BPM", 92.5));
  CHECK(bpm("Keys_bpm140", 140.0));
  CHECK(bpm("drums_bpm_86", 86.0));
  CHECK(bpm("drums-174-bpm", 174.0));
  CHECK(noBpm("Take_120"));
  CHECK(noBpm("song_v3.2"));
  CHECK(noBpm("loop_5000bpm"));
  return 0;
}
