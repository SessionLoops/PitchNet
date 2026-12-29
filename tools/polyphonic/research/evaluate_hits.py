"""Score the hit finder (PolyHits.cpp) on grooves made of recorded drums with known times.

    python evaluate_hits.py KIT --cli hitcli [--count 40]

KIT: Samples/mid of github.com/sfzinstruments/virtuosity_drums (CC0). Grooves of kick, snare with quiet ghost notes,
hi-hats or ride, crashes and tom fills, played by a hand (6 ms rms, its limbs 3 ms apart), over the kit's own ringing. Drums
struck within 15 ms of each other are one hit. A hit no louder than what already rings in every band does not count either
way. `quiet`: 20 dB or more under the groove's loudest.
"""
import argparse, glob, subprocess, tempfile
import numpy as np, soundfile as sf
FS = 44100


def start_of(x):
    d = np.abs(np.diff(x)); p = d[:int(.1 * FS)].max(); return int(np.argmax(d > .1 * p))


def main():
    ap = argparse.ArgumentParser(description=__doc__); ap.add_argument('kit'); ap.add_argument('--cli', required=True); ap.add_argument('--count', type=int, default=40); ap.add_argument('--keep'); ap.add_argument('--least', type=float, default=0); ap.add_argument('--misses', action='store_true'); a = ap.parse_args()
    G = lambda p: sorted(glob.glob(f'{a.kit}/{p}'))
    drums = dict(kick=G('kick/*'), snare=[f for f in G('snare/*center_vl*') if int(f.split('_vl')[-1].split('.')[0]) > 20], ghost=[f for f in G('snare/*center_vl*') if 4 < int(f.split('_vl')[-1].split('.')[0]) < 13],
                 closed=G('hh/*closed*'), half=G('hh/*half*'), open=G('hh/*open*'), ride=G('ride/*'), crash=G('crash/*'), tom=G('htom/*') + G('ltom/*'))
    assert all(drums.values()), {k: len(v) for k, v in drums.items()}
    seen = {}
    tot = dict(tp=0, truth=0, det=0, quiet=0, quiet_tp=0); err = []; miss = {}
    for i in range(a.count):
        rng = np.random.default_rng([7, i]); bpm = rng.uniform(70, 180); s16 = 15 / bpm; T = 10.; x = np.zeros(int((T + 1) * FS)); ev = []
        ride = rng.random() < .3; sixteen = rng.random() < .35 and bpm < 120; swing = rng.random() < .25; kicks = rng.random(16) < .28; kicks[0] = True; hats = ['closed', 'closed', 'half', 'ride'][3 if ride else rng.integers(3)]; ghosts = rng.random(16) < rng.uniform(0, .4)
        n = 0
        while .2 + n * s16 < T - .3:
            t = .2 + n * s16 + rng.normal(0, .006) + (s16 / 3 * 1.0 if swing and n % 4 == 2 else 0); k = n % 16; fill = (n // 16) % 4 == 3 and k >= 12
            put = lambda d, g=0.: ev.append((t + rng.normal(0, .003), d, g + rng.normal(0, 1.5)))
            if fill: put('tom')
            else:
                if kicks[k]: put('kick')
                if k in (4, 12): put('snare')
                elif ghosts[k]: put('ghost')
                if k % 2 == 0 or sixteen: put('open' if k == 14 and rng.random() < .3 else hats, -3)
            if n and n % 64 == 0: put('crash')
            n += 1
        truth, parts = [], []
        for t, d, g in ev:
            f = drums[d][rng.integers(len(drums[d]))]
            if f not in seen:
                y, fs = sf.read(f); y = y.mean(1) if y.ndim > 1 else y
                if fs != FS:
                    from scipy.signal import resample_poly; from math import gcd
                    q = gcd(fs, FS); y = resample_poly(y, FS // q, fs // q)
                seen[f] = (y[:3 * FS], start_of(y))
            y, s = seen[f]; at = max(0, int(t * FS)); m = min(len(y) - s, len(x) - at); x[at:at + m] += y[s:s + m] * 10 ** (g / 20); truth.append((at, np.abs(y).max() * 10 ** (g / 20), d)); parts.append((at, y[s:s + int(.02 * FS)] * 10 ** (g / 20)))
        def heard(at, y):
            w = np.hanning(2 * len(y))[len(y):]; m = x[at:at + len(y)]; y = y[:len(m)]; w = w[:len(m)]; A, B = (np.abs(np.fft.rfft(z * w)) ** 2 for z in (y, m - y)); f = np.fft.rfftfreq(len(y), 1 / FS)
            return any(A[(f >= lo) & (f < hi)].sum() > B[(f >= lo) & (f < hi)].sum() for lo, hi in ((0, 150), (150, 600), (600, 2500), (2500, 7000), (7000, 20000)))
        truth = [(*t, heard(*q)) for t, q in zip(truth, parts)]
        truth.sort(); loud = max(p for _, p, _, _ in truth); hits = []
        for at, p, d, h in truth:
            if hits and at - hits[-1][0] < .015 * FS: hits[-1][1] = max(p, hits[-1][1]); hits[-1][2] += '+' + d; hits[-1][3] |= h
            else: hits.append([at, p, d, h])
        x = x / np.abs(x).max() * .8
        if a.keep: sf.write(f'{a.keep}/groove{i}.wav', x, FS)
        with tempfile.NamedTemporaryFile() as h:
            x.astype('<f4').tofile(h.name); out = subprocess.run([a.cli, h.name], capture_output=True, text=True, check=True).stdout.split('\n')
        det = [int(l.split()[0]) for l in out if l and float(l.split()[1]) >= a.least]; used = set()
        for at, p, d, h in hits:
            q = p < loud * .1; tot['truth'] += h; tot['quiet'] += q and h; c = [j for j in range(len(det)) if j not in used and abs(det[j] - at) < .025 * FS]
            if c: j = min(c, key=lambda j: abs(det[j] - at)); used.add(j); tot['tp'] += h; tot['det'] -= not h; tot['quiet_tp'] += q and h; err.append((det[j] - at) / FS * 1000)
            elif h: miss[d] = miss.get(d, 0) + 1
        tot['det'] += len(det)
    e = np.array(err); r, p = tot['tp'] / tot['truth'], tot['tp'] / max(1, tot['det'])
    print(f"hits {tot['truth']}  found {r:.3f}  right {p:.3f}  F1 {2 * r * p / (r + p):.3f}  quiet ones {tot['quiet_tp']}/{tot['quiet']}  time off: median {np.median(e):+.2f} ms, 95 % within {np.percentile(np.abs(e), 95):.1f} ms")
    if a.misses: print(sorted(miss.items(), key=lambda z: -z[1])[:14])


if __name__ == '__main__': main()
