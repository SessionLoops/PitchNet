"""Score a detector on a musician's own recordings: single-line tracks of one song (lead and backing vocals, bass, solos)
are added together, and what each of them sang or played, read from its own track, is the answer key.

    python evaluate_stacks.py FOLDER --swift swift_f0.onnx --run "old=polyphonic_cli --model nmp.onnx --detector harmonic" --run "new=..." [--out x.json]

FOLDER holds one folder per song. Recordings are only read. A track counts as a single line where SwiftF0 is sure of it
and one pitch explains its sound. Per 11.6 ms frame, a detected note counts when it is within 50 cents of a line.
"""
import argparse, glob, json, os, re, shlex, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
import numpy as np
from math import gcd
from scipy.signal import resample_poly
import soundfile as sf
import onnxruntime as ort
from audio_metrics import write_float_wav

FS, HOP, SECONDS = 44100, 512, 14


def load(p):
    try:
        i = sf.info(p)
        if i.duration < 40 or i.duration > 900: return None
        x, sr = sf.read(p, dtype='float32', always_2d=True)
    except Exception:
        return None
    x = x.mean(1)
    if sr != FS:
        g = gcd(FS, sr); x = resample_poly(x, FS // g, sr // g).astype(np.float32)
    return x


def line(x, swift):
    """f0 per hop (0: not a sure single pitch)."""
    y = resample_poly(x, 160, 441).astype(np.float32)
    f, c = [np.concatenate(v) for v in zip(*[[o[0] for o in swift.run(None, dict(audio=y[a:a + 480000][None], fmin=np.array(40, np.float32), fmax=np.array(1500, np.float32)))]
                                              for a in range(0, len(y) - 1600, 480000)])]
    t = np.arange(len(x) // HOP) * HOP / FS
    i = np.clip(np.round(t * 16000 / 256).astype(int), 0, len(f) - 1)
    f, c = f[i], c[i]
    # one pitch explains it: energy at its harmonics (comb) against all of it
    ok = c > .92
    m = np.where(ok, 69 + 12 * np.log2(np.maximum(f, 1) / 440), -99)
    steady = np.zeros(len(m), bool); steady[3:-3] = np.max([np.abs(m[3:-3] - m[3 + d:len(m) - 3 + d]) for d in (-3, -2, 2, 3)], 0) < 1.2
    keep = np.zeros(len(m))
    N = 4096; w = np.hanning(N)
    for j in np.flatnonzero(ok & steady):
        a = j * HOP - N // 2
        if a < 0 or a + N > len(x): continue
        s = np.abs(np.fft.rfft(x[a:a + N] * w)) ** 2
        s[:3] = 0
        k = f[j] * np.arange(1, int(8000 / f[j])) * N / FS
        k = np.round(k).astype(int)
        b = np.zeros(len(s), bool)
        for d in range(-3, 4): b[np.clip(k + d, 0, len(s) - 1)] = True
        if s[b].sum() > .8 * s.sum() and s.sum() > 1e-3: keep[j] = f[j]
    return keep


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('folder'); ap.add_argument('--swift', required=True); ap.add_argument('--run', action='append', required=True)
    ap.add_argument('--out'); ap.add_argument('--jobs', type=int, default=6); ap.add_argument('--songs', type=int, default=99)
    ap.add_argument('--like', default=r'vox|vocal|bg|harm|bass|solo|lead|sax|horn|trumpet|melod')
    a = ap.parse_args()
    o = ort.SessionOptions(); o.intra_op_num_threads = 4
    swift = ort.InferenceSession(a.swift, o)
    rng = np.random.default_rng(3)
    stacks = []
    for song in sorted(d for d in glob.glob(a.folder + '/*') if os.path.isdir(d))[:a.songs]:
        lines = []
        for p in sorted(glob.glob(song + '/**/*', recursive=True)):
            if p.lower().endswith(('.wav', '.aif', '.aiff')) and re.search(a.like, os.path.basename(p), re.I) and not re.search(r'mix|master|bass drum|drum', os.path.basename(p), re.I) and len(lines) < 9:
                x = load(p)
                if x is None or np.abs(x).max() < .01: continue
                f = line(x, swift)
                sure = (f > 0).sum() * HOP / FS
                if sure > 12: lines.append((os.path.basename(p), x, f))
        # the same recording twice is one line
        uniq = []
        for l in lines:
            n = min([len(l[2])] + [len(u[2]) for u in uniq])
            if not any(np.mean(np.abs(np.log2((l[2][:n] + 1) / (u[2][:n] + 1))) < .003) > .97 or (((l[2][:n] > 0) & (u[2][:n] > 0)).sum() > 300 and
                       np.mean(np.abs(1200 * np.log2(l[2][:n][(l[2][:n] > 0) & (u[2][:n] > 0)] / u[2][:n][(l[2][:n] > 0) & (u[2][:n] > 0)])) < 8) > .8) for u in uniq): uniq.append(l)
        if len(uniq) < 2: continue
        n = min(len(l[2]) for l in uniq); k = int(SECONDS * FS / HOP)
        on = np.array([l[2][:n] > 0 for l in uniq])
        c = np.cumsum(np.pad((on.sum(0) >= 2).astype(float), (1, 0))); s = c[k:] - c[:-k]
        for _ in range(3):
            if s.max() < k * .15: break
            j = int(np.argmax(s)); s[max(0, j - k):j + k] = 0
            use = [i for i in range(len(uniq)) if on[i, j:j + k].sum() > k * .1]
            stacks.append((os.path.basename(song), [uniq[i][0] for i in use], [uniq[i][1][j * HOP:(j + k) * HOP] for i in use], [uniq[i][2][j:j + k] for i in use]))
        print(os.path.basename(song), [l[0] for l in uniq], len(stacks), file=sys.stderr, flush=True)
    runs = [r.split('=', 1) for r in a.run]
    res = {n: [] for n, _ in runs}
    def score(job):
        (name, cmd), (song, names, xs, fs) = job
        n = min(map(len, xs)); mix = sum(x[:n].astype(float) / (np.sqrt(np.mean(x[:n] ** 2)) + 1e-9) * .05 for x in xs)
        mix *= .7 / np.abs(mix).max()
        with tempfile.TemporaryDirectory() as t:
            write_float_wav(t + '/m.wav', mix, FS)
            c = shlex.split(cmd); subprocess.run([c[0], t + '/m.wav', '--json', t + '/m.json', *c[1:]], check=True, capture_output=True)
            js = json.load(open(t + '/m.json'))
        T = len(fs[0]); est = [[] for _ in range(T + 8)]
        for q in js['notes']:
            if q['active']:
                for i, v in enumerate(q['f0']):
                    if q['start'] + i < T: est[q['start'] + i].append(v)
        tp = fp = tot = octv = 0; cents = []; hist = {}; lone = 0
        # frames where every sounding line is sure (a line that sounds unsurely would make a right note look wrong)
        lv = [np.array([np.sqrt(np.mean(x[max(0, i * HOP - 1024):i * HOP + 1024] ** 2)) for i in range(T)]) / (np.sqrt(np.mean(x ** 2)) + 1e-9) for x in xs]
        for i in range(T):
            truth = [f[i] for f in fs if f[i] > 0]
            if not truth: continue
            left = list(est[i])
            for v in truth:
                tot += 1
                d = [abs(1200 * np.log2(e / v)) for e in left]
                if d and min(d) < 50: tp += 1; cents.append(min(d)); left.pop(int(np.argmin(d)))
                elif any(abs(1200 * np.log2(e / w)) < 10 for e in est[i] for w in truth if abs(1200 * np.log2(w / v)) < 45 and w != v): tot -= 1   # unison lines: one note
            if all(f[i] > 0 or l[i] < .03 for f, l in zip(fs, lv)): 
                fp += len(left)
                for e in left:
                    d = 12 * np.log2(e / np.array(truth)); d = int(round(float(d[np.argmin(np.abs(d))]))); d = max(-13, min(13, d))
                    hist[d] = hist.get(d, 0) + 1
                octv += sum(any(abs(abs(1200 * np.log2(e / v)) - s) < 50 for v in truth for s in (1200, 1902, 2400)) for e in left)
        sure = sum(1 for i in range(T) if any(f[i] > 0 for f in fs) and all(f[i] > 0 or l[i] < .03 for f, l in zip(fs, lv)))
        return name, dict(song=song, names=names, tp=tp, total=tot, extra=fp, extra_octave=octv, sure=sure, near=hist, cents=float(np.median(cents)) if cents else None)
    with ThreadPoolExecutor(a.jobs) as pool:
        for name, r in pool.map(score, [(r, s) for s in stacks for r in runs]): res[name].append(r)
    print(f'{len(stacks)} stacks from {len({s[0] for s in stacks})} songs, {np.mean([len(s[1]) for s in stacks]) if stacks else 0:.1f} lines each')
    for n, rs in res.items():
        tp, tot, ex, su, oc = [sum(r[k] for r in rs) for k in ('tp', 'total', 'extra', 'sure', 'extra_octave')]
        print(f'{n:12s} pitch found {tp / max(1, tot):.3f}   extra notes per frame {ex / max(1, su):.3f} (octave/fifth {oc / max(1, su):.3f})   off {np.median([r["cents"] for r in rs if r["cents"] is not None]):.1f} cents')
    for n, rs in res.items():
        h = {}
        for r in rs:
            for k, v in r['near'].items(): h[k] = h.get(k, 0) + v
        su = sum(r['sure'] for r in rs)
        print(f'{n:12s} extra notes by semitones from the nearest line: ' + ' '.join(f'{k:+d}:{h[k] / su:.3f}' for k in sorted(h)))
        w = sorted(rs, key=lambda r: -r['extra'])[:5]
        print('     most extra: ' + '; '.join(f"{r['song']} {r['names']} {r['extra'] / max(1, r['sure']):.2f}" for r in w))
    if a.out: json.dump(res, open(a.out, 'w'))


if __name__ == '__main__':
    main()
