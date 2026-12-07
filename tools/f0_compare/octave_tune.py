"""Fast A/B of octave-repair builds on cached detector F0.

  dump:  python3 octave_tune.py dump VOCADITO_DIR MODELS_DIR CACHE_DIR   (resumable, BUDGET env)
  score: python3 octave_tune.py score VOCADITO_DIR CACHE_DIR OCT_CLI [OCT_CLI ...]

Per detector and condition: octave-error frames and events (>=40 ms) after
repair, and frames the repair fixed / broke relative to the gated detector
output (fixed: octave error -> within 100 cents of truth; broke: anything
else -> octave error).
"""
import warnings; warnings.filterwarnings("ignore")
import sys, os, math, time, subprocess, tempfile, numpy as np, pandas as pd

mode = sys.argv[1]
here = os.path.dirname(os.path.abspath(__file__))

if mode == 'dump':
    VOC, MODELS, CACHE = sys.argv[2:5]
    sys.argv = ['x', VOC, MODELS, '/bin/true', CACHE]
    src = open(f'{here}/octave_eval.py').read().split('t0 = time.time()')[0]; exec(src)
    import soundfile as sf
    BUDGET = float(os.environ.get('BUDGET', '1e9')); t0 = time.time(); os.makedirs(CACHE, exist_ok=True)
    dets = [Swift(), FCPE()]
    for i in range(1, 41):
        if os.path.exists(f'{CACHE}/{i}.npz'): continue
        if time.time() - t0 > BUDGET: print('budget reached'); sys.exit(3)
        x, _ = sf.read(f'{VOC}/Audio/vocadito_{i}.wav'); x = x.mean(1) if x.ndim > 1 else x
        out = {}
        for cn, fn in ALL.items():
            y = fn(x)
            for d in dets: out[f'{cn}|{d.name}'] = d.f0(y)
        np.savez(f'{CACHE}/{i}.npz', **out); print('dumped', i, flush=True)
    sys.exit(0)

VOC, CACHE = sys.argv[2:4]; CLIS = sys.argv[4:]
FT = {'SwiftF0': 256 / 16000, 'FCPE': 160 / 16000}

def repair_all(cli, arrays, ft):
    # one process call per array is slow; batch via concatenation with 0 separators
    sep = np.zeros(200, np.float32); cat = np.concatenate([np.r_[a, sep] for a in arrays]).astype(np.float32)
    with tempfile.TemporaryDirectory() as d:
        cat.tofile(f'{d}/i'); subprocess.run([cli, f'{d}/i', str(ft), f'{d}/o'], check=True)
        o = np.fromfile(f'{d}/o', np.float32)
    res, p = [], 0
    for a in arrays: res.append(o[p:p + len(a)]); p += len(a) + 200
    return res

def events(mask, minrun):
    ev, s = 0, None
    for i, m in enumerate(np.r_[mask, False]):
        if m and s is None: s = i
        elif not m and s is not None:
            ev += (i - s) >= minrun; s = None
    return ev

data = {i: dict(np.load(f'{CACHE}/{i}.npz')) for i in range(1, 41)}
ann = {i: np.loadtxt(f'{VOC}/Annotations/F0/vocadito_{i}_f0.csv', delimiter=',') for i in range(1, 41)}
keys = sorted(data[1].keys())
rows = []
for cli in [None] + CLIS:
    for k in keys:
        cond, det = k.split('|'); ft = FT[det]
        raws = [data[i][k] for i in range(1, 41)]
        reps = raws if cli is None else repair_all(cli, raws, ft)
        tot = dict(cli=os.path.basename(cli) if cli else 'gate', cond=cond, det=det, ok=0, oct=0, events=0, fixed=0, broke=0)
        for i, raw, rep in zip(range(1, 41), raws, reps):
            a = ann[i]; ts = np.arange(len(raw)) * ft
            gt = np.interp(ts, a[:, 0], a[:, 1]); gt[np.interp(ts, a[:, 0], (a[:, 1] > 0).astype(float)) < 0.5] = 0
            def err(f):
                ok = (gt > 0) & (f > 0); e = np.full(len(f), np.nan); e[ok] = 1200 * np.log2(f[ok] / gt[ok]); return ok, e
            ok0, e0 = err(raw); ok1, e1 = err(rep)
            oc0 = ok0 & (np.abs(np.abs(e0) - 1200) < 100); oc1 = ok1 & (np.abs(np.abs(e1) - 1200) < 100)
            tot['ok'] += ok1.sum(); tot['oct'] += oc1.sum()
            tot['events'] += events(oc1 & (e1 > 0), math.ceil(0.04 / ft)) + events(oc1 & (e1 < 0), math.ceil(0.04 / ft))
            tot['fixed'] += (oc0 & (np.abs(np.nan_to_num(e1, nan=1e9)) < 100)).sum()
            tot['broke'] += (~oc0 & oc1).sum()
        rows.append(tot)
df = pd.DataFrame(rows); df['oct_%'] = (100 * df.oct / df.ok).round(3)
print(df.drop(columns='ok').to_string(index=False))
