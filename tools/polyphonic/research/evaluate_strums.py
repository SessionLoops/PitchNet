"""Strummed guitar moved as a whole, a semitone to a major third up and down: what is lost?

    python evaluate_strums.py LIB --run "pitchnet=polyphonic_cli --model notenet.onnx --detector learned --shares sharenet.onnx" [--count 10] [--keep DIR]

Strums of recorded acoustic and electric guitars (make_library.py, test instruments). The answer key is the same strum
with every string's own recording played at the new pitch, as a sampler does, attacks in place. Rubber Band 3 (through
pedalboard) runs beside it as a reference. Lower is better everywhere:
  attack  the course of the sound from 20 ms before to 60 ms after each stroke, in 24 bands above 300 Hz, 2 ms steps (dB error re the key)
  early   sound in the 15 ms before a stroke that should not be there (dB over the key's)
  flutter 16-64 Hz modulation of the bands beside the key's (dB; +: rougher, -: duller)
  clicks  bursts above 1.5 kHz, 12 dB over anything the key has within 20 ms (per second)
  tone    long-term balance of the bands against the key (dB rms)
"""
import argparse, json, os, shlex, subprocess, tempfile
from concurrent.futures import ThreadPoolExecutor
import numpy as np, soundfile as sf
from scipy.signal import butter, sosfilt
from make_hard_corpus import Library
from chords import guitar_chord

FS = 44100


def bands(x, lo=300., hi=9000., n=24):
    N = len(x); X = np.fft.rfft(x); f = np.arange(len(X)) * FS / N
    out = []
    for c in np.geomspace(lo, hi, n):
        w = 24.7 * (4.37e-3 * c + 1) * 1.1
        H = np.exp(-.5 * ((f - c) / w) ** 2)
        Y = np.zeros(N, complex); Y[:len(X)] = 2 * X * H
        e = np.abs(np.fft.ifft(Y)) ** 2
        k = 88                                                     # 2 ms
        m = N // k; out.append(e[:m * k].reshape(m, k).mean(1))
    return np.sqrt(np.array(out))


def strums(L, rng, inst, seconds=6.0):
    t, notes, on = .3, [], []
    while t < seconds - .7:
        d = float(rng.choice([.25, .33, .5, .5, .75, 1.2])); ch = guitar_chord(rng); gap = float(rng.uniform(.004, .022))
        if rng.random() < .4: ch = ch[::-1]
        on.append(t)
        g0 = rng.uniform(-5, 0)
        for i, m in enumerate(ch): notes.append((m, t + i * gap, d - i * gap + .05, g0 + float(rng.uniform(-3, 1))))
        t += d
    return notes, on


def chords(L, rng, inst, seconds=6.0):
    from chords import voicing
    t, notes, on = .3, [], []; lo, hi = max(L.range[inst][0], 40), min(L.range[inst][1], 84)
    while t < seconds - .9:
        d = float(rng.choice([.5, .75, 1., 1.5, 2.])); ch = voicing(rng, ['triad', 'seventh', 'extended'][rng.integers(3)], lo + 4, hi - 4); on.append(t); arp = rng.random() < .3
        for i, m in enumerate(ch): notes.append((m, t + (i * .09 if arp else float(rng.uniform(0, .012))), d - (i * .09 if arp else 0) + .05 if d > .09 * len(ch) + .2 else .3, float(rng.uniform(-6, 0))))
        t += d
    return notes, on


def line(L, rng, inst, seconds=6.0):
    t, notes, on = .3, [], []; lo, hi = max(L.range[inst][0], 28), min(L.range[inst][1], 50); m = int(rng.integers(lo, hi))
    while t < seconds - .7:
        d = float(rng.choice([.2, .25, .33, .5, .75])); m = int(np.clip(m + rng.choice([-7, -5, -3, -2, 0, 0, 2, 3, 5, 7, 12]), lo, hi)); on.append(t); notes.append((m, t, d, float(rng.uniform(-4, 0)))); t += d
    return notes, on


def play(L, seed, inst, notes, seconds, st, real=False, some=0):
    x = np.zeros(int(seconds * FS))
    for i, (m, on, dur, g) in enumerate(notes):
        if some and i // some % 2: st_ = 0
        else: st_ = st
        c = min(L.by[inst], key=lambda c: abs(c['midi'] - m - (st_ if real else 0))); y, _ = sf.read(f"{L.lib}/{c['path']}")
        r = 2 ** ((m + st_ - c['midi']) / 12); p = np.arange(int((dur + .05) * FS)) * r; p = p[p < len(y) - 2]
        i0 = p.astype(int); u = p - i0
        z = np.interp(p, np.arange(len(y)), y) if False else y[i0] * (1 - u) + y[i0 + 1] * u
        k = min(len(z), int(.05 * FS)); z[-k:] *= np.cos(np.linspace(0, np.pi / 2, k)) ** 2
        z = z / (np.sqrt(np.mean(y[:int(.3 * FS)] ** 2)) + 1e-9) * 10 ** (g / 20) * .05
        a = int(on * FS); k = min(len(z), len(x) - a); x[a:a + k] += z[:k]
    return x


def clicks(y, ref):
    H = butter(4, 1500, 'high', fs=FS, output='sos'); e = lambda x: (sosfilt(H, x)[:len(x) // 44 * 44].reshape(-1, 44) ** 2).mean(1)
    a, b = e(ref), e(y); n = min(len(a), len(b)); loc = np.array([a[max(0, i - 20):i + 21].max() for i in range(n)]) + 1e-9
    return float((b[:n] > 16 * loc).sum()) / (len(ref) / FS)


def scores(y, ref, on):
    n = min(len(y), len(ref)); pops = clicks(y[:n], ref[:n]); A, B = bands(y[:n]), bands(ref[:n]); T = min(A.shape[1], B.shape[1]); A, B = A[:, :T], B[:, :T]
    g = np.sqrt((B ** 2).mean(1) / ((A ** 2).mean(1) + 1e-20)); tone = 20 * np.log10(1 / g); tone -= np.average(tone, weights=(B ** 2).mean(1) ** .3)
    A = A * g[:, None]
    ev = e0 = pa = pb = 0.
    for t in on:
        i = int(t * FS / 88); w = slice(max(0, i - 10), i + 30); ev += ((A[:, w] - B[:, w]) ** 2 / ((B[:, w] ** 2).mean(1, keepdims=True) + 1e-20)).mean(); e0 += 1
        w = slice(max(0, i - 9), max(1, i - 1)); pa += (A[:, w] ** 2).mean(); pb += (B[:, w] ** 2).mean()
    def mod(E):
        E = np.log(E + E.max() * 1e-3); E = E - E.mean(1, keepdims=True); S = np.abs(np.fft.rfft(E * np.hanning(E.shape[1]), axis=1)) ** 2
        f = np.arange(S.shape[1]) * (FS / 88) / E.shape[1]; return S[:, (f > 16) & (f < 64)].sum(1)
    return dict(attack=10 * np.log10(ev / e0), early=10 * np.log10(pa / pb), flutter=float(np.mean(10 * np.log10(mod(A) / mod(B)))), tone=float(np.sqrt(np.average(tone ** 2, weights=(B ** 2).mean(1) ** .3))), clicks=pops)


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('lib'); ap.add_argument('--run', action='append', default=[]); ap.add_argument('--count', type=int, default=10)
    ap.add_argument('--keep'); ap.add_argument('--shifts', default='-4,-3,-2,-1,1,2,3,4'); ap.add_argument('--jobs', type=int, default=2); ap.add_argument('--insts', help='chords on these instead, e.g. piano_kawai,organ_pipe'); ap.add_argument('--no-reference', action='store_true'); ap.add_argument('--line', action='store_true', help='one note at a time (bass lines)'); ap.add_argument('--real', action='store_true', help='the key is the instrument really played at the new pitch, not each note resampled'); ap.add_argument('--role', default='test'); ap.add_argument('--some', type=int, default=0, help='move so many notes, leave so many, and so on (with --line)'); ap.add_argument('--each', action='store_true', help='a line per shift'); a = ap.parse_args()
    L = Library(a.lib, a.role); insts = a.insts.split(',') if a.insts else ['aguitar_shiny', 'eguitar_shiny']; runs = [r.split('=', 1) for r in a.run]; S = [int(s) for s in a.shifts.split(',')]
    def job(i):
        rng = np.random.default_rng([91, i]); inst = insts[i % len(insts)]; notes, on = (line if a.line else chords if a.insts and 'guitar' not in a.insts else strums)(L, rng, inst); x = play(L, i, inst, notes, 6.0, 0); k = .5 / np.abs(x).max(); out = []
        with tempfile.TemporaryDirectory() as t:
            sf.write(t + '/x.wav', x * k, FS, subtype='FLOAT')
            js = {}
            for n, cmd in runs:
                c = shlex.split(cmd); subprocess.run([c[0], t + '/x.wav', *c[1:], '--json', t + '/n.json'], check=True, capture_output=True); j = json.load(open(t + '/n.json')); js[n] = [q for q, z in enumerate(j['notes']) if z['active'] and (not a.some or int(np.argmin([abs(v[1] - z['start'] * j['hop'] / j['sampleRate']) for v in notes])) // a.some % 2 == 0)]
            for st in S:
                ref = play(L, i, inst, notes, 6.0, st, a.real, a.some) * k; ys = {'resampled': play(L, i, inst, notes, 6.0, st) * k} if a.real else {}
                if not a.no_reference:
                  import pedalboard
                  ys['rubberband'] = pedalboard.time_stretch((x * k).astype(np.float32), FS, 1.0, float(st), high_quality=True)[0].astype(float)
                for n, cmd in runs:
                    c = shlex.split(cmd); subprocess.run([c[0], t + '/x.wav', *c[1:], *sum([['--edit', f'{q}:{st}'] for q in js[n]], []), '--take-background', '--out', t + '/y.wav'], check=True, capture_output=True); ys[n] = sf.read(t + '/y.wav')[0]
                for n, y in ys.items():
                    out.append((n, inst, st, scores(y, ref, on)))
                    if a.keep and i < 2: os.makedirs(a.keep, exist_ok=True); sf.write(f'{a.keep}/{i}_{st:+d}_{n}.wav', y, FS)
                if a.keep and i < 2: sf.write(f'{a.keep}/{i}_{st:+d}_key.wav', ref, FS)
        return out
    with ThreadPoolExecutor(a.jobs) as p: R = [r for o in p.map(job, range(a.count)) for r in o]
    names = list(dict.fromkeys(r[0] for r in R))
    print(f'{"":26s}' + ''.join(f'{m:>9s}' for m in ('attack', 'early', 'flutter', 'tone', 'clicks')))
    for inst in insts:
        for lab, f in ([(f'{s:+d}', lambda q, s=s: q == s) for s in S] if a.each else (('down', lambda s: s < 0), ('up', lambda s: s > 0))):
            for n in names:
                q = [r[3] for r in R if r[0] == n and r[1] == inst and f(r[2])]
                print(f'{inst[:8]:9s}{lab:5s}{n:12s}' + ''.join(f'{np.mean([z[m] for z in q]):9.2f}' for m in ('attack', 'early', 'flutter', 'tone', 'clicks')))


if __name__ == '__main__':
    main()
