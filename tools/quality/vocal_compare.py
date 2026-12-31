#!/usr/bin/env python3
"""A moved voice against the recording it was made from, by measures that hold still when the move is perfect.

    vocal_compare.py --prove                     made-up voices: every measure on a perfect move, and on known faults
    vocal_compare.py source.wav moved.wav <st>   one pair
    import vocal_compare; vocal_compare.compare(source, moved, rate, semitones) -> dict

A measure is used only if a perfect move leaves it near zero and a known fault does not (--prove fails otherwise).
  outline   the shape the mouth and throat give the sound, read along the harmonics' peaks, dB: over the take. (outline_now, moment to moment, is report only: breath
            alone moves it as much as a fault does)
  breath    the level of what lies between the harmonics, change in dB per band (400, 1200, 3000, 8000, 12000 Hz edges); breath_off: the size of it.
            The two files must be at the same gain (what was not moved is as loud in both)
  step ...  measures of vocal_quality.py that drift with pitch by themselves: the change less what a perfect move does (EXPECTED)
"""
import os, sys
import numpy as np
from scipy.signal import resample_poly
from scipy.ndimage import map_coordinates
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vocal_quality as v

CYCLES, PER = 8, 512                       # a frame: 8 cycles of the voice, 512 samples each
BANDS = [(400, 1200), (1200, 3000), (3000, 8000), (8000, 12000)]
GRID = np.geomspace(200, 8000, 31)         # bands of a sixth of an octave, for the outline over the take
STILL = ["tremor", "rough", "rough_high", "breath_pulse", "vib_regular"]           # as they are
DRIFT = ["pulse", "like_low", "like_mid", "like_high", "flux", "formants"]          # less EXPECTED
MOVES = (-7, -3, 0, 3, 7)
EXPECTED = dict(pulse=(0.044, 0.011, 0, -0.026, -0.088), like_low=(-2.12, -0.85, 0, 0.80, 1.27), like_mid=(-1.58, -0.60, 0, 0.43, 1.28), like_high=(-1.11, -0.34, 0, 0.52, 1.16),
                flux=(-0.24, -0.14, 0, 0.08, 0.27), formants=(-0.03, -0.02, 0, 0.05, 0.13))          # from --prove --learn


def cycles(x, rate):
    """the voice played at one steady pitch (its own movement taken out), cut into frames of whole cycles"""
    assert rate == 44100
    lag, vo, _, _ = v.pitch(resample_poly(x, 160, 441)); n = len(lag); at = np.arange(n) * 441 + 1411   # the middle of each reading, samples
    out = []; edge = np.flatnonzero(np.diff(np.r_[0, vo.astype(int), 0]))
    for a, b in zip(edge[::2], edge[1::2]):
        if b - a < 15: continue
        f = 16000 / lag[a:b]; f = np.where(abs(f / np.median(f) - 1) < .5, f, np.median(f)); t = np.arange(at[a], at[b - 1])
        ph = np.cumsum(np.interp(t, at[a:b], f)) / rate; k = np.arange(0, int(ph[-1] - CYCLES), 3)
        if len(k) < 2: continue
        q = np.interp((k[:, None] + np.arange(CYCLES * PER) / PER).ravel(), ph, t); y = map_coordinates(x, [q], order=3).reshape(len(k), -1)
        out.append((np.interp(k + CYCLES / 2, ph, t), np.interp(np.interp(k + CYCLES / 2, ph, t), at[a:b], f), y))
    if not out: return None
    return [np.concatenate(z) for z in zip(*out)]


def look(x, rate):
    """per frame: time, pitch, each harmonic's level (dB), and harmonics and breath per band (power)"""
    c = cycles(np.asarray(x, float), rate)
    if c is None: return None
    t, f, y = c; W = np.hanning(CYCLES * PER + 1)[:-1]; P = abs(np.fft.rfft(y * W)) ** 2; H = int(15000 / f.min()); H = min(H, PER // 2 - 1)
    h = np.arange(1, H + 1); peak = P[:, CYCLES * h - 1] + P[:, CYCLES * h] + P[:, CYCLES * h + 1]; mid = P[:, CYCLES * h + 4 - 1] + P[:, CYCLES * h + 4] + P[:, CYCLES * h + 4 + 1]
    hz = f[:, None] * h; o = 10 * np.log10(peak + 1e-14)
    per = lambda q, off: np.stack([np.where((hz + off * f[:, None] >= a) & (hz + off * f[:, None] < b), q, 0).sum(1) / np.maximum(1, ((hz + off * f[:, None] >= a) & (hz + off * f[:, None] < b)).sum(1)) * (b - a) / f for a, b in BANDS], 1)
    noise = np.stack([np.where((hz + .5 * f[:, None] >= a) & (hz + .5 * f[:, None] < b), mid, 0).sum(1) / np.maximum(1, ((hz + .5 * f[:, None] >= a) & (hz + .5 * f[:, None] < b)).sum(1)) / f for a, b in BANDS], 1)
    return dict(t=t, f=f, o=o, voice=peak.sum(1), noise=noise)


def expected(k, st):
    e = EXPECTED.get(k); return float(np.interp(st, MOVES, e)) if e else 0.0


def compare(src, out, rate, st, full=True):
    r = {}; A, B = look(src, rate), look(out, rate)
    if A is None or B is None: return r
    j = np.clip(np.searchsorted(B["t"], A["t"]), 1, len(B["t"]) - 1); j -= abs(B["t"][j - 1] - A["t"]) < abs(B["t"][j] - A["t"])
    ok = (abs(B["t"][j] - A["t"]) < .02 * rate) & (abs(12 * np.log2(B["f"][j] / A["f"]) - st) < 1)
    if ok.sum() < 10: return r
    w = A["voice"][ok]; loud = w > .01 * np.percentile(w, 95); fa, fb, a, b = A["f"][ok][loud], B["f"][j][ok][loud], A["o"][ok][loud], B["o"][j][ok][loud]
    # the outline is read where the voice with fewer harmonics has one; the other, with more, is filled in between
    (few, ff, many, fm) = (b, fb, a, fa) if st >= 0 else (a, fa, b, fb); n = few.shape[1]; hz = ff[:, None] * np.arange(1, n + 1); at = hz / fm[:, None] - 1
    fill = map_coordinates(many, [np.repeat(np.arange(len(many)), n).reshape(-1, n), at], order=3, mode="nearest"); src_ = fill if st >= 0 else few
    use = (hz >= 200) & (hz < 8000) & (at < many.shape[1] - 1); use &= src_ > np.where(use, src_, -999).max(1, keepdims=True) - 40
    d = np.where(use, (few - fill) if st >= 0 else (fill - few), np.nan); d -= np.nanmean(d, 1, keepdims=True); r["outline_now"] = float(np.median(np.sqrt(np.nanmean(d ** 2, 1))))
    long_ = [np.nanmean(d[m]) for m in ((hz >= lo) & (hz < hi) & use for lo, hi in zip(GRID, GRID[1:])) if m.sum() > .1 * len(d)]; r["outline"] = float(np.std(long_))
    na, nb = A["noise"][ok][loud], B["noise"][j][ok][loud]
    x = 10 * np.log10((np.median(nb, 0) + 1e-15) / (np.median(na, 0) + 1e-15)) - np.array([expected("breath%d" % i, st) for i in range(len(BANDS))])
    for i in range(len(BANDS)): r["breath%d" % i] = float(x[i])
    r["breath_off"] = float(np.sqrt(np.mean(x ** 2)))
    if full:
        p, q = v.measure(src, rate), v.measure(out, rate)
        for k in STILL: r[k] = q[k] - p[k]
        for k in DRIFT: r[k] = q[k] - p[k] - expected(k, st)
    return r


# ---------------------------------------------------------------- made-up voices whose perfect move is known
VOWELS = (((600, 120, 0), (1100, 140, -4), (2600, 220, -12), (3400, 300, -16), (4500, 400, -22)), ((400, 90, 0), (1900, 160, -8), (2500, 200, -12), (3500, 300, -18), (4600, 400, -24)),
          ((320, 80, 0), (900, 110, -7), (2400, 200, -22), (3300, 280, -26), (4300, 400, -30)))


def voice(ratio, base, vowel, breath, seed, bell=0, at=1000, stretch=1, airy=0, order=0, rate=44100, secs=4):
    T = secs * rate; g = np.random.default_rng(seed); t = np.arange(T) / rate; slow = np.interp(t * 25, np.arange(secs * 25 + 9), np.random.default_rng(7).standard_normal(secs * 25 + 9))
    def env(f): return sum(10 ** (d / 20) / np.sqrt(1 + ((f - c * stretch) / w) ** 2) for c, w, d in VOWELS[vowel]) * 10 ** (bell / 20 * np.exp(-.5 * (np.log2(np.maximum(f, 1) / at) / .25) ** 2))
    f = base * ratio * 2 ** ((25 * np.sin(2 * np.pi * 5.2 * t) + 60 * np.sin(2 * np.pi * .4 * t) + 7 * slow) / 1200); ph = 2 * np.pi * np.cumsum(f) / rate; y = 0; tw = np.random.default_rng(3).uniform(-1, 1, 400) * order
    for k in range(1, int(15000 / f.max())): y = y + env(k * f) * np.cos(k * ph + .3 * np.log(k * f / 500) ** 2 + tw[k]) / np.sqrt(k)
    q = np.fft.rfftfreq(T, 1 / rate); n = np.fft.irfft(np.fft.rfft(g.standard_normal(T)) * env(q) * np.minimum(4, q / 1500 + .3), T)
    return .1 * y + breath * 10 ** (airy / 20) * n * (1 + .7 * np.cos(ph))


BANK = [(b, w, a) for b, w in ((110, 0), (150, 1), (200, 2), (260, 0), (330, 1)) for a in (.01, .03)]
FAULTS = [("2 dB more at 1 kHz", dict(bell=2), "outline"), ("2 dB less at 3 kHz", dict(bell=-2, at=3000), "outline"), ("vowels 5 % higher", dict(stretch=1.05), "outline"),
          ("breath 2 dB lower", dict(airy=-2), "breath_off"), ("breath 2 dB higher", dict(airy=2), "breath_off"), ("harmonics out of step", dict(order=1.5), "pulse")]


def prove(args):
    from multiprocessing import Pool
    global EXPECTED
    learn = "--learn" in args
    if learn: EXPECTED = {}
    jobs = [(b, st, kw) for st in MOVES for kw in [{}] + [f[1] for f in FAULTS] for b in range(len(BANK))]
    with Pool() as p: R = p.map(_one, jobs)
    val = lambda st, kw, k: np.array([r.get(k, np.nan) for (b, s, q), r in zip(jobs, R) if s == st and q == kw])
    keys = ["outline", "outline_now", "breath_off"] + ["breath%d" % i for i in range(len(BANDS))] + STILL + DRIFT
    print("a perfect move: the median reading (what 9 in 10 stay under, in size)")
    for k in keys: print("%-13s" % k, *("%+7.2f (%5.2f)" % (np.nanmedian(val(s, {}, k)), np.nanpercentile(abs(val(s, {}, k)), 90)) for s in MOVES))
    if learn: print("EXPECTED = dict(" + ", ".join("%s=(%s)" % (k, ", ".join("%.3f" % np.nanmedian(val(s, {}, k)) for s in MOVES)) for k in DRIFT) + ")"); return 0
    bad = 0
    print("known faults: how often the faulty voice reads worse than the perfect move of the same voice")
    for name, kw, k in FAULTS:
        w = [np.mean(abs(val(s, kw, k)) > abs(val(s, {}, k))) for s in MOVES if s]; m = [np.nanmedian(abs(val(s, kw, k))) / max(1e-6, np.nanmedian(abs(val(s, {}, k)))) for s in MOVES if s]; good = min(w) >= .8 and np.mean(w) >= .9; bad += not good
        print("%-4s %-24s %-11s" % ("ok" if good else "FAIL", name, k), *("%4.0f%% x%.1f" % (100 * a, b) for a, b in zip(w, m)))
    return int(bad > 0)


def _one(j): b, st, kw = j; f, w, a = BANK[b]; return compare(voice(1, f, w, a, 1), voice(2 ** (st / 12), f, w, a, 2, **kw), 44100, st)


if __name__ == "__main__":
    if "--prove" in sys.argv: sys.exit(prove(sys.argv))
    import soundfile as sf
    x, y = [sf.read(p, always_2d=True) for p in sys.argv[1:3]]
    for k, q in compare(x[0].mean(1), y[0].mean(1), x[1], float(sys.argv[3])).items(): print("%-13s %+.2f" % (k, q))
