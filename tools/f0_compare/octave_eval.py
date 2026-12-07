"""Octave errors, SwiftF0 vs FCPE, through PitchNet's current F0 chain.

Stages: gate (voicing gate only) -> repair (octaverepair::repairOctaveJumps on
the detector's own frames, real C++ via oct_cli) -> final (resampled onto the
44.1 kHz / 512-hop grid as EditorController does, then
F0Smoother::removeOutliers(1.5) = audioData.cleanedF0).

usage: python3 octave_eval.py VOCADITO_DIR MODELS_DIR OCT_CLI OUT_DIR
env: BUDGET seconds per call (resumable), CONDS comma list
"""
import warnings; warnings.filterwarnings("ignore")
import sys, os, math, time, subprocess, tempfile, numpy as np, pandas as pd, soundfile as sf
import onnxruntime as ort, swift_f0
from scipy.signal import resample_poly, lfilter, fftconvolve

VOC, MODELS, OCT_CLI, OUT = sys.argv[1:5]
SR, HOP = 44100, 512
BUDGET = float(os.environ.get('BUDGET', '1e9'))

def lin16k(x, sr):
    n = int(len(x) * 16000 / sr); return np.interp(np.arange(n) * sr / 16000, np.arange(len(x)), x).astype(np.float32)

class Swift:
    name, ft = 'SwiftF0', 256 / 16000
    def __init__(self): self.m = swift_f0.SwiftF0(threads=4)
    def f0(self, x):
        g = math.gcd(16000, SR); x16 = resample_poly(x, 16000 // g, SR // g).astype(np.float32)
        r = self.m.detect(x16, 16000, fmin=46.875, fmax=2093.75)
        conf = r.confidence.copy(); p = r.pitch_hz.astype(np.float64).copy()
        for f in range(len(conf)):
            seg = x16[f * 256:(f + 1) * 256]
            if len(seg) == 0 or np.abs(seg).max() < 1e-3: conf[f] = 0
        return np.where((conf >= 0.5) & np.isfinite(p) & (p > 0), p, 0.0).astype(np.float32)

class FCPE:
    name, ft = 'FCPE', 160 / 16000
    def __init__(self):
        so = ort.SessionOptions(); so.intra_op_num_threads = 4
        self.s = ort.InferenceSession(f'{MODELS}/fcpe.onnx', so, providers=['CPUExecutionProvider'])
        self.mel = np.fromfile(f'{MODELS}/mel_filterbank.bin', np.float32).reshape(128, 513)
        self.cent = np.fromfile(f'{MODELS}/cent_table.bin', np.float32)
        self.win = np.hanning(1025)[:-1].astype(np.float32)
    def f0(self, x):
        x16 = lin16k(x, SR); W, H = 1024, 160; pl = (W - H) // 2; pr = max((W - H + 1) // 2, W - len(x16) - pl)
        xp = np.pad(x16, (pl, pr), mode='reflect'); n = 1 + (len(xp) - W) // H
        idx = np.arange(W)[None] + H * np.arange(n)[:, None]
        mag = np.sqrt(np.abs(np.fft.rfft(xp[idx] * self.win, axis=1)) ** 2 + 1e-9)
        lat = self.s.run(None, {self.s.get_inputs()[0].name: np.log(np.maximum(mag @ self.mel.T, 1e-5)).astype(np.float32)[None]})[0][0]
        mi = lat.argmax(1); out = np.zeros(len(lat), np.float32)
        for t in range(len(lat)):
            if lat[t, mi[t]] <= 0.05: continue
            a, b = max(0, mi[t] - 4), min(359, mi[t] + 4); w = lat[t, a:b + 1]
            out[t] = 10 * 2 ** ((self.cent[a:b + 1] * w).sum() / w.sum() / 1200)
        return out

def repair(f0, ft):
    with tempfile.TemporaryDirectory() as d:
        f0.astype(np.float32).tofile(f'{d}/i'); subprocess.run([OCT_CLI, f'{d}/i', str(ft), f'{d}/o'], check=True)
        return np.fromfile(f'{d}/o', np.float32)

def to_grid(f0, ft, n):  # EditorController resampling of rawF0
    pos = np.arange(n) * HOP / SR / ft; L = len(f0)
    left = np.clip(np.floor(pos).astype(int), 0, L - 1); right = np.minimum(left + 1, L - 1)
    near = np.clip(np.rint(pos).astype(int), 0, L - 1); frac = np.clip(pos - np.floor(pos), 0, 1)
    out = np.zeros(n, np.float32); v = f0[near] > 0
    both = v & (f0[left] > 0) & (f0[right] > 0)
    out[both] = np.exp(np.log(f0[left][both]) * (1 - frac[both]) + np.log(f0[right][both]) * frac[both])
    out[v & ~both] = f0[near][v & ~both]; return out

def remove_outliers(f0, r=1.5):
    c = f0.copy()
    for i in range(1, len(f0)):
        if f0[i] > 0 and f0[i - 1] > 0:
            q = f0[i] / f0[i - 1]
            if q > r or q < 1 / r:
                c[i] = (f0[i - 1] + f0[i + 1]) / 2 if i + 1 < len(f0) and f0[i + 1] > 0 else f0[i - 1]
    return c

def events(mask, minrun):
    ev, s = [], None
    for i, m in enumerate(np.r_[mask, False]):
        if m and s is None: s = i
        elif not m and s is not None:
            if i - s >= minrun: ev.append((s, i))
            s = None
    return ev

rng = np.random.default_rng(0)
def noise(x, snr):
    n = lfilter([1], [1, -0.97], rng.normal(size=len(x))); p = np.mean(x[np.abs(x) > 1e-3] ** 2)
    return x + n * np.sqrt(p / 10 ** (snr / 10) / np.mean(n ** 2))
t = np.arange(int(1.4 * SR)) / SR; IR = rng.normal(size=len(t)) * 10 ** (-3 * t / 1.4); IR[0] = 1.0; IR /= np.abs(IR).max() * 2
ALL = {'clean': lambda x: x, 'noise20dB': lambda x: noise(x, 20), 'noise10dB': lambda x: noise(x, 10),
       'reverb': lambda x: (lambda y: y / np.abs(y).max() * 0.7)(fftconvolve(x, IR)[:len(x)] * 0.5 + x * 0.5)}
CONDS = {k: ALL[k] for k in os.environ.get('CONDS', ','.join(ALL)).split(',')}

t0 = time.time(); os.makedirs(f'{OUT}/tracks', exist_ok=True)
dets = [Swift(), FCPE()]
for i in range(1, 41):
    if os.path.exists(f'{OUT}/tracks/{i}.csv'): continue
    if time.time() - t0 > BUDGET: print('budget reached'); sys.exit(3)
    x, sr = sf.read(f'{VOC}/Audio/vocadito_{i}.wav'); x = x.mean(1) if x.ndim > 1 else x
    a = np.loadtxt(f'{VOC}/Annotations/F0/vocadito_{i}_f0.csv', delimiter=',')
    n = 1 + len(x) // HOP; rows, evs = [], []
    def gt_at(ts):
        g = np.interp(ts, a[:, 0], a[:, 1]); g[np.interp(ts, a[:, 0], (a[:, 1] > 0).astype(float)) < 0.5] = 0; return g
    for cn, fn in CONDS.items():
        y = fn(x)
        for d in dets:
            raw = d.f0(y); rep = repair(raw, d.ft); fin = remove_outliers(to_grid(rep, d.ft, n))
            for stage, f, ft in (('gate', raw, d.ft), ('repair', rep, d.ft), ('final', fin, HOP / SR)):
                ts = np.arange(len(f)) * ft; gt = gt_at(ts); ok = (gt > 0) & (f > 0)
                e = np.full(len(f), np.nan); e[ok] = 1200 * np.log2(f[ok] / gt[ok])
                up = ok & (np.abs(e - 1200) < 100); dn = ok & (np.abs(e + 1200) < 100)
                mr = max(1, math.ceil(0.040 / ft)); eu, ed = events(up, mr), events(dn, mr)
                rows.append(dict(track=i, cond=cn, det=d.name, stage=stage, voiced_s=(gt > 0).sum() * ft,
                                 n_ok=ok.sum(), up=up.sum(), down=dn.sum(), up_ev=len(eu), down_ev=len(ed)))
                if stage == 'repair':  # diagnose survivors on the detector's own frames
                    for dirn, lst in (('up', eu), ('down', ed)):
                        for s, e_ in lst:
                            rs = s
                            while rs > 0 and f[rs - 1] > 0: rs -= 1
                            re = e_
                            while re < len(f) and f[re] > 0: re += 1
                            st = lambda p, q: (12 * np.log2(f[q] / f[p])) if 0 <= p < len(f) and 0 <= q < len(f) and f[p] > 0 and f[q] > 0 else np.nan
                            evs.append(dict(track=i, cond=cn, det=d.name, dir=dirn, t0=round(s * ft, 3), dur=round((e_ - s) * ft, 3),
                                            run_t0=round(rs * ft, 3), run_dur=round((re - rs) * ft, 3),
                                            at_run_start=s == rs, at_run_end=e_ == re,
                                            leap_in=round(st(s - 1, s), 2), leap_out=round(st(e_ - 1, e_), 2),
                                            leap_in2=round(st(s - 3, s), 2), leap_out2=round(st(e_ - 1, e_ + 2), 2),
                                            gt_hz=round(float(np.nanmedian(gt[s:e_])), 1), est_hz=round(float(np.median(f[s:e_])), 1)))
    pd.DataFrame(evs if evs else [{'track': i}]).to_csv(f'{OUT}/tracks/{i}_events.csv', index=False)
    pd.DataFrame(rows).to_csv(f'{OUT}/tracks/{i}.csv', index=False); print('done', i, flush=True)

df = pd.concat([pd.read_csv(f'{OUT}/tracks/{i}.csv') for i in range(1, 41)])
ev = pd.concat([pd.read_csv(f'{OUT}/tracks/{i}_events.csv') for i in range(1, 41)]).dropna(subset=['dir'])
df.to_csv(f'{OUT}/octave_per_track.csv', index=False); ev.to_csv(f'{OUT}/octave_events.csv', index=False)
def agg(g):
    m = g.voiced_s.sum() / 60
    return pd.Series({'octave_up_%': 100 * g.up.sum() / g.n_ok.sum(), 'octave_down_%': 100 * g.down.sum() / g.n_ok.sum(),
                      'events (>=40 ms)': int(g.up_ev.sum() + g.down_ev.sum()), 'events_per_min': (g.up_ev.sum() + g.down_ev.sum()) / m,
                      'tracks_affected': int(((g.up_ev + g.down_ev) > 0).sum())})
tab = df.groupby(['cond', 'det', 'stage'], sort=False).apply(agg).round(3)
out = '# Octave errors through the current F0 chain\n\n' + tab.to_markdown() + '\n'
open(f'{OUT}/octave_results.md', 'w').write(out); print(out)
