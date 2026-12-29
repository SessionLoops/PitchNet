"""Train NoteNet: which notes sound (and start) in each frame of a recording of several notes at once.

    python train_notenet.py LIB OUT --minutes 90 [--resume]        # LIB: make_library.py's folder (train role only)
    python train_notenet.py LIB OUT --export notenet.onnx

It replaces Basic Pitch's note posteriorgram as the detector's evidence, on the same 2 s windows and frame grid
(43,844 samples at 22.05 kHz, 172 frames of 256, 88 semitones from A0). Basic Pitch has 17 thousand weights and hears
harmonics 1-7; this one has about 0.7 million, two time/frequency resolutions, harmonics up to the 12th and a second
of context either way.

The material is made on the fly from recorded single notes (chords.py): chords of every kind, strums, moving
harmonies, lines and bass at once, through drive, EQ, chorus and rooms, plus synthesized singing (glides, vibrato,
vowels). No test instrument and no user recording is in it.
"""
import argparse, json, math, os, time
import numpy as np, soundfile as sf
from scipy.signal import fftconvolve, lfilter, resample_poly
import torch
import torch.nn as nn
import torch.nn.functional as F
from chords import CHORDS, guitar_chord, line, voicing

SR, HOP, FRAMES, WIN = 22050, 256, 172, 43844


# ------------------------------------------------------------------ material
def pack(lib):
    """The training recordings at 22.05 kHz in one memory-mapped file."""
    cat = [c for c in json.load(open(f'{lib}/catalog.json')) if c['role'] == 'train']
    out, idx = f'{lib}/train22k.i16', f'{lib}/train22k.json'
    if not os.path.exists(idx):
        pos, items = 0, []
        with open(out, 'wb') as f:
            for c in cat:
                x, _ = sf.read(f"{lib}/{c['path']}")
                x = resample_poly(x, 1, 2)
                x = x / (np.abs(x).max() + 1e-9)
                w = int(.2 * SR)
                rms = math.sqrt(max(np.mean(x[i:i + w] ** 2) for i in range(0, max(1, len(x) - w), w // 2)))
                (x * 32000).astype(np.int16).tofile(f)
                items.append(dict(inst=c['inst'], family=c['family'], midi=c['midi'], at=pos, n=len(x), rms=rms))
                pos += len(x)
        json.dump(items, open(idx, 'w'))
    return out, idx


class Material(torch.utils.data.IterableDataset):
    SECONDS = 6.4
    ORGANS = 7                                                    # of about 24 chord parts

    def __init__(self, lib, seed):
        self.lib, self.seed = lib, seed

    def setup(self):
        self.x = np.memmap(f'{self.lib}/train22k.i16', np.int16, 'r')
        self.by, self.fam = {}, {}
        for c in json.load(open(f'{self.lib}/train22k.json')):
            self.by.setdefault(c['inst'], []).append(c)
            self.fam.setdefault(c['family'], set()).add(c['inst'])
        self.fam = {k: sorted(v) for k, v in self.fam.items()}
        self.midis = {i: np.array([c['midi'] for c in cs]) for i, cs in self.by.items()}

    def __iter__(self):
        info = torch.utils.data.get_worker_info()
        self.setup()
        rng = np.random.default_rng([self.seed, info.id if info else 0])
        while True:
            x, note, onset, weight = self.scene(rng)
            k = int(rng.integers(0, 3000))
            for w in range(3):
                a = k + w * WIN
                f0 = a / HOP
                rows = np.round(f0 + np.arange(FRAMES)).astype(int)
                yield (torch.from_numpy(x[a:a + WIN].astype(np.float32)), torch.from_numpy(note[rows]),
                       torch.from_numpy(onset[rows]), torch.from_numpy(weight[rows]))

    # ---- one note
    def recorded(self, rng, inst, midi, dur, bend):
        m = self.midis[inst]
        near = np.flatnonzero(np.abs(m - midi) < np.abs(m - midi).min() + 1.6)
        c = self.by[inst][int(near[rng.integers(len(near))])]
        ratio = 2 ** ((midi - c['midi']) / 12)
        rel = float(rng.uniform(.02, .25))
        n = int((dur + rel) * SR)
        if bend is None:
            pos = np.arange(n) * ratio
        else:
            pos = np.cumsum(ratio * 2 ** (bend(np.arange(n) / SR) / 1200))
        pos = pos[pos < c['n'] - 2]
        if len(pos) < 200:
            return None
        src = self.x[c['at']:c['at'] + c['n']]
        i = pos.astype(np.int64)
        u = (pos - i).astype(np.float32)
        a0, a1 = src[i].astype(np.float32), src[i + 1].astype(np.float32)
        y = (a0 + u * (a1 - a0)) / 32000 / (c['rms'] + 1e-9)
        d = int(dur * SR)
        if len(y) > d:
            y[d:] *= np.cos(np.linspace(0, np.pi / 2, len(y) - d)) ** 2
        return y

    def part(self, rng, inst, notes, n):
        """Audio of one instrument's notes (midi, onset, duration, gain) and its label events."""
        out, ev = np.zeros(n, np.float32), []
        vib = rng.random() < (.4 if self.by[inst][0]['family'] in ('guitar', 'strings', 'reed', 'flute', 'voice') else .05)
        depth, rate, phase = rng.uniform(5, 45), rng.uniform(4.5, 6.8), rng.uniform(0, 6.28)
        for m, on, dur, g in notes:
            bend = None
            if vib and dur > .3:
                start = rng.uniform(.05, .4)
                bend = lambda t: depth * np.clip((t - start) / .3, 0, 1) * np.sin(6.283 * rate * t + phase)
            y = self.recorded(rng, inst, m, dur, bend)
            if y is None:
                continue
            y = y * 10 ** (g / 20)
            a = int(on * SR)
            k = min(len(y), n - a)
            if k < 400:
                continue
            out[a:a + k] += y[:k]
            ev.append((m, a, y[:k]))
        return out, ev

    def singer(self, rng, notes, n):
        """A synthesized voice: glottal harmonics through moving vowels, glides into notes, vibrato, breath."""
        out, ev = np.zeros(n, np.float32), []
        tract = rng.uniform(.88, 1.18)
        vowels = np.array([[800, 1150, 2900, 3900], [350, 2000, 2800, 3600], [270, 2290, 3010, 3700], [450, 800, 2830, 3800],
                           [325, 700, 2700, 3700], [640, 1190, 2390, 3500], [530, 1840, 2480, 3600]]) * tract
        depth, rate = rng.uniform(5, 90), rng.uniform(4.6, 6.6)
        tilt = rng.uniform(6, 15)
        prev = None
        for m, on, dur, g in notes:
            k = min(int((dur + .06) * SR), n - int(on * SR))
            if k < 800:
                continue
            t = np.arange(k) / SR
            start = rng.uniform(.1, .5)
            c = depth * np.clip((t - start) / .4, 0, 1) * np.sin(6.283 * rate * t + rng.uniform(0, 6.28))
            slide = (prev - m) * 100 if prev is not None and rng.random() < .5 and abs(prev - m) < 8 else rng.uniform(-150, 40) * (rng.random() < .5)
            c = c + slide * np.exp(-t / rng.uniform(.01, .05)) + np.interp(t, np.linspace(0, t[-1], 9), rng.normal(0, 9, 9))
            f = 440 * 2 ** ((m - 69 + c / 100) / 12)
            ph = np.cumsum(f) * 2 * np.pi / SR
            v0, v1 = vowels[rng.integers(7)], vowels[rng.integers(7)]
            f0 = float(np.median(f))
            y = np.zeros(k, np.float32)
            mix = np.clip(t / (t[-1] + 1e-6), 0, 1).astype(np.float32)
            z = np.exp(1j * (ph % 6.283185307)).astype(np.complex64)
            zh = np.ones(k, np.complex64)
            for h in range(1, min(45, int(9500 / f0)) + 1):
                zh = zh * z
                def lev(v):
                    e = sum(10 ** (-i * 5 / 20) / (1 + ((h * f0 - fc) / (60 + .06 * fc)) ** 2) ** .75 for i, fc in enumerate(v))
                    return (e + .01) * 10 ** (-tilt * math.log2(h) / 20 * .6)
                y += (lev(v0) * (1 - mix) + lev(v1) * mix) * zh.imag
            y += rng.uniform(.005, .06) * lfilter([1, -.9], [1], rng.standard_normal(k)).astype(np.float32) * np.abs(y).max()
            at, re = min(k // 2, int(rng.uniform(.01, .08) * SR)), min(k // 2, int(.06 * SR))
            y[:at] *= np.linspace(0, 1, at); y[-re:] *= np.linspace(1, 0, re)
            y *= 10 ** (g / 20) / (np.sqrt(np.mean(y ** 2)) + 1e-9)
            a = int(on * SR)
            out[a:a + k] += y
            ev.append((m, a, y))
            prev = m
        return out, ev

    def drawbars(self, rng, notes, n):
        """A tonewheel or pipe organ with a random registration: ranks at 16', 5 1/3', 8', 4', 2 2/3', 2', ... of the key,
        which is what the label says, however strong its neighbours are. Key click, leakage, rotary speaker."""
        out, ev = np.zeros(n, np.float32), []
        ranks = np.array([.5, 1.5, 1, 2, 3, 4, 5, 6, 8])
        lev = np.where(rng.random(9) < .55, rng.uniform(0, 1, 9), 0)
        lev[2] = max(lev[2], rng.uniform(.3, 1))
        tones = [(1, 1.)] if rng.random() < .6 else [(h, float(rng.uniform(0, .5)) / h) for h in range(1, 7)]
        tones[0] = (1, 1.)
        for m, on, dur, g in notes:
            a = int(on * SR); k = min(int((dur + .02) * SR), n - a)
            if k < 800: continue
            t = np.arange(k) / SR
            f0 = 440 * 2 ** ((m - 69) / 12)
            y = np.zeros(k)
            for q, l in zip(ranks, lev):
                for h, w in tones:
                    f = f0 * q * h * 2 ** (rng.normal(0, 1.5) / 1200)
                    while f > 6200 and q > 1: f /= 2                # foldback
                    if l > 0 and f < 9500: y += l * w * np.sin(2 * np.pi * f * t + rng.uniform(0, 6.28))
            at, re = min(k // 2, int(rng.uniform(.001, .03) * SR)), min(k // 2, int(rng.uniform(.004, .05) * SR))
            y[:at] *= np.linspace(0, 1, at); y[-re:] *= np.linspace(1, 0, re)
            y = (y * 10 ** (g / 20) * .7 / (np.sqrt(np.mean(y ** 2)) + 1e-9)).astype(np.float32)
            out[a:a + k] += y
            ev.append((m, a, y))
        if rng.random() < .7:                                     # rotary speaker: pitch and level
            t = np.arange(n) / SR
            rate, depth = float(rng.choice([rng.uniform(.6, 1.1), rng.uniform(5.5, 7.2)])), rng.uniform(.05, .35)
            ph = 2 * np.pi * rate * t + rng.uniform(0, 6.28)
            d = rng.uniform(.1, .45) / 1000 * SR * (1 + np.sin(ph)) + 4
            out = np.interp(np.arange(n) - d, np.arange(n), out).astype(np.float32) * (1 - depth * .5 * (1 + np.cos(ph))).astype(np.float32)
        return out, ev

    def pipes(self, rng, inst, notes, n):
        """A pipe organ: every key sounds the same stops, each a recorded or synthesized rank (16', 8', 5 1/3', 4', 2 2/3', 2',
        mixtures), some only above or below a break. The 8' is always drawn, but any other may be the loudest: the chord as a
        whole has to tell which keys are down. In a church."""
        out, ev = np.zeros(n, np.float32), []
        U = rng.uniform
        stops = [(0, U(-9, 0))]
        for shift, chance in ((-12, .45), (12, .75), (19, .35), (24, .55), (31, .35), (36, .35), (7, .1)):
            if rng.random() < chance: stops.append((shift, U(-16, 3 if shift in (-12, 12) else -3)))
        ranks = []
        for shift, db in stops:
            kind = rng.integers(4)                               # recorded, flute, principal, reed
            tones = {1: [1, .15, .12, .03], 2: [h ** -U(1., 1.8) for h in range(1, 11)], 3: [h ** -U(.2, .9) * math.exp(-h / 9) for h in range(1, 19)]}.get(int(kind))
            r = rng.random()
            span = (0, 200) if r < .6 or shift == 0 else ((U(50, 70), 200) if r < .85 else (0, U(55, 75)))
            ranks.append((shift, db, tones, span, rng.normal(0, 1.5), U(.01, .09)))
        for m, on, dur, g in notes:
            a = int(on * SR); k = min(int((dur + .1) * SR), n - a)
            if k < 1200: continue
            y = np.zeros(k, np.float32); t = np.arange(k) / SR
            for shift, db, tones, span, cents, slow in ranks:
                if not span[0] <= m < span[1]: continue
                p = m + shift + cents / 100
                while p > 115: p -= 12                           # mixtures break back
                if tones is None:
                    z = self.recorded(rng, inst, p, max(.05, k / SR - .1), None)
                    if z is None: continue
                    z = z[:k]
                else:
                    f0 = 440 * 2 ** ((p - 69) / 12); z = np.zeros(k, np.float32)
                    for h, w in enumerate(tones, 1):
                        if h * f0 < 10000: z += (w * np.sin(6.283185307 * h * f0 * t + U(0, 6.28))).astype(np.float32)
                    z /= np.sqrt(np.mean(z ** 2)) + 1e-9
                    at = min(k // 2, int(slow * SR)); z[:at] *= np.linspace(0, 1, at)
                y[:len(z)] += z * 10 ** ((db + g * .3) / 20)
            re = min(k // 2, int(U(.03, .1) * SR)); y[-re:] *= np.linspace(1, 0, re)
            y = y * .6
            out[a:a + k] += y
            ev.append((m, a, y))
        return (self.room(rng, out, 3.5) if rng.random() < .7 else out), ev

    # ---- a scene of several parts
    def scene(self, rng):
        T = self.SECONDS
        n = int(T * SR)
        U = rng.uniform
        pick = lambda xs: xs[int(rng.integers(len(xs)))]
        tune = float(U(-.35, .35)) if rng.random() < .3 else float(rng.normal(0, .06))
        gain = lambda s=3.5: float(rng.normal(0, s))
        poly = ['piano'] * 3 + ['guitar'] * 5 + ['epiano'] * 2 + ['organ'] * self.ORGANS + ['strings'] * 2 + ['harp', 'harpsichord', 'mallet', 'synth', 'brass', 'reed', 'voice']
        solo = ['guitar'] * 3 + ['reed'] * 2 + ['strings', 'flute', 'brass', 'synth', 'piano', 'epiano', 'voice', 'harp', 'mallet']
        parts = []

        def chords(fam, kinds, lo=36, hi=88):
            inst = pick(self.fam[fam])
            r = self.midis[inst]
            lo, hi = max(lo, r.min() - 2), min(hi, r.max() + 2)
            t, notes = float(U(-.5, .5)), []
            pace = math.exp(U(math.log(.3), math.log(3.0)))
            while t < T - .15:
                d = pace * float(pick([.5, 1, 1, 1, 2]))
                ch = guitar_chord(rng) if fam == 'guitar' and rng.random() < .6 else voicing(rng, pick(kinds), lo, hi)
                if fam == 'guitar':
                    gap = float(pick([0, U(.003, .035), U(.003, .035), U(.08, .3)]))
                    if rng.random() < .3: ch = ch[::-1]
                else:
                    gap = float(pick([0, 0, 0, U(.01, .1), U(.1, .4)]))
                ring = d * float(pick([.5, 1, 1, 1, 1.3]))
                for i, m in enumerate(ch):
                    on = t + i * gap + float(U(0, .015))
                    if rng.random() > .04:
                        notes.append((m + tune, max(0., on), max(.1, ring - i * gap + (on if on < 0 else 0)), gain()))
                t += max(d, .15)
            return inst, notes

        def melody(fam, lo, hi, fastest=.09):
            inst = pick(self.fam[fam])
            r = self.midis[inst]
            return inst, [(m + tune, t, d, gain(2)) for m, t, d in line(rng, max(lo, r.min() - 2), min(hi, r.max() + 2), float(U(0, .4)), T, fastest)]

        kinds = list(CHORDS)
        r = rng.random()
        sung = []
        if r < .50:
            parts.append((*chords(pick(poly), kinds), 0.))
            if rng.random() < .15:
                parts.append((*chords(pick(poly), kinds), float(U(-10, 0))))
        elif r < .62:
            parts.append((*melody(pick(solo + ['bass'] * 3), 28, 92), 0.))
        elif r < .82:                                        # a band
            parts.append((*chords(pick(poly), ['triad', 'seventh', 'extended', 'octaves']), 0.))
            if rng.random() < .8: parts.append((*melody('bass', 26, 52, .15), float(U(-4, 6))))
            if rng.random() < .5: parts.append((*melody(pick(solo), 52, 92), float(U(-6, 6))))
            if rng.random() < .3: sung = [1]
        elif r < .87:                                        # several single-line instruments
            for _ in range(int(rng.integers(2, 5))):
                parts.append((*melody(pick(solo), 36, 90, .2), float(U(-6, 0))))
        else:
            sung = [1] * int(rng.choice([1, 2, 3, 3, 4]))
        note = np.zeros((int(n / HOP) + 4, 88), np.float32)
        onset, weight = np.zeros_like(note), np.ones_like(note)
        mix, events = np.zeros(n, np.float32), []
        for inst, notes, level in parts:
            how = rng.random() if self.by[inst][0]['family'] == 'organ' else 1.
            y, ev = self.pipes(rng, inst, notes, n) if how < .55 else self.drawbars(rng, notes, n) if how < .8 else self.part(rng, inst, notes, n)
            mix += self.effects(rng, y, self.by[inst][0]['family']) * 10 ** (level / 20)
            events += [(m, a, e, 10 ** (level / 20)) for m, a, e in ev]
        if sung:
            # singers share a rhythm, each on a voice of the same chords, or go their own way
            together = rng.random() < .75
            rhythm = line(rng, 50, 74, float(U(0, .3)), T, .18, .9)
            chord = [voicing(rng, pick(['triad', 'seventh', 'cluster', 'extended']), 46, 76) for _ in rhythm]
            for v in range(len(sung)):
                ns = [(c[min(v, len(c) - 1)] + (0 if v < len(c) else 12) + tune + float(rng.normal(0, .08)), t + float(rng.uniform(0, .03)), d, gain(2))
                      for (m, t, d), c in zip(rhythm, chord)] if together and len(sung) > 1 else \
                     [(m + tune, t, d, gain(2)) for m, t, d in line(rng, 45, 79, float(U(0, .4)), T, .15, 1.0)]
                y, ev = self.singer(rng, ns, n)
                lv = 10 ** (U(-6, 3) / 20)
                mix += self.effects(rng, y, 'voice') * lv
                events += [(m, a, e, lv) for m, a, e in ev]
        for m, a, e, lv in events:
            k = int(round(m - tune * 0)) - 21
            if not 0 <= k < 88:
                continue
            fr = np.arange(int(math.ceil(a / HOP)), min(len(note), (a + len(e)) // HOP))
            if len(fr) < 2:
                continue
            c = np.concatenate([[0.], np.cumsum(e.astype(np.float64) ** 2)])
            lo = np.clip(fr * HOP - a - HOP, 0, len(e)); hi = np.clip(fr * HOP - a + HOP, 0, len(e))
            p = 10 * np.log10((c[hi] - c[lo]) / np.maximum(hi - lo, 1) + 1e-12) + 20 * math.log10(lv)
            pk = p.max()
            on = np.flatnonzero(p > pk - 36)
            if not len(on):
                continue
            end = on[-1] + 1
            note[fr[:end], k] = 1
            unsure = p[:end] < pk - 26
            weight[fr[:end][unsure], k] = np.minimum(weight[fr[:end][unsure], k], .3)
            weight[fr[end:], k] = np.where(note[fr[end:], k] > 0, weight[fr[end:], k], .2)
            f0 = int(round(a / HOP))
            onset[max(0, f0):f0 + 2, k] = 1
        if rng.random() < .25:                               # drums and other unpitched sound
            for _ in range(int(rng.integers(3, 20))):
                a, k = int(rng.integers(n - 3000)), int(rng.integers(800, 9000))
                k = min(k, n - a)
                b = rng.standard_normal(k) * np.exp(-np.arange(k) / (k * U(.05, .3)))
                b = lfilter(*pick([([1, -.95], [1]), ([.1], [1, -.9]), ([1], [1])]), b)
                if rng.random() < .3:
                    s = np.arange(k) / SR
                    b = np.sin(6.283 * np.cumsum(50 + 150 * np.exp(-s * 40)) / SR) * np.exp(-s * 12)
                mix[a:a + k] += (b / (np.abs(b).max() + 1e-9) * U(.3, 3)).astype(np.float32)
        if rng.random() < .3:
            mix = self.room(rng, mix)
        mix += rng.standard_normal(n).astype(np.float32) * 10 ** (U(-75, -38) / 20)
        mix *= 10 ** (U(-30, 0) / 20) / (np.abs(mix).max() + 1e-9)
        return mix, note, onset, weight

    def room(self, rng, x, longest=1.8):
        k = int(rng.uniform(.1, longest) * SR)
        ir = rng.standard_normal(k) * np.exp(-np.arange(k) / k * 6.9)
        ir = lfilter([1 - .5], [1, -.5], ir) if rng.random() < .6 else ir
        ir *= rng.uniform(.03, .45) / np.sqrt(np.sum(ir ** 2))
        ir[0] += 1
        return fftconvolve(x, ir)[:len(x)].astype(np.float32)

    def effects(self, rng, x, family):
        r = rng.random()
        if (family == 'guitar' and r < .45) or (family in ('bass', 'organ', 'epiano') and r < .2) or r < .03:
            d = 10 ** (rng.uniform(-6, 36) / 20) / (np.abs(x).max() + 1e-9)
            y = np.tanh(d * x + rng.uniform(0, .3))
            y = lfilter([1, -1], [1, -.995], y)
            c = math.exp(-6.283 * rng.uniform(2500, 7000) / SR)      # the speaker
            y = lfilter([1 - c], [1, -c], lfilter([1 - c], [1, -c], y))
            x = (y * np.sqrt(np.mean(x ** 2) + 1e-12) / np.sqrt(np.mean(y ** 2) + 1e-12)).astype(np.float32)
        for _ in range(int(rng.integers(0, 3))):                  # EQ
            f, q, g = math.exp(rng.uniform(math.log(80), math.log(7000))), rng.uniform(.4, 2), rng.uniform(-10, 10)
            A, w = 10 ** (g / 40), 6.283 * f / SR
            al = math.sin(w) / 2 / q
            x = lfilter([1 + al * A, -2 * math.cos(w), 1 - al * A], [1 + al / A, -2 * math.cos(w), 1 - al / A], x).astype(np.float32)
        if rng.random() < .15:                                    # chorus
            t = np.arange(len(x))
            d = (rng.uniform(8, 20) + rng.uniform(.5, 3) * np.sin(6.283 * rng.uniform(.2, 1.5) * t / SR)) * SR / 1000
            x = x + rng.uniform(.3, 1) * np.interp(t - d, t, x).astype(np.float32)
        if rng.random() < .3:
            x = self.room(rng, x)
        return x


# ------------------------------------------------------------------ the network
class LogSpectrum(nn.Module):
    """Magnitudes at 3 bins per semitone from A0, 309 bins, at one constant-Q resolution (window capped)."""
    BINS = 309

    def __init__(self, q, longest):
        super().__init__()
        f = 27.5 * 2 ** ((np.arange(self.BINS) - 1) / 36)
        size = np.minimum(np.round(q * SR / f / 2).astype(int) * 2, longest)
        self.groups = []
        a = 0
        while a < self.BINS:                                      # neighbours of similar length share a convolution
            b = a
            while b < self.BINS and size[b] > size[a] * .55:
                b += 1
            L = int(size[a])
            k = np.zeros((2 * (b - a), 1, L), np.float32)
            for i in range(a, b):
                w = np.hanning(size[i] + 1)[:size[i]]
                t = np.arange(size[i]) - size[i] // 2
                o = (L - size[i]) // 2
                w = w / w.sum()
                k[2 * (i - a), 0, o:o + size[i]] = w * np.cos(2 * np.pi * f[i] / SR * t)
                k[2 * (i - a) + 1, 0, o:o + size[i]] = w * np.sin(2 * np.pi * f[i] / SR * t)
            self.register_buffer(f'k{len(self.groups)}', torch.from_numpy(k))
            self.groups.append((b - a, L))
            a = b

    def forward(self, x):                                         # [B, 1, WIN] -> [B, FRAMES, BINS] power
        out = []
        for i, (n, L) in enumerate(self.groups):
            y = F.conv1d(F.pad(x, (L // 2, L // 2)), getattr(self, f'k{i}'), stride=HOP)[:, :, :FRAMES]
            y = y.reshape(-1, n, 2, FRAMES)
            out.append((y * y).sum(2))
        return torch.cat(out, 1).transpose(1, 2)


class Block(nn.Module):
    """Local detail in pitch and (dilated) time."""
    def __init__(self, c, dil):
        super().__init__()
        self.a, self.n, self.b = nn.Conv2d(c, c, 3, padding=(dil, 1), dilation=(dil, 1)), nn.BatchNorm2d(c), nn.Conv2d(c, c, 3, padding=1)

    def forward(self, x):
        return x + self.b(F.relu(self.n(self.a(x))))


class Across(nn.Module):
    """Every pitch hears every other pitch: chords, overtones and undertones of notes elsewhere on the keyboard."""
    def __init__(self, c):
        super().__init__()
        self.n, self.w, self.a = nn.BatchNorm2d(c), nn.Linear(88, 88), nn.Conv2d(c, c, 1)

    def forward(self, x):
        return x + self.a(F.relu(self.w(self.n(x).contiguous()).contiguous()))


class NoteNet(nn.Module):
    FINE = [-12, 0, 12, 19.02, 24, 27.86, 31.02, 33.69, 36, 38.04, 39.86, 43.02]
    FAST = [0, 12, 19.02, 24, 31.02, 36]

    def __init__(self, c=64):
        super().__init__()
        self.fine, self.fast = LogSpectrum(50, 8192), LogSpectrum(17, 2048)
        n = 3 * (len(self.FINE) + len(self.FAST))
        self.inp = nn.Sequential(nn.BatchNorm2d(n), nn.Conv2d(n, c, 3, padding=1), nn.ReLU(), nn.BatchNorm2d(c), nn.Conv2d(c, c, 3, padding=1))
        self.pitch = nn.Parameter(torch.zeros(1, c, 1, 88))
        self.down = nn.Conv2d(c, c, (4, 3), stride=(2, 1), padding=(1, 1))      # 172 -> 86 frames (23 ms)
        body = []
        for d in (1, 2, 4, 8, 1, 2, 4, 8):
            body.append(Block(c, d))
            if d in (2, 8): body.append(Across(c))
        self.body = nn.Sequential(*body)
        self.up = nn.Sequential(nn.BatchNorm2d(2 * c), nn.Conv2d(2 * c, 40, 3, padding=1), nn.ReLU(), nn.BatchNorm2d(40), nn.Conv2d(40, 2, (3, 1), padding=(1, 0)))

    def stack(self, P, shifts, top):
        d = 10 * torch.log10(P + 1e-10)
        d = torch.clamp((d - top + 80) / 80, min=0)
        chans = []
        for s in shifts:
            k = int(round(3 * s))
            y = d[:, :, max(k, 0):max(k, 0) + 264 + min(k, 0)] if k <= 45 else d[:, :, k:]
            y = F.pad(y, (max(-k, 0), 264 - max(-k, 0) - y.shape[2]))
            chans.append(y.reshape(-1, FRAMES, 88, 3).permute(0, 3, 1, 2).contiguous())      # the semitone's three bins as channels
        return torch.cat(chans, 1)

    def forward(self, x):
        return self.notes(self.spectra(x))

    def spectra(self, x):                                         # [B, WIN, 1]
        x = x.transpose(1, 2)
        a, b = self.fine(x), self.fast(x)
        top = torch.clamp(10 * torch.log10(torch.amax(a, (1, 2), keepdim=True) + 1e-10), min=-60)
        return torch.cat([self.stack(a, self.FINE, top), self.stack(b, self.FAST, top)], 1)

    def notes(self, h):
        h = F.relu(self.inp(h) + self.pitch)
        g = self.body(self.down(h))
        h = self.up(torch.cat([h, torch.stack([g, g], 3).reshape(-1, g.shape[1], FRAMES, 88)], 1))
        return h[:, 0], h[:, 1]


class Exported(nn.Module):
    def __init__(self, net):
        super().__init__()
        self.net = net

    def forward(self, audio):
        n, o = self.net(audio)
        return torch.sigmoid(n), torch.sigmoid(o)


def init_from(net, path, windows):
    """Go on from an exported model. The export folded each block's normalisation into its convolution: it is taken apart again
    with the statistics of `windows`, so that the network starts out as the model it came from."""
    import onnx
    from onnx import numpy_helper
    w = [(i.name, torch.from_numpy(numpy_helper.to_array(i).copy())) for i in onnx.load(path).graph.initializer]
    state = net.state_dict()
    for k, v in w:
        if k.startswith('net.') and k[4:] in state: state[k[4:]] = v
    folded = [v for k, v in w if 'Conv_' in k]; across = [v for k, v in w if 'MatMul_' in k]
    blocks = [(i, m) for i, m in enumerate(net.body) if isinstance(m, Block)]; pitches = [i for i, m in enumerate(net.body) if isinstance(m, Across)]
    assert len(folded) == 2 * len(blocks) and len(across) == len(pitches)
    for j, (i, _) in enumerate(blocks):
        state[f'body.{i}.a.weight'], state[f'body.{i}.a.bias'] = folded[2 * j], folded[2 * j + 1]
        state[f'body.{i}.n.weight'], state[f'body.{i}.n.bias'] = torch.ones(64), torch.zeros(64)
        state[f'body.{i}.n.running_mean'], state[f'body.{i}.n.running_var'] = torch.zeros(64), torch.ones(64) - 1e-5
    for i, v in zip(pitches, across): state[f'body.{i}.w.weight'] = v.T.contiguous()
    net.load_state_dict(state); net.eval()
    seen = {}
    hooks = [m.a.register_forward_hook(lambda _, __, y, i=i: seen.setdefault(i, []).append((y.mean((0, 2, 3)), (y * y).mean((0, 2, 3))))) for i, m in blocks]
    with torch.no_grad():
        was = torch.sigmoid(net(windows[0][:, :, None])[0])
        for x in windows[1:]: net(x[:, :, None])
    for h in hooks: h.remove()
    with torch.no_grad():
        for i, m in blocks:
            mean = torch.stack([a for a, _ in seen[i]]).mean(0); var = (torch.stack([b for _, b in seen[i]]).mean(0) - mean ** 2).clamp(min=1e-4)
            m.n.running_mean.copy_(mean); m.n.running_var.copy_(var); m.n.weight.copy_((var + m.n.eps).sqrt()); m.n.bias.copy_(mean)
        print('starting from', path, 'differs by', float((torch.sigmoid(net(windows[0][:, :, None])[0]) - was).abs().max()), flush=True)


def f1(p, y, w, th):
    q = p > th
    ok = w > .9
    tp = float((q & (y > .5) & ok).sum()); return 2 * tp / max(1., float((q & ok).sum() + ((y > .5) & ok).sum()))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('lib'); ap.add_argument('out')
    ap.add_argument('--minutes', type=float, default=60)
    ap.add_argument('--batch', type=int, default=32)
    ap.add_argument('--workers', type=int, default=10)
    ap.add_argument('--lr', type=float, default=2e-3)
    ap.add_argument('--resume', action='store_true')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--export')
    ap.add_argument('--init', help='go on from this exported model')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    net = NoteNet()
    ck = f'{a.out}/notenet.pt'
    if a.export:
        net.load_state_dict(torch.load(ck, map_location='cpu')['ema'])
        net.eval()
        x = torch.randn(1, WIN, 1) * .1
        torch.onnx.export(Exported(net).eval(), x, a.export, input_names=['audio'], output_names=['note', 'onset'], opset_version=17,
                          dynamic_axes=dict(audio={0: 'n'}, note={0: 'n'}, onset={0: 'n'}), dynamo=False)
        import onnxruntime as ort
        y = ort.InferenceSession(a.export).run(None, {'audio': x.numpy()})
        with torch.no_grad():
            z = Exported(net)(x)
        print('exported', os.path.getsize(a.export) // 1024, 'kB, differs by', float(np.abs(y[0] - z[0].numpy()).max()))
        return
    pack(a.lib)
    dev = 'mps' if torch.backends.mps.is_available() else 'cuda' if torch.cuda.is_available() else 'cpu'
    if a.init:
        first = iter(torch.utils.data.DataLoader(Material(a.lib, 555), batch_size=16, num_workers=0))
        init_from(net, a.init, [next(first)[0] for _ in range(6)])
    net.to(dev)
    print('weights', sum(p.numel() for p in net.parameters()), 'on', dev, flush=True)
    ema = {k: v.detach().clone() for k, v in net.state_dict().items()}
    step0, spent = 0, 0.
    opt = torch.optim.AdamW(net.parameters(), lr=a.lr, weight_decay=.01, betas=(.9, .98))
    if a.resume and os.path.exists(ck):
        c = torch.load(ck, map_location=dev)
        net.load_state_dict(c['net']); ema = c['ema']; opt.load_state_dict(c['opt']); step0 = c['step']
    make = lambda seed, workers: torch.utils.data.DataLoader(Material(a.lib, seed), batch_size=a.batch, num_workers=workers,
                                                             prefetch_factor=4 if workers else None, persistent_workers=bool(workers))
    test = Material(a.lib, 987654); test.setup()
    it, held = iter(torch.utils.data.DataLoader(Material(a.lib, 987654), batch_size=a.batch)), []
    for _ in range(8): held.append(next(it))
    data = iter(make(a.seed * 1000 + step0, a.workers))
    start, step, run, waits, bad = time.time(), step0, [], 0., 0
    while True:
        frac = (time.time() - start) / (a.minutes * 60)
        if frac >= 1: break
        w0 = time.time(); x, y, o, w = [b.to(dev) for b in next(data)]; waits += time.time() - w0
        lr = a.lr * min(1, (step - step0 + 1) / 500) * (.02 + .98 * .5 * (1 + math.cos(math.pi * frac)))
        for g in opt.param_groups: g['lr'] = lr
        net.train()
        with torch.no_grad():
            h = net.spectra(x[:, :, None]).contiguous(memory_format=torch.contiguous_format)
        n, s = net.notes(h)                    # (half precision overflowed to NaN on MPS)
        ln = F.binary_cross_entropy_with_logits(n, y, reduction='none', pos_weight=torch.tensor(1.3, device=dev))
        lo = F.binary_cross_entropy_with_logits(s, o, reduction='none', pos_weight=torch.tensor(4., device=dev))
        loss = (ln * w).mean() * 10 + lo.mean() * 10
        opt.zero_grad(); loss.backward()
        norm = float(torch.nn.utils.clip_grad_norm_(net.parameters(), 1.))
        step += 1
        if not math.isfinite(norm):
            bad += 1
            if bad > 20: raise SystemExit(f'step {step}: the gradient is not finite, 20 times')
            continue
        opt.step()
        if step % 5 == 0:
            d = min(.998, (1 + step) / (20 + step)) ** 5
            with torch.no_grad():
                for k, v in net.state_dict().items():
                    if v.dtype.is_floating_point: ema[k].mul_(d).add_(v, alpha=1 - d)
                    else: ema[k].copy_(v)
        if step % 25 == 0: run.append(float(loss))
        if step % 1000 == 0 or step in (step0 + 200, step0 + 500):
            keep = {k: v.detach().clone() for k, v in net.state_dict().items()}
            net.load_state_dict(ema); net.eval()
            sc = []
            with torch.no_grad():
                for bx, by, bo, bw in held:
                    pn, po = net(bx.to(dev)[:, :, None]); pn, po = torch.sigmoid(pn).cpu(), torch.sigmoid(po).cpu()
                    sc.append([f1(pn, by, bw, t) for t in (.4, .5, .6)] + [f1(po, bo, torch.ones_like(bw), .5)])
            net.load_state_dict(keep)
            torch.save(dict(net=net.state_dict(), ema=ema, opt=opt.state_dict(), step=step), ck)
            m = (time.time() - start) / 60
            print(f'step {step} {m:.0f} min loss {np.mean(run[-20:]):.4f} frame F1 at .4/.5/.6 {np.round(np.mean(sc, 0)[:3], 4)} onset {np.mean(sc, 0)[3]:.4f}'
                  f'  {(step - step0) * a.batch / (time.time() - start):.0f} windows/s, waiting {waits / (time.time() - start):.0%}', flush=True)
    torch.save(dict(net=net.state_dict(), ema=ema, opt=opt.state_dict(), step=step), ck)
    print('done', step)
    os._exit(0)


if __name__ == '__main__':
    main()
