# Octave errors, SwiftF0 vs FCPE, through PitchNet's F0 chain

vocadito (40 tracks). Final stage = audioData.cleanedF0: voicing gate ->
octaverepair::repairOctaveJumps -> 512-hop grid -> F0Smoother::removeOutliers.
"before" is OctaveErrorRepair.h as of 7fe05a4; "after" adds the 7-semitone cut,
the wider excursion tolerance (3.5 st) and the two-sided island step.
Scripts: octave_eval.py (full chain), octave_tune.py (fast A/B of repair builds).

|                          |   octave_% before |   events (>=40 ms) before |   tracks before |   octave_% after |   events (>=40 ms) after |   tracks after |
|:-------------------------|------------------:|--------------------------:|----------------:|-----------------:|-------------------------:|---------------:|
| ('clean', 'SwiftF0')     |             0.072 |                         2 |               2 |            0.028 |                        0 |              0 |
| ('clean', 'FCPE')        |             0.039 |                         3 |               1 |            0.039 |                        3 |              1 |
| ('noise20dB', 'SwiftF0') |             0.055 |                         2 |               2 |            0.017 |                        1 |              1 |
| ('noise20dB', 'FCPE')    |             0.011 |                         1 |               1 |            0.017 |                        1 |              1 |
| ('noise10dB', 'SwiftF0') |             0.024 |                         1 |               1 |            0.011 |                        0 |              0 |
| ('noise10dB', 'FCPE')    |             0.266 |                         9 |               5 |            0.244 |                        7 |              5 |
| ('reverb', 'SwiftF0')    |             0.085 |                         2 |               2 |            0.041 |                        1 |              1 |
| ('reverb', 'FCPE')       |             0.19  |                         9 |               6 |            0.188 |                        9 |              6 |

Repair-stage frames fixed / broken relative to the gated detector output
(octave_tune.py), SwiftF0: clean 16/1 -> 30/0, noise20dB 16/0 -> 29/0,
noise10dB 40/0 -> 44/0, reverb 10/4 -> 22/1. FCPE is unchanged within a few
frames except noise10dB (166 -> 155 octave frames).

Variants rejected: a one-sided island step (also fixes vocadito 29 at 0.82 s,
but broke 7 frames, 5 in reverb where a neighbour is another note's tail);
excursion tolerance 2.5 or 1.5 st (misses the reverb-tail case, and 1.5 the
glide case on vocadito 33).
