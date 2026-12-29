"""Training data for ShareNet: chords, lines and voices with known stems, through the engine's own sound model.

    python make_shares.py LIB OUT --cli polyphonic_cli --count 1800 [--role train --seed 31]

Each mixture is analysed with its true notes (some left out, some a little early or late, as a detector would), and
`polyphonic_cli --dump-shares` writes what the network sees for each note and the share of each bin that is
really the note's. OUT.f16 holds them one after another, OUT.json where each starts.
"""
import argparse, json, os, struct, subprocess, tempfile
from concurrent.futures import ProcessPoolExecutor
import numpy as np
from scipy.signal import fftconvolve, lfilter, resample_poly
from audio_metrics import write_float_wav
from make_hard_corpus import KINDS, Library, pieces
from chords import line, voicing
import train_notenet

FS, HOP, W, CH = 44100, 512, 13, 58
LIB = {}


def voices(rng, total):
    """Sung harmonies: two to four voices moving together."""
    m = train_notenet.Material(None, 0)
    sr = train_notenet.SR
    n = int(total * sr)
    out = []
    count = int(rng.integers(2, 5))
    rhythm = line(rng, 50, 74, .1, total - .3, .2, 1.2)
    chords = [voicing(rng, ['triad', 'seventh', 'cluster', 'extended'][rng.integers(4)], 46, 76) for _ in rhythm]
    for v in range(count):
        ns = [(c[v % len(c)] + 12 * (v // len(c)) + float(rng.normal(0, .08)), t + float(rng.uniform(0, .03)), d, float(rng.uniform(-5, 1)))
              for (_, t, d), c in zip(rhythm, chords)]
        _, ev = m.singer(rng, ns, n)
        for midi, a, y in ev:
            s = np.zeros(n)
            s[a:a + len(y)] = y
            s = resample_poly(s, 2, 1)[:int(total * FS)] * .05
            out.append((midi, a / sr, (a + len(y)) / sr, np.pad(s, (0, max(0, int(total * FS) - len(s))))))
    return out


def one(job):
    lib, role, seed, i, cli, total = job
    rng = np.random.default_rng([seed, i])
    if (lib, role) not in LIB:
        LIB[lib, role] = Library(lib, role)
    L = LIB[lib, role]
    if len(L.cache) > 1500: L.cache.clear()
    n = int(total * FS)
    kind = [*KINDS[1:], 'voices', 'voices', 'strum', 'strum', 'octaves', 'band'][rng.integers(len(KINDS) + 5)]
    notes = []
    if kind == 'voices':
        notes = voices(rng, total)
    else:
        for inst, m, on, dur, g in pieces(rng, L, kind, total):
            x = L.note(rng, inst, float(m), dur, g)
            if rng.random() < .1:
                k = 10 ** (rng.uniform(0, 26) / 20) / np.abs(x).max()
                y = np.tanh(k * x); x = y * np.sqrt(np.mean(x ** 2) / (np.mean(y ** 2) + 1e-12))
            s = np.zeros(n); a = int(on * FS); k = min(len(x), n - a); s[a:a + k] = x[:k]
            env = np.abs(x[:k]); live = np.flatnonzero(env > env.max() * 10 ** (-40 / 20))
            notes.append((float(m), on, min(total, on + min(dur, (live[-1] + 1) / FS)), s))
    if not notes: return []
    # the same EQ and room for all of them: still a sum of known stems
    f = []
    for _ in range(int(rng.integers(0, 3))):
        A = 10 ** (rng.uniform(-9, 9) / 40); w = 2 * np.pi * np.exp(rng.uniform(np.log(90), np.log(7000))) / FS; al = np.sin(w) / 2 / rng.uniform(.4, 2)
        f.append(([1 + al * A, -2 * np.cos(w), 1 - al * A], [1 + al / A, -2 * np.cos(w), 1 - al / A]))
    ir = None
    if rng.random() < .35:
        k = int(rng.uniform(.1, 1.2) * FS)
        ir = rng.standard_normal(k) * np.exp(-np.arange(k) / k * 6.9); ir *= rng.uniform(.03, .3) / np.sqrt(np.sum(ir ** 2)); ir[0] += 1
    stems = []
    for *_, s in notes:
        for b, a in f: s = lfilter(b, a, s)
        if ir is not None: s = fftconvolve(s, ir)[:n]
        stems.append(s)
    mix = np.sum(stems, 0)
    k = .7 / (np.abs(mix).max() + 1e-9)
    mix = mix * k + rng.standard_normal(n) * 10 ** (rng.uniform(-90, -50) / 20)
    T = int(total * 22050 / 256) + 1
    t = np.arange(T) * 256 / 22050
    ev, on = np.full((T, 88), .02, np.float32), np.full((T, 88), .02, np.float32)
    for midi, a, b, _ in notes:
        key = round(midi) - 21
        if not 0 <= key < 88 or rng.random() < .06: continue
        a = a + rng.uniform(-.012, .018); b = b + rng.uniform(-.08, .08)
        ev[(t >= a) & (t < b), key] = .97; j = max(0, round(a * 22050 / 256)); on[j:j + 2, key] = .9
    with tempfile.TemporaryDirectory() as tmp:
        write_float_wav(f'{tmp}/m.wav', mix, FS)
        open(f'{tmp}/e.ev', 'wb').write(struct.pack('<i', T) + t.astype('<f4').tobytes() + ev.tobytes() + on.tobytes())
        with open(f'{tmp}/s.f32', 'wb') as h:
            for s in stems: h.write((s * k).astype('<f4').tobytes())
        open(f'{tmp}/n.txt', 'w').write('\n'.join(f'{m} {a} {b}' for m, a, b, _ in notes))
        subprocess.run([cli, f'{tmp}/m.wav', '--evidence', f'{tmp}/e.ev', '--detector', 'learned', '--dump-shares', f'{tmp}/s.f32', f'{tmp}/n.txt', f'{tmp}/o.bin'],
                       check=True, capture_output=True)
        raw = open(f'{tmp}/o.bin', 'rb').read()
    out, p = [], 0
    while p < len(raw):
        F, H = struct.unpack_from('<ii', raw, p); p += 8
        g = F * H
        a = np.frombuffer(raw, '<f4', g * (CH + 2 * W), p); p += 4 * g * (CH + 2 * W)
        x = a[:g * CH].reshape(CH, F, H)
        mx, want = a[g * CH:g * (CH + W)].reshape(F, H, W), a[g * (CH + W):].reshape(F, H, W)
        mx = np.where(mx < 0, 0, mx) / (mx.max() + 1e-9)
        z = np.concatenate([x, mx.transpose(2, 0, 1), np.clip(want, -1, 2).transpose(2, 0, 1)]).astype(np.float16)
        if F >= 8: out.append((F, H, kind, z.transpose(1, 0, 2).tobytes()))       # [F, CH + 26, H]
    return out


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('lib'); ap.add_argument('out'); ap.add_argument('--cli', required=True)
    ap.add_argument('--count', type=int, default=1800); ap.add_argument('--role', default='train')
    ap.add_argument('--seed', type=int, default=31); ap.add_argument('--jobs', type=int, default=os.cpu_count())
    a = ap.parse_args()
    index, pos = [], 0
    with ProcessPoolExecutor(a.jobs) as pool, open(a.out + '.f16', 'wb') as f:
        for i, res in enumerate(pool.map(one, [(a.lib, a.role, a.seed, i, a.cli, 4.0) for i in range(a.count)], chunksize=4)):
            for F, H, kind, b in res:
                f.write(b); index.append([pos, F, H, kind]); pos += len(b) // 2
            if i % 200 == 199: print(i + 1, len(index), 'notes', round(pos * 2 / 1e9, 1), 'GB', flush=True)
    json.dump(index, open(a.out + '.json', 'w'))
    print(len(index), 'notes')
