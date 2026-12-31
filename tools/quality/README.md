# PSOLA quality harness

Headless check of `PsolaSynthesizer` on synthetic voices; needs only JUCE (juce_core, juce_audio_basics, juce_dsp), no ARA, no models.

    cmake -S tools/quality -B /tmp/pnq -DJUCE_DIR=<path to JUCE> -DCMAKE_BUILD_TYPE=Release
    cmake --build /tmp/pnq -j2
    /tmp/pnq/pitchnet_quality [--steady] [--glottal]

- `--steady` holds the pitch constant (cleaner harmonic measurements); `--glottal` uses a Rosenberg glottal pulse instead of a sawtooth.
- Modes (first argument): `--dump <voice> <st>` harmonic levels of one frame, `--frames <voice> <st>` tracker misreads, `--levels <voice> <st>` RMS per window.
- `--formant` scores the formant shifter against the same voice with its formants moved (report only).
- The ideal is the same vocal tract driven at the new pitch. Pitch is compared with the tracker's own reading of the ideal (cancels tracker bias), falling back to the known target when the tracker jumps an octave.
- Limits are first-pass guesses; FAIL lines mark known gaps, not a quality verdict. Synthetic voices are clean, so real recordings and listening still decide.

## Both engines, on recordings: `pitchnet_takes`

Runs the editor's own path (analysis, note edit, render, splice) with the Classic (PSOLA) and AI (neural) engines and prints one line of
scores per take, engine and shift; `takes.cpp` lists what each column means. Recordings are only read.

    cmake -B build-q -DCMAKE_BUILD_TYPE=Release -DPITCHNET_BUILD_TESTS=ON
    cmake --build build-q --target pitchnet_takes -j
    build-q/tests/pitchnet_takes --synthetic --roundtrip [--keep <folder>] take1.wav take2.wav

## What a real voice sounds like, without a right answer: `vocal_quality.py`

    python3 tools/quality/vocal_quality.py take.wav moved.wav      # 18 numbers a file (numpy, scipy, soundfile)
    python3 tools/quality/vocal_quality.py --selftest take.wav ... # known faults put in; each must move its number the right way

Pitch trembling, vibrato, how alike neighbouring cycles are (three bands), harmonics in step, breath swelling with each cycle, level flutter,
tone change, vowel peaks, balance, consonants, note starts, silence, air. `--selftest`: 7 of 7 faults on 40 of 40 vocadito takes.

Checked against listeners, 2026-12-31 (SingMOS-Pro, Tang et al., CC BY 4.0: 7,981 sung clips, 5 or more ratings each). Rank correlation with the
rating among versions of the same phrase: cycles alike +0.38 to +0.40, harmonics in step +0.37, breath with the cycle +0.36, level flutter -0.38
(in the highs -0.33), vowel peaks +0.17, the rest within 0.10. All together (gradient boosting, systems never seen): 0.48 a clip, 0.70 a system;
of two versions rated 1 or more apart it picks the better one 72 % of the time (76 % with the original beside it).

`vocal_compare.py` compares a moved voice with its recording, by measures that hold still when the move is perfect. `--prove` checks that on ten
made-up voices whose perfect move is known, and that each of six known faults (tone 2 dB off, vowels 5 % off, breath 2 dB off, harmonics out of
step) reads worse at -7, -3, +3 and +7. The balance of 14 bands failed this and is not used: a perfect move reads as badly as a faulty one.

Limits: it finds plain faults. Among good versions it cannot replace ears (six of nine of one listener's picks right, by differences too small to
trust). Closeness to the original is no better a guide. Cycles alike, harmonics in step and tone change move with the pitch itself, so compare moves
of the same size only.
