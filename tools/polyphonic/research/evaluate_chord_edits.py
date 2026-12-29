"""Move one note inside a chord and compare with the truth: the mix without that note, plus the note's own recording moved alone.

    python evaluate_chord_edits.py CORPUS --run "before=polyphonic_cli --model nmp.onnx" --run "new=..." [--each 8]

CORPUS: make_hard_corpus.py. Spectral SNR in dB (higher is closer); "left": how much of the note's old pitch is still there
(dB re the note, lower is better); "hurt": the same measure on the rest of the chord alone. A note the detector missed
cannot be moved: it is scored as the untouched mix, as a user would hear it.
"""
import argparse, glob, json, shlex, subprocess, tempfile
from concurrent.futures import ThreadPoolExecutor
import numpy as np
from audio_metrics import magsnr, read_wav, write_float_wav
from evaluate import matches

FS = 44100


def cli(cmd, wav, extra, js):
    c = shlex.split(cmd)
    subprocess.run([c[0], wav, '--json', js, *c[1:], *extra], check=True, capture_output=True)
    j = json.load(open(js)); k = j['hop'] / j['sampleRate']
    return [dict(idx=i, on=n['start'] * k, off=n['end'] * k, midi=69 + 12 * np.log2(np.median(n['f0']) / 440)) for i, n in enumerate(j['notes']) if n['active']]


def one(a):
    f, runs = a
    m = json.load(open(f[:-4] + '.json')); d = np.load(f); mix, stems = d['mix'].astype(float), d['stems'].astype(float)
    rng = np.random.default_rng(sum(map(ord, m['name'])))
    cand = [i for i, g in enumerate(m['notes']) if g['offset'] - g['onset'] > .4]
    if not cand: return None
    g = int(cand[rng.integers(len(cand))]); st = int(rng.choice([-3, -2, -1, 1, 2, 3])); out = {}
    with tempfile.TemporaryDirectory() as t:
        write_float_wav(t + '/m.wav', mix, FS); write_float_wav(t + '/s.wav', stems[g], FS)
        for name, cmd in runs:
            alone = matches(cli(cmd, t + '/s.wav', [], t + '/j'), m['notes'][g])
            cli(cmd, t + '/s.wav', sum([['--edit', f'{q["idx"]}:{st}'] for q in alone], []) + ['--take-background', '--out', t + '/so.wav'], t + '/j')
            if 'truth' not in out and alone: out['truth'] = mix - stems[g] + read_wav(t + '/so.wav')[0][:, 0][:len(mix)]
        if 'truth' not in out: return None
        T = out.pop('truth')
        for name, cmd in runs:
            hit = matches(cli(cmd, t + '/m.wav', [], t + '/j'), m['notes'][g])
            y = mix
            if hit:
                cli(cmd, t + '/m.wav', sum([['--edit', f'{q["idx"]}:{st}'] for q in hit], []) + ['--take-background', '--out', t + '/o.wav'], t + '/j')
                y = read_wav(t + '/o.wav')[0][:, 0][:len(mix)]
            a0 = int(m['notes'][g]['onset'] * FS); b0 = int(m['notes'][g]['offset'] * FS)
            out[name] = (magsnr(T[a0:b0], y[a0:b0]), bool(hit))
        out['nothing'] = (magsnr(T[a0:b0], mix[a0:b0]), True)
    return m['kind'], out


if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('corpus'); ap.add_argument('--run', action='append', required=True); ap.add_argument('--each', type=int, default=8); ap.add_argument('--jobs', type=int, default=2)
    a = ap.parse_args(); runs = [r.split('=', 1) for r in a.run]
    # the reference is made by the last run listed (its detector on the note alone)
    fs = [f for f in sorted(glob.glob(a.corpus + '/*.npz')) if int(f[-6:-4]) < a.each]
    with ThreadPoolExecutor(a.jobs) as p: rs = [r for r in p.map(one, [(f, runs[::-1]) for f in fs]) if r]
    names = [n for n, _ in runs] + ['nothing']
    print(f'{"":10s}' + ''.join(f'{n:>12s}' for n in names) + '   notes that could be moved')
    for k in list(dict.fromkeys(r[0] for r in rs)) + ['ALL']:
        q = [r[1] for r in rs if k in ('ALL', r[0])]
        print(f'{k:10s}' + ''.join(f'{np.mean([x[n][0] for x in q]):12.2f}' for n in names) + '   ' + ' '.join(f'{n} {np.mean([x[n][1] for x in q]):.0%}' for n, _ in runs))
