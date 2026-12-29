"""Score a detector on make_hard_corpus.py's mixtures, by kind of material.

    python evaluate_hard.py CORPUS --cli polyphonic_cli --model basic_pitch_nmp.onnx [--args "--detector guided"] [--sdr] [--out x.json]

Note events are matched one to one as in evaluate.py. A missed note an octave (or 19, 24 semitones) from a sounding
one, and a ghost there, are counted apart: they are the errors a listener meets as "it grabbed the wrong octave".
"""
import argparse, glob, json, os, shlex, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
import numpy as np
from audio_metrics import read_wav, write_float_wav
from evaluate import match_events, matches, sdr

FS = 44100


def one(npz, cli, model, extra, want_sdr, evidence=None):
    meta = json.load(open(npz[:-4] + '.json'))
    with tempfile.TemporaryDirectory() as tmp:
        wav = f'{tmp}/m.wav'
        with np.load(npz) as d:
            write_float_wav(wav, d['mix'].astype(np.float64), FS)
            stems = d['stems'].astype(np.float64) if want_sdr else None
        cmd = [cli, wav, '--json', f'{tmp}/m.json'] + (['--model', model] if model else []) + extra
        if evidence:
            cmd += ['--evidence', f"{evidence}/{meta['name']}.ev"]
        if want_sdr:
            os.makedirs(f'{tmp}/solo')
            cmd += ['--solo-all', f'{tmp}/solo']
        subprocess.run(cmd, check=True, capture_output=True)
        js = json.load(open(f'{tmp}/m.json'))
        k = js['hop'] / js['sampleRate']
        det = [dict(idx=i, on=n['start'] * k, off=n['end'] * k, midi=69 + 12 * np.log2(np.median(n['f0']) / 440))
               for i, n in enumerate(js['notes']) if n['active']]
        truth = meta['notes']
        m = match_events(det, truth)
        hitg, hitd = {g for g, _ in m}, {d for _, d in m}
        near = lambda midi, on, off, others: any(min(off, o[2]) > max(on, o[1]) and min(abs(abs(midi - o[0]) - s) for s in (12, 19, 24)) < .5 for o in others)
        T = [(g['midi'], g['onset'], g['offset']) for g in truth]
        r = dict(name=meta['name'], kind=meta['kind'], insts=meta['insts'], tp=len(m), det=len(det), truth=len(truth),
                 on50=len(match_events(det, truth, .05)),
                 missed_octave=sum(near(*T[g], T) for g in range(len(T)) if g not in hitg),
                 ghost_octave=sum(near(d['midi'], d['on'], d['off'], T) for i, d in enumerate(det) if i not in hitd),
                 cents=[100 * abs(det[d]['midi'] - truth[g]['midi']) for g, d in m])
        if want_sdr:
            r['sdr'] = []
            for g, s in zip(truth, stems):
                est = np.zeros(len(s))
                for d in matches(det, g):
                    est = est + read_wav(f'{tmp}/solo/note_{d["idx"]}.wav')[0][:, 0]
                r['sdr'].append(sdr(s, est))
        return r


def table(rows):
    kinds = list(dict.fromkeys(r['kind'] for r in rows))
    print(f'{"":10s} notes  found  precision   F1   F1(50ms)  missed(octave)  ghosts(octave)   SDR')
    for k in kinds + ['ALL']:
        rs = [r for r in rows if k in ('ALL', r['kind'])]
        tp, d, t, on = (sum(r[x] for r in rs) for x in ('tp', 'det', 'truth', 'on50'))
        s = [v for r in rs for v in r.get('sdr', [])]
        print(f'{k:10s} {t:5d}  {tp / t:5.3f}    {tp / max(1, d):5.3f}   {2 * tp / (d + t):5.3f}   {2 * on / (d + t):5.3f}    {t - tp:4d} ({sum(r["missed_octave"] for r in rs):3d})'
              f'       {d - tp:4d} ({sum(r["ghost_octave"] for r in rs):3d})   ' + (f'{np.mean(s):5.2f}' if s else ''))


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('corpus'); ap.add_argument('--cli', required=True); ap.add_argument('--model')
    ap.add_argument('--args', default=''); ap.add_argument('--sdr', action='store_true'); ap.add_argument('--out')
    ap.add_argument('--evidence', help='folder of precomputed evidence (NAME.ev) instead of a model')
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    a = ap.parse_args()
    files = sorted(glob.glob(f'{a.corpus}/*.npz'))
    with ThreadPoolExecutor(a.jobs) as pool:
        rows = list(pool.map(lambda f: one(f, a.cli, a.model, shlex.split(a.args), a.sdr, a.evidence), files))
    order = {k: i for i, k in enumerate(['line', 'triad', 'seventh', 'extended', 'cluster', 'octaves', 'quartal', 'strum', 'harmony', 'band'])}
    rows.sort(key=lambda r: (order.get(r['kind'], 99), r['name']))
    table(rows)
    if a.out:
        json.dump(rows, open(a.out, 'w'))
