"""Pitch curves against known answers: sung vowels (f0_compare/synth.py) and plucked lines, clean, 10 dB of noise, a hall.

    pitch_race.py make <folder>            writes <voice>_<n>_<condition>.wav and .npy (Hz every 5 ms, 0 unvoiced)
    pitchnet_takes --f0 [--rmvpe] <folder>/*.wav > curves.txt
    pitch_race.py score <folder> curves.txt
"""
import collections, glob, os, sys
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'f0_compare'))
SR = 44100

def pluck(rng, lo, hi, dur, decay):
    """A plucked string with stiff-string partials; its pitch is the first partial's."""
    n = int(dur * SR); x = np.zeros(n); f0 = np.zeros(n); pos = 0; m = rng.integers(lo, hi)
    while pos < n:
        L = int(rng.uniform(0.18, 0.7) * SR); m = int(np.clip(m + rng.choice([-7, -5, -3, -2, -1, 1, 2, 3, 5, 7, 12, -12]), lo, hi)); L = min(L, n - pos)
        f = 440 * 2 ** ((m + rng.normal(0, 0.06) - 69) / 12); t = np.arange(L) / SR; B = 1e-4; pick = rng.uniform(0.08, 0.25); y = np.zeros(L)
        for k in range(1, 40):
            fk = k * f * np.sqrt((1 + B * k * k) / (1 + B))
            if fk > 9000: break
            y += np.sin(np.pi * k * pick) / k * np.exp(-t * (1.2 + 0.25 * k) * decay) * np.sin(2 * np.pi * fk * t + rng.uniform(0, 6.28))
        y *= np.minimum(1, t / 0.002) * np.minimum(1, (L / SR - t) / 0.01); x[pos:pos + L] += y; f0[pos:pos + L] = f; pos += L
    return x / np.abs(x).max() * 0.6, f0

def make(folder):
    import soundfile as sf
    from scipy.signal import fftconvolve
    from synth import f0_track, render, reverb_ir, add_noise
    os.makedirs(folder, exist_ok=True); rng = np.random.default_rng(11); items = []
    for voice, lo, hi in (('bass', 40, 58), ('baritone', 45, 65), ('alto', 55, 74), ('soprano', 60, 81)):
        for i in range(5):
            f0 = f0_track(rng, lo, hi, 14, [0, 30, 60, 100, 40][i], i % 2 == 1); items.append((voice, i, render(f0, rng, list(rng.permutation(list('aeiou')))), f0))
    for name, lo, hi, d in (('bassgtr', 28, 50, 1.0), ('guitar', 40, 76, 1.6)):
        for i in range(5): x, f0 = pluck(rng, lo, hi, 14, d); items.append((name, i, x, f0))
    ir = reverb_ir(rng)
    for name, i, x, f0 in items:
        w = fftconvolve(x, ir)[:len(x)]; w = x + 0.5 * w / np.abs(w).max() * np.abs(x).max()
        for c, y in (('clean', x), ('noise', add_noise(x, 10, rng)), ('hall', w)):
            sf.write('%s/%s_%d_%s.wav' % (folder, name, i, c), (y / np.abs(y).max() * 0.7).astype(np.float32), SR, subtype='FLOAT')
        np.save('%s/%s_%d.npy' % (folder, name, i), f0[::int(0.005 * SR)])

def score(folder, curves):
    got = collections.defaultdict(list)
    for line in open(curves, errors='replace'):
        w = line.rstrip().split('|')
        if len(w) == 3: got[w[0].split('/')[-1]].append((float(w[1]), float(w[2])))
    rows = collections.defaultdict(list)
    for name, c in got.items():
        kind, i, cond = name.rsplit('_', 2); truth = np.load('%s/%s_%s.npy' % (folder, kind, i)); c = np.array(c)
        k = np.round(c[:, 0] / (int(0.005 * SR) / SR)).astype(int); ok = (k > 2) & (k < len(truth) - 3); k, h = k[ok], c[ok, 1]; f = truth[k]
        near = np.stack([truth[k + d] for d in (-3, 3)]); steady = (f > 0) & (near.min(0) > 0) & (np.abs(np.log2(np.maximum(near, 1) / np.maximum(f, 1))).max(0) < 0.06)
        v = steady & (h > 0); e = 1200 * np.log2(h[v] / f[v]); near50 = np.abs(e) < 50; quiet = f == 0
        rows[(kind, cond)].append((steady.sum(), v.sum(), near50.sum(), (np.abs(np.abs(e) - 1200) < 80).sum(), np.median(np.abs(e[near50])) if near50.any() else 99, quiet.sum(), (quiet & (h > 0)).sum()))
    for cond in ('clean', 'noise', 'hall'):
        for kind in ('bass', 'baritone', 'alto', 'soprano', 'bassgtr', 'guitar'):
            r = np.array(rows[(kind, cond)], float)
            if len(r): print('  %-5s %-8s right %5.1f | octave %4.1f | found voiced %5.1f | off by %4.1f cents | voiced in silence %5.1f' % (cond, kind, 100 * r[:, 2].sum() / r[:, 0].sum(), 100 * r[:, 3].sum() / r[:, 0].sum(), 100 * r[:, 1].sum() / r[:, 0].sum(), np.median(r[:, 4]), 100 * r[:, 6].sum() / max(1, r[:, 5].sum())))

if sys.argv[1] == 'make': make(sys.argv[2])
else: score(sys.argv[2], sys.argv[3])
