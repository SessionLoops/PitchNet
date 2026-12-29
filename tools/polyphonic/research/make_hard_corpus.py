"""Mixtures the detector finds hard, with exact notes and stems: extended and altered chords, close voicings,
octave doublings, guitar strums, moving harmonies, a small band, and single lines.

    python make_hard_corpus.py LIB OUT --role test --seed 7001 --each 16

LIB is make_library.py's folder. --role test uses only instruments no training material contains.
"""
import argparse, json, os
import numpy as np, soundfile as sf
from scipy.signal import resample
from chords import CHORDS, guitar_chord, line, voicing

FS = 44100


class Library:
    def __init__(self, lib, role):
        self.lib = lib
        self.by = {}
        for c in json.load(open(f'{lib}/catalog.json')):
            if c['role'] == role:
                self.by.setdefault(c['inst'], []).append(c)
        self.family = {i: cs[0]['family'] for i, cs in self.by.items()}
        self.range = {i: (min(c['midi'] for c in cs) - 1.5, max(c['midi'] for c in cs) + 1.5) for i, cs in self.by.items()}
        self.cache = {}

    def of(self, *families):
        return sorted(i for i, f in self.family.items() if f in families)

    def note(self, rng, inst, midi, dur, gain_db, release=.08):
        """`midi` played by `inst` (one of its nearest recordings, resampled by what is left)."""
        cs = self.by[inst]
        d = np.array([abs(c['midi'] - midi) for c in cs])
        near = np.flatnonzero(d < d.min() + .6)
        c = cs[int(near[rng.integers(len(near))])]
        key = (c['path'], round(midi - c['midi'], 3))
        if key not in self.cache:
            x, _ = sf.read(f"{self.lib}/{c['path']}")
            r = 2 ** ((midi - c['midi']) / 12)
            self.cache[key] = resample(x, int(round(len(x) / r))) if abs(r - 1) > 1e-4 else x
        x = self.cache[key]
        n, k = int(dur * FS), int(release * FS)
        y = np.zeros(n + k)
        m = min(len(x), n + k)
        y[:m] = x[:m]
        y[n:] *= np.cos(np.linspace(0, np.pi / 2, k)) ** 2
        # level by its loudest 200 ms, so short and long notes are equally loud
        w = min(len(y), int(.2 * FS))
        rms = np.sqrt(max(np.mean(y[i:i + w] ** 2) for i in range(0, max(1, len(y) - w + 1), max(1, w // 2)))) + 1e-9
        return y / rms * .05 * 10 ** (gain_db / 20)


def pieces(rng, L, kind, total):
    """[(inst, midi, onset, duration, gain)] for one mixture."""
    poly = L.of('piano', 'epiano', 'organ', 'harpsichord', 'harp', 'guitar')
    solo = L.of('reed', 'flute', 'brass', 'strings')
    g = lambda: float(rng.uniform(-7, 1))
    pick = lambda xs: xs[int(rng.integers(len(xs)))]
    out = []
    if kind == 'line':
        inst = pick(L.of('guitar', 'reed', 'flute', 'brass', 'bass', 'strings', 'epiano'))
        lo, hi = L.range[inst]
        return [(inst, m, t, d, float(rng.uniform(-6, 0))) for m, t, d in line(rng, max(lo, 28), min(hi, 90), .1, total - .3)]
    if kind == 'strum':
        inst = pick(L.of('guitar'))
        t = .1
        while t < total - .6:
            d = min(float(rng.uniform(.6, 1.9)), total - .2 - t)
            ch = guitar_chord(rng)
            gap = float(rng.uniform(.004, .03))
            if rng.random() < .3:
                ch = ch[::-1]
            out += [(inst, m, t + i * gap, d - i * gap, g()) for i, m in enumerate(ch)]
            t += d
        return out
    if kind == 'band':
        ch_i, bass, mel = pick(poly), pick(L.of('bass')), pick(solo + L.of('guitar'))
        t = .1
        while t < total - .6:
            d = min(float(rng.uniform(.8, 1.8)), total - .2 - t)
            ch = guitar_chord(rng) if L.family[ch_i] == 'guitar' else voicing(rng, pick(['triad', 'seventh', 'extended']), max(48, L.range[ch_i][0]), min(76, L.range[ch_i][1]))
            out += [(ch_i, m, t + float(rng.uniform(0, .015)), d, g()) for m in ch]
            out.append((bass, max(28, min(ch) % 12 + 24 + (12 if min(ch) % 12 < 4 else 0)), t, d * .95, 1.0))
            t += d
        lo, hi = L.range[mel]
        return out + [(mel, m, tt, d, float(rng.uniform(-2, 2))) for m, tt, d in line(rng, max(lo, 60), min(hi, 88), .3, total - .3, .2)]
    if kind == 'harmony':               # three or four voices, each its own line, changing together or not
        insts = [pick(solo)] if rng.random() < .5 else [pick(solo) for _ in range(4)]
        n = int(rng.integers(3, 5))
        t, prev = .1, None
        while t < total - .6:
            d = min(float(rng.uniform(.5, 1.5)), total - .2 - t)
            ch = voicing(rng, pick(['triad', 'seventh', 'cluster', 'extended']), 50, 79)[:n]
            for i, m in enumerate(ch):
                inst = insts[i % len(insts)]
                lo, hi = L.range[inst]
                while m < lo: m += 12
                while m > hi: m -= 12
                out.append((inst, m, t + float(rng.uniform(0, .03)), d, g()))
            t += d
        return list({(i, m, round(o, 1)): (i, m, o, d, gg) for i, m, o, d, gg in out}.values())
    inst = pick(poly)
    lo, hi = max(L.range[inst][0], 33), min(L.range[inst][1], 88)
    t = .1
    while t < total - .6:
        d = min(float(rng.uniform(.8, 2.4)), total - .2 - t)
        ch = voicing(rng, kind, lo, hi)
        roll = float(rng.uniform(.02, .15)) if rng.random() < .3 else 0.0
        out += [(inst, m, t + i * roll + float(rng.uniform(0, .012)), max(.3, d - i * roll), g()) for i, m in enumerate(ch)]
        t += d
    return out


KINDS = ['line', *CHORDS, 'strum', 'harmony', 'band']


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('lib'); ap.add_argument('out')
    ap.add_argument('--role', default='test')
    ap.add_argument('--seed', type=int, default=7001)
    ap.add_argument('--each', type=int, default=16)
    ap.add_argument('--seconds', type=float, default=5.0)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    L = Library(a.lib, a.role)
    n = int(a.seconds * FS)
    for ki, kind in enumerate(KINDS):
        for i in range(a.each):
            rng = np.random.default_rng([a.seed, ki, i])
            played = sorted(pieces(rng, L, kind, a.seconds), key=lambda p: (p[2], p[1]))
            stems, notes = [], []
            for inst, m, on, dur, gain in played:
                x = L.note(rng, inst, float(m), dur, gain)
                s = np.zeros(n)
                k0 = int(on * FS)
                k = min(len(x), n - k0)
                s[k0:k0 + k] = x[:k]
                # a decaying note ends where it has died away (45 dB under its own peak), not where the key is released
                env = np.abs(s[k0:k0 + k])
                live = np.flatnonzero(env > env.max() * 10 ** (-45 / 20))
                stems.append(s)
                notes.append(dict(id=len(notes), inst=inst, midi=float(m), onset=on, offset=min(a.seconds, on + min(dur, (live[-1] + 1) / FS))))
            stems = np.array(stems)
            mix = stems.sum(0)
            k = .7 / np.abs(mix).max()
            name = f'{kind}_{i:02d}'
            np.savez_compressed(f'{a.out}/{name}.npz', mix=(mix * k).astype(np.float32), stems=(stems * k).astype(np.float32))
            json.dump(dict(name=name, kind=kind, notes=notes, insts=sorted({p[0] for p in played})), open(f'{a.out}/{name}.json', 'w'), indent=1)
        print(kind, a.each, flush=True)


if __name__ == '__main__':
    main()
