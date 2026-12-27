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
