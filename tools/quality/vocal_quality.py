#!/usr/bin/env python3
"""What a voice recording sounds like, in numbers, without needing the right answer: measured on the sung (voiced) frames.

    vocal_quality.py a.wav b.wav ...          a table, one line a file
    vocal_quality.py --selftest a.wav ...     puts known faults into each recording and checks that the right numbers move
    import vocal_quality; vocal_quality.measure(x, rate) -> dict

Everything is read at 16 kHz, so files of any rate compare; `air` (8 to 16 kHz) only where the file has it.
"""
import sys
import numpy as np
from scipy.signal import butter, sosfiltfilt, resample_poly, lfilter
from math import gcd

FS, N, HOP = 16000, 1024, 160
WIN = np.hanning(N)
KEYS = ["tremor", "vib_regular", "glide", "like_low", "like_mid", "like_high", "pulse", "breath_pulse", "rough", "rough_high",
        "flux", "formants", "tilt", "presence", "hiss", "rise", "gaps", "air"]
MEANING = dict(tremor="small pitch movement inside notes, cents", vib_regular="vibrato: share in one single rate, 0 to 1",
    glide="pitch speed, cents per 10 ms (90th percentile)", like_low="cycles alike, under 1 kHz, dB", like_mid="cycles alike, 1 to 3 kHz, dB",
    like_high="cycles alike, 3 to 7.5 kHz, dB", pulse="harmonics in step: sound gathered at one place in each cycle, 0 to 1", breath_pulse="breath swells with each cycle, 0 to 1",
    rough="level flutter 20 to 70 Hz, dB", rough_high="the same, 2 to 7.5 kHz, dB", flux="tone change per 10 ms, dB", formants="vowel peaks: spread of the smooth spectrum, dB",
    tilt="2 to 4 kHz against 0.2 to 1 kHz, dB", presence="4 to 7.5 kHz against 0.2 to 1 kHz, dB", hiss="consonants: 4 to 7.5 kHz, loudest 5 % against the voice, dB",
    rise="fastest level rises, dB per 10 ms", gaps="quietest 10 % against the voice, dB", air="8 to 16 kHz against 0.2 to 1 kHz, dB")


def _frames(x):
    n = 1 + max(0, (len(x) - N) // HOP)
    return x[np.arange(N)[None] + HOP * np.arange(n)[:, None]]


def _ac(f):
    """normalised autocorrelation of windowed frames, the window's own taken out"""
    r = np.fft.irfft(np.abs(np.fft.rfft(f * WIN, 2 * N)) ** 2)[:, :N]
    w = np.fft.irfft(np.abs(np.fft.rfft(WIN, 2 * N)) ** 2)[:N]
    return r / (r[:, :1] + 1e-12) * (w[0] / np.maximum(w, w[0] * 0.05))


def _at(r, lag):
    i = np.clip(lag.astype(int), 1, r.shape[1] - 3); k = np.arange(len(r))
    a, b, c = r[k, i - 0], r[k, i + 1], r[k, i + 2]
    # the highest of the parabola through the points nearest the lag
    best = np.maximum(np.maximum(a, b), r[k, i - 1])
    y0, y1, y2 = r[k, i - 1], a, b
    d = y0 - 2 * y1 + y2; p = np.where(np.abs(d) > 1e-9, 0.5 * (y0 - y2) / np.where(np.abs(d) > 1e-9, d, 1), 0)
    v = y1 - 0.25 * (y0 - y2) * np.clip(p, -1, 1)
    return np.maximum(best, np.where(d < 0, v, best))


def pitch(x, lo=65, hi=1000):
    f = _frames(x); r = _ac(f); a, b = int(FS / hi), int(FS / lo)
    s = r[:, a:b]; top = s.max(1)
    peak = (s[:, 1:-1] >= s[:, :-2]) & (s[:, 1:-1] > s[:, 2:]) & (s[:, 1:-1] > 0.9 * top[:, None])
    i = np.where(peak.any(1), peak.argmax(1) + 1, s.argmax(1)); k = np.arange(len(s)); i = np.clip(i, 1, s.shape[1] - 2)
    y0, y1, y2 = s[k, i - 1], s[k, i], s[k, i + 1]; d = y0 - 2 * y1 + y2
    lag = a + i + np.where(d < -1e-9, np.clip(0.5 * (y0 - y2) / np.where(d < -1e-9, d, 1), -0.5, 0.5), 0)
    level = np.sqrt((f ** 2).mean(1)); voiced = (top > 0.7) & (level > 0.05 * np.percentile(level, 95))
    return lag, voiced, level, f


def measure(x, rate):
    x = np.asarray(x, float); x = x.mean(1) if x.ndim > 1 else x
    out = dict.fromkeys(KEYS, np.nan); src = x
    if rate != FS:
        g = gcd(int(rate), FS); x = resample_poly(x, FS // g, int(rate) // g)
    if len(x) < 3 * N: return out
    x = sosfiltfilt(butter(2, 60, "high", fs=FS, output="sos"), x)
    lag, voiced, level, f = pitch(x)
    cents = 1200 * np.log2(FS / lag / 55)
    ok = voiced.copy(); ok[1:] &= voiced[:-1] & (np.abs(np.diff(cents)) < 80); ok[:-1] &= voiced[1:]
    if ok.sum() < 20: return out
    # pitch over time, in unbroken runs
    small, regular = [], []; edge = np.flatnonzero(np.diff(np.r_[0, ok.astype(int), 0]))
    for a, b in zip(edge[::2], edge[1::2]):
        if b - a < 20: continue
        c = cents[a:b]; m = np.convolve(np.pad(c, 5, "edge"), np.ones(11) / 11, "valid"); small.append((c - m)[2:-2])
        if b - a >= 50:
            t = np.arange(b - a); q = c - np.polyval(np.polyfit(t, c, 3), t); s = np.abs(np.fft.rfft(q * np.hanning(b - a), 1024)) ** 2
            fr = np.arange(len(s)) * 100 / 1024; z = (fr > 3) & (fr < 9)
            if np.std(q) > 12: k = np.argmax(np.where(z, s, 0)); regular.append(s[max(0, k - 12):k + 13].sum() / s[(fr > 2) & (fr < 30)].sum())
    if small: out["tremor"] = float(np.sqrt(np.median(np.concatenate(small) ** 2)) * 1.48)
    if regular: out["vib_regular"] = float(np.median(regular))
    d = np.abs(np.diff(cents))[ok[1:]]; out["glide"] = float(np.percentile(d, 90))
    # how alike neighbouring cycles are, by band
    for key, lo, hi in (("like_low", 80, 1000), ("like_mid", 1000, 3000), ("like_high", 3000, 7500)):
        y = sosfiltfilt(butter(4, [lo, hi], "band", fs=FS, output="sos"), x); r = np.clip(_at(_ac(_frames(y)[ok]), lag[ok]), 0.01, 0.9995)
        out[key] = float(np.median(10 * np.log10(r / (1 - r))))
    S = np.fft.rfft(f[ok] * WIN, 2048); A = np.abs(S) + 1e-9; fr = np.arange(A.shape[1]) * FS / 2048
    # harmonics in step: the spectrum flattened (its smooth outline taken off), phases kept; sharp pulses when in step
    C = np.fft.irfft(np.log(A)); n = 40; C[:, n:-n] = 0; env = np.fft.rfft(C).real
    ph = np.exp(-2j * np.pi * np.arange(N)[None] / lag[ok][:, None])
    band = (fr > 700) & (fr < 3800); w = np.fft.irfft(np.where(band, S / np.exp(env), 0))[:, :N] ** 2
    out["pulse"] = float(np.median(np.abs((w * ph).sum(1)) / w.sum(1)))
    v = (fr > 200) & (fr < 6000); e = env[:, v] * 8.686; out["formants"] = float(np.median(np.std(e - np.array([np.polyval(np.polyfit(fr[v][::16], q[::16], 1), fr[v]) for q in e]), axis=1)))
    # levels; breath in the top swelling with each cycle
    P = A ** 2; p = lambda lo, hi: P[:, (fr >= lo) & (fr < hi)].sum(1)
    base = p(200, 1000); out["tilt"] = float(np.median(10 * np.log10(p(2000, 4000) / base))); out["presence"] = float(np.median(10 * np.log10(p(4000, 7500) / base)))
    top = sosfiltfilt(butter(4, [3500, 7500], "band", fs=FS, output="sos"), x); ft = _frames(top ** 2)[ok] * WIN
    out["breath_pulse"] = float(np.median(np.abs((ft * ph).sum(1)) / (ft.sum(1) + 1e-15)))
    # level flutter, on the envelope over whole cycles
    for key, y in (("rough", x), ("rough_high", sosfiltfilt(butter(4, [2000, 7500], "band", fs=FS, output="sos"), x))):
        L = max(8, int(np.median(lag[ok]))); q = np.convolve(np.convolve(y ** 2, np.ones(L) / L, "same"), np.ones(L) / L, "same") + 1e-12
        lg = 10 * np.log10(q[::40]); z = sosfiltfilt(butter(2, [20, 70], "band", fs=FS / 40, output="sos"), lg); c = (np.flatnonzero(ok) * HOP + N // 2) // 40
        out[key] = float(np.median(np.abs(z[np.clip(c, 0, len(z) - 1)])) * 1.48)
    # tone from one frame to the next, broad bands
    m = np.stack([10 * np.log10(P[:, (fr >= a) & (fr < b)].sum(1) + 1e-12) for a, b in zip(200 * 1.25 ** np.arange(16), 200 * 1.25 ** np.arange(1, 17))], 1)
    near = np.flatnonzero(np.diff(np.flatnonzero(ok)) == 1); out["flux"] = float(np.median(np.sqrt(((m[near + 1] - m[near]) ** 2).mean(1))))
    # consonants, note starts, silence
    loud = np.median(20 * np.log10(level[ok])); u = 10 * np.log10(_frames(top ** 2).mean(1) + 1e-14); out["hiss"] = float(np.percentile(u, 95) - loud)
    q = 10 * np.log10(np.convolve(x ** 2, np.ones(HOP) / HOP, "same")[::HOP] + 1e-6 * (x ** 2).mean()); out["rise"] = float(np.percentile(np.diff(q), 98)); out["gaps"] = float(np.percentile(20 * np.log10(level + 1e-7), 10) - loud)
    if rate >= 40000:
        X = np.abs(np.fft.rfft(np.stack([src[int(i * HOP / FS * rate):][:2048] for i in np.flatnonzero(ok) if int(i * HOP / FS * rate) + 2048 <= len(src)]) * np.hanning(2048))) ** 2
        g = np.arange(X.shape[1]) * rate / 2048; out["air"] = float(np.median(10 * np.log10(X[:, (g > 8000) & (g < 16000)].sum(1) / (X[:, (g > 200) & (g < 1000)].sum(1) + 1e-15) + 1e-12)))
    return out


# ---------------------------------------------------------------- known faults
def _warp(x, t): return np.interp(t, np.arange(len(x)), x)


def faults(x, rate):
    """each fault, with the number it has to move and the way it has to move it"""
    rng = np.random.default_rng(1); n = len(x); X = np.fft.rfft(x); fr = np.fft.rfftfreq(n, 1 / rate)
    fr2 = lambda m: np.linspace(0, rate / 2, m)
    def chunks(fn, L=1024):
        w = np.sin(np.pi * (np.arange(L) + .5) / L); y = np.zeros(n + L)
        for a in range(0, n - L, L // 4): y[a:a + L] += np.fft.irfft(fn(np.fft.rfft(x[a:a + L] * w)), L) * w / 2
        return y[:n]
    t = np.arange(n); k = int(.02 * rate); jit = rng.standard_normal(n // k + 9); j = np.interp(t / k, np.arange(len(jit)), jit)
    turn = rng.uniform(-np.pi, np.pi, 4096)
    yield "harmonics out of step (phasey)", chunks(lambda S: S * np.exp(1j * turn[(fr2(len(S)) // 150).astype(int)]), 2048), "pulse", -1
    yield "pitch trembling (12 cents, 20 ms)", _warp(x, t + np.cumsum(j) * (2 ** (12 / 1200) - 1)), "tremor", 1
    yield "a second copy 13 ms late (doubled)", .7 * x + .7 * np.r_[np.zeros(int(.013 * rate)), x][:n], "pulse", -1
    yield "highs cut (dull)", np.fft.irfft(X * np.where(fr > 4000, .4, 1), n), "presence", -1
    yield "highs raised (harsh)", np.fft.irfft(X * np.where(fr > 4000, 2., 1), n), "presence", 1
    h = rng.standard_normal(n) * np.sqrt(np.convolve(x ** 2, np.ones(800) / 800, "same")); H = np.fft.irfft(np.fft.rfft(h) * (fr > 3000), n)
    yield "steady noise in the top (papery)", x + .06 * H, "like_high", -1
    yield "level fluttering at 40 Hz (rough)", x * (1 + .12 * np.sin(2 * np.pi * 40 * t / rate)), "rough", 1


def main(a):
    import soundfile as sf
    test = "--selftest" in a; a = [q for q in a if not q.startswith("--")]; bad = 0
    if not test: print("%-34s" % "file", " ".join("%7s" % k[:7] for k in KEYS))
    tally = {}
    for p in a:
        x, r = sf.read(p); x = x.mean(1) if x.ndim > 1 else x; m = measure(x, r)
        if not test: print("%-34s" % p.split("/")[-1][-34:], " ".join("%7.2f" % m[k] for k in KEYS)); continue
        for name, y, key, sign in faults(x, r):
            q = measure(y, r); tally.setdefault((name, key), []).append((q[key] - m[key]) * sign)
    for (name, key), d in tally.items():
        good = np.mean(np.array(d) > 0); bad += good < .9; print("%-4s %-38s %-12s right way in %3.0f %% of %d, by %.2f" % ("ok" if good >= .9 else "FAIL", name, key, 100 * good, len(d), np.median(d)))
    return int(bad > 0)


if __name__ == "__main__": sys.exit(main(sys.argv[1:]))
