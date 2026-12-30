# AstraF0 vs SwiftF0, and which post-processing AstraF0 needs

Behind switching PitchNet's default pitch detector from SwiftF0 0.3.0 to
AstraF0 0.1.0 (threshold 0.06). vocadito, 40 tracks, same conditions and
scoring as `vocadito_eval.py`; "second singer" mixes in the next vocadito track
12 dB below the voice.

## Detectors

Raw pitch within 50 cents of the annotation, voicing ignored:

| condition     | SwiftF0 | AstraF0 |
|:--------------|--------:|--------:|
| clean         |  0.9821 |  0.9920 |
| noise 20 dB   |  0.9810 |  0.9917 |
| noise 10 dB   |  0.9746 |  0.9877 |
| noise 0 dB    |  0.9107 |  0.9573 |
| reverb        |  0.6974 |  0.7524 |
| second singer |  0.9065 |  0.9808 |

Through the C++ path (detector, octave repair, 512-sample grid), clean:

|                                      | SwiftF0 | AstraF0 |
|:-------------------------------------|--------:|--------:|
| voiced and within 50 cents           |  0.9735 |  0.9897 |
| voiced and within 10 cents           |  0.8110 |  0.8592 |
| frames more than 200 cents off       |      15 |       8 |
| sibilant frames labelled sibilance   |  0.905  |  0.906  |
| frames labelled breath               |   3,070 |   3,053 |

## Post-processing

Frames fixed / broken by each step alone (more than 200 cents off before and
within 100 after, or the reverse):

| AstraF0                 | clean | 20 dB | 10 dB | 0 dB | reverb | second singer |
|:------------------------|------:|------:|------:|-----:|-------:|--------------:|
| octave excursion        |  14/0 |   8/0 |  14/0 |  1/7 |   13/0 |           4/9 |
| harmonic spike          |  14/0 |   8/0 |   3/0 |  1/7 |    9/0 |           4/0 |
| onset/release edge      |  10/1 |  10/3 |  10/0 | 12/7 |   12/0 |          10/1 |
| island                  |   0/0 |   0/0 |   0/0 |  0/0 |    0/0 |           0/0 |
| whole repair            |  21/1 |  18/3 |  24/0 | 13/7 |   16/0 |         16/44 |
| removeOutliers after it |   0/1 |   0/0 |   0/0 |  0/0 |    0/0 |           0/2 |

| SwiftF0                 | clean | 20 dB | 10 dB |  0 dB | reverb | second singer |
|:------------------------|------:|------:|------:|------:|-------:|--------------:|
| whole repair            |  43/0 |  49/0 |  41/0 | 123/3 |   42/1 |       204/575 |
| removeOutliers after it |   0/0 |   0/0 |   0/0 |   0/1 |    0/2 |          0/24 |

- `octaverepair::repairOctaveJumps`: kept.
- `F0Smoother::removeOutliers`: no longer called, with any detector.
- Silence gate (frames peaking below -60 dBFS are unvoiced): not used for
  AstraF0. It calls no frame of digital silence or of white noise (-90 to
  -20 dBFS RMS) voiced, and with the take peaking at -40 dBFS the gate would
  cut its voicing recall from 0.993 to 0.892.
- Threshold: 0.06, the upstream default. Raising it to 0.1 lowers the sibilant
  frames called voiced from 6.4% to 5.3% (SwiftF0: 3.6%) but costs 5 points of
  recall in reverb.
