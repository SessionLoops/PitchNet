"""Random musical material: which notes sound when. Shared by the hard test corpus and the detector's training."""
import numpy as np

# intervals above the root
CHORDS = dict(
    triad=[[0, 4, 7], [0, 3, 7], [0, 3, 6], [0, 4, 8], [0, 5, 7], [0, 2, 7]],
    seventh=[[0, 4, 7, 11], [0, 3, 7, 10], [0, 4, 7, 10], [0, 3, 6, 10], [0, 3, 6, 9], [0, 4, 8, 10], [0, 3, 7, 11], [0, 4, 7, 9], [0, 3, 7, 9], [0, 5, 7, 10]],
    extended=[[0, 4, 7, 11, 14], [0, 3, 7, 10, 14], [0, 4, 7, 10, 14], [0, 3, 7, 10, 14, 17], [0, 4, 7, 10, 14, 21], [0, 4, 7, 11, 14, 18],
              [0, 4, 10, 15], [0, 4, 7, 10, 13], [0, 4, 10, 13, 20], [0, 4, 7, 9, 14], [0, 7, 10, 14, 17], [0, 4, 10, 18], [0, 3, 10, 14, 17, 21]],
    cluster=[[0, 1, 5], [0, 2, 4], [0, 1, 3], [0, 2, 3, 7], [0, 4, 5, 9], [0, 2, 5, 7], [0, 1, 7], [0, 2, 4, 7], [0, 5, 6], [0, 3, 4, 7]],
    octaves=[[0, 12], [0, 7, 12], [0, 12, 16, 19], [0, 12, 19, 24], [0, 7, 12, 16], [0, 7, 12, 15, 19], [0, 12, 24], [0, 4, 7, 12, 16]],
    quartal=[[0, 5, 10], [0, 5, 10, 15], [0, 5, 10, 15, 19], [0, 7, 14], [0, 7, 14, 21], [0, 6, 11]],
)
# guitar chords as frets on E A D G B e (-1: not played); movable ones are shifted up the neck
OPEN = [[0, 2, 2, 0, 0, 0], [0, 2, 2, 1, 0, 0], [-1, 0, 2, 2, 1, 0], [-1, 0, 2, 2, 2, 0], [-1, -1, 0, 2, 3, 2], [-1, 3, 2, 0, 1, 0], [3, 2, 0, 0, 0, 3],
        [3, 2, 0, 0, 3, 3], [-1, 3, 2, 0, 0, 0], [0, 2, 0, 0, 0, 0], [-1, 0, 2, 0, 1, 0], [-1, 0, 2, 1, 2, 0], [-1, 3, 2, 0, 3, 3], [-1, -1, 0, 2, 1, 1],
        [0, 2, 2, 0, 3, 0], [-1, 0, 2, 4, 2, 0], [0, 2, 0, 0, 3, 2], [-1, -1, 0, 2, 2, 2], [3, -1, 0, 0, 0, 1], [-1, 0, 2, 2, 3, 0]]
MOVABLE = [[1, 3, 3, 2, 1, 1], [1, 3, 3, 1, 1, 1], [-1, 1, 3, 3, 3, 1], [-1, 1, 3, 3, 2, 1], [1, 3, 1, 2, 1, 1], [1, -1, 1, 1, 1, -1], [-1, 1, 3, 1, 2, 1],
           [-1, 1, 3, 2, 3, 1], [1, -1, 2, 2, 1, -1], [-1, 2, 1, 2, 2, 2], [-1, 2, 1, 2, 2, -1], [1, -1, 1, 2, 3, -1], [-1, 3, 1, 3, 3, 3], [-1, 1, 2, 1, 2, -1],
           [1, 3, 3, -1, -1, -1], [-1, 1, 3, 3, -1, -1], [1, 3, -1, -1, -1, -1], [-1, -1, 1, 3, 2, 3], [1, 1, 1, 1, 1, 1], [-1, 1, 1, 1, 1, 1]]
STRINGS = [40, 45, 50, 55, 59, 64]


def guitar_chord(rng):
    if rng.random() < .45:
        frets, up = OPEN[rng.integers(len(OPEN))], 0
    else:
        frets, up = MOVABLE[rng.integers(len(MOVABLE))], int(rng.integers(0, 9))
    return [s + f + up for s, f in zip(STRINGS, frets) if f >= 0]


def voicing(rng, kind, lo, hi):
    """A chord of this kind inside [lo, hi]: random root, inversion, and sometimes drop-2 / spread / doubled bass."""
    tpl = list(CHORDS[kind][rng.integers(len(CHORDS[kind]))])
    if kind not in ('cluster', 'octaves'):
        for _ in range(rng.integers(0, 3)):
            tpl = sorted(tpl[1:] + [tpl[0] + 12])
        r = rng.random()
        if r < .2 and len(tpl) >= 4:
            tpl = sorted([tpl[-2] - 12] + tpl[:-2] + [tpl[-1]])
        elif r < .4:
            tpl = sorted(t + 12 * int(rng.random() < .35) for t in tpl)
        elif r < .55:
            tpl = [min(tpl) - 12] + tpl
    tpl = sorted(set(tpl))
    span = max(tpl) - min(tpl)
    while span > hi - lo and len(tpl) > 1:
        tpl = tpl[:-1]
        span = max(tpl) - min(tpl)
    root = int(rng.integers(int(np.ceil(lo)), max(int(np.ceil(lo)) + 1, int(hi - span) + 1)))
    return [root + t - min(tpl) for t in tpl]


SCALES = [[0, 2, 4, 5, 7, 9, 11], [0, 2, 3, 5, 7, 8, 10], [0, 3, 5, 6, 7, 10], [0, 2, 4, 7, 9], [0, 2, 3, 5, 7, 9, 10]]


def line(rng, lo, hi, t0, t1, fastest=.12, slowest=.9):
    """A melody: (midi, onset, duration) steps through a scale with occasional leaps, repeats and rests."""
    sc = SCALES[rng.integers(len(SCALES))]
    key = rng.integers(12)
    notes = [m for m in range(int(np.ceil(lo)), int(hi) + 1) if (m - key) % 12 in sc] or [int(round((lo + hi) / 2))]
    i, t, out = int(rng.integers(len(notes))), t0, []
    base = np.exp(rng.uniform(np.log(fastest), np.log(slowest)))
    while t < t1 - .08:
        d = min(base * float(rng.choice([.5, 1, 1, 1, 2, 3])), t1 - t)
        d = max(d, .08)
        if rng.random() > .1:
            out.append((notes[i], t, d * float(rng.uniform(.6, 1.02))))
        step = int(rng.choice([-1, 1, -1, 1, -2, 2, 0, 3, -3, 5, -5]))
        i = int(np.clip(i + step, 0, len(notes) - 1))
        t += d
    return out
