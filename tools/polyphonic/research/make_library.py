"""Fetch a broad library of recorded single notes for detector training and testing.

    python make_library.py LIB [--role train|test|all]

Partial clones: only the files used are downloaded. Each recording is trimmed, made mono at 44.1 kHz
and measured (its real pitch, not its file name's), and LIB/catalog.json lists it with its
instrument, family and role. Roles split by INSTRUMENT: no instrument of the test role (another piano,
another guitar, another organ, another sax ...) is ever used for training, which tests carry over to
instruments the detector has not heard, not only to unheard chords of the same recordings.

Every source allows this use (CC0, CC BY or MIT-like; see each repository's licence). Nothing here is
shipped with the application.
"""
import argparse, io, json, os, re, subprocess, sys
from concurrent.futures import ProcessPoolExecutor
from math import gcd
import numpy as np, soundfile as sf
from scipy.signal import resample_poly

FS = 44100
STEP = dict(c=0, d=2, e=4, f=5, g=7, a=9, b=11)
S = 'sfzinstruments/'
V, VS = 'sgossner/VCSL', 'sgossner/VSCO-2-CE'
PIN = {VS: '440300901dfe9275fd84e0b7763af1f8443ae62e'}
N = r'([A-Ga-g][#bs]?-?\d)'

# (instrument, family, role, repository, path pattern with the note as group 1, most files per note)
SPECS = [
    # guitars
    ('eguitar_black', 'guitar', 'train', S + 'karoryfer.black-and-green-guitars', rf'Samples/black/ord/twang_{N}_\w+_rr1\.wav', 3),
    ('eguitar_green', 'guitar', 'train', S + 'karoryfer.black-and-green-guitars', rf'Samples/green/ord/twang_{N}_\w+_rr2\.wav', 3),
    ('eguitar_emily', 'guitar', 'train', S + 'karoryfer.emilyguitar', rf'notes/{N}_\w+_rr1\.wav', 3),
    ('nylon', 'guitar', 'train', 'freepats/spanish-classical-guitar', rf'samples/{N}\.flac', 1),
    ('aguitar_shiny', 'guitar', 'test', S + 'karoryfer.shinyguitar', rf'Samples/acoustic/{N}_vl[24]_rr1_1\.wav', 2),
    ('eguitar_shiny', 'guitar', 'test', S + 'karoryfer.shinyguitar', rf'Samples/electric/{N}_vl[24]_rr1_2\.wav', 2),
    # basses
    ('ebass_growly', 'bass', 'train', S + 'karoryfer.growlybass', rf'sustain/{N}_\w+_rr1\.wav', 3),
    ('dbass_pizz', 'bass', 'train', S + 'dsmolken.double-bass', rf'pizz/pizz_{N}_\w+\.wav', 2),
    ('dbass_arco', 'bass', 'train', S + 'dsmolken.double-bass', rf'arco/arco_{N}_\w+_down\.wav', 2),
    ('dbass_meat', 'bass', 'test', S + 'karoryfer.meatbass', rf'Samples/pizz/{N}_vl[24]_rr1\.wav', 2),
    # keys
    ('piano_steinway', 'piano', 'train', V, rf'.*Steinway B/Sus/JHPiano_Sus_Close_{N}_vl\d_rr1\.wav', 3),
    ('piano_knight', 'piano', 'train', V, rf'.*Knight/Sustains/Player_vl\d_rr1_{N}\.wav', 3),
    ('piano_yamaha', 'piano', 'train', V, rf'.*Upright Piano, Yamaha/Sustains/Upright1_Sus_{N}_vl\d_rr1\.wav', 3),
    ('piano_kawai', 'piano', 'test', V, rf'.*Grand Piano, Kawai/Sustains/GPiano_sus_{N}_v[24]_rr1_Player\.wav', 2),
    ('rhodes', 'epiano', 'train', S + 'jlearman.jRhodes3c', r'.*__([A-G][#bs]?\d)_\d+-stereo\.flac', 3),
    ('fm_piano', 'epiano', 'test', V, rf'.*FM Piano/FMPiano_{N}_vl\d\.wav', 2),
    ('harpsi_english', 'harpsichord', 'train', V, rf'.*English/Sustains/Normal/.*_Sus_{N}_rr1\.wav', 1),
    ('harpsi_italian', 'harpsichord', 'train', V, rf'.*Italian/Sustains/stop1/Harpsichord_stop1_{N}_1\.wav', 1),
    ('harpsi_french', 'harpsichord', 'test', V, rf'.*French/Sustains/Harpsi2_Normal_{N}_rr1_Main\.wav', 1),
    ('organ_ren8', 'organ', 'train', V, rf".*Renaissance Organ/8'/RenOrgan_8foot_Room_{N}_rr1\.wav", 1),
    ('organ_ren', 'organ', 'train', V, rf'.*Renaissance Organ/Full/RenOrgan_Full_Room_{N}_rr1\.wav', 1),
    ('organ_pipe', 'organ', 'test', V, rf'.*Pipe Organ/Loud/Rode_Man3Open_{N}\.wav', 1),
    # winds and brass
    ('tenorsax', 'reed', 'train', V, rf'.*Tenor Saxophone/(?:Vibrato|Non-Vibrato)/BrettTenor_(?:Vib|NV)_Main_{N}_\w+\.wav', 3),
    ('saxello', 'reed', 'test', V, rf'.*Saxello/(?:Vibrato|Non-Vibrato)/BrettSaxello_\w+?_MainSpirit_{N}_\w+\.wav', 2),
    ('harmonica', 'reed', 'train', V, rf'.*Special20-F/Sustains/Vib/Hohner-Special20-F_Vib_{N}\.wav', 1),
    ('recorder_t', 'flute', 'train', V, rf'.*Baroque Tenor Recorder/SusVib/TenRecorder_SusVib_{N}_rr1_Main\.wav', 1),
    ('recorder_a', 'flute', 'test', V, rf'.*Baroque Alto Recorder/SusVib/.*_SusVib_{N}_rr1_Main\.wav', 1),
    ('clarinet', 'reed', 'train', VS, rf'Woodwinds/Clarinet/susLong/DCClar_susLong_{N}_v2_rr1_sum\.wav', 1),
    ('flute', 'flute', 'train', VS, rf'Woodwinds/Flute/susNV/LDFlute_susNV_{N}_v1_1\.wav', 1),
    ('bassoon', 'reed', 'train', VS, rf'Woodwinds/Bassoon/sus/PSBassoon_{N}_v2_1\.wav', 1),
    ('oboe', 'reed', 'train', VS, rf'Woodwinds/Oboe/Sus/Oboe_Sus_{N}_v3_Main\.wav', 1),
    ('trumpet', 'brass', 'train', VS, rf'Brass/Trumpet/susvib/.*_{N}_v\d_1\.wav', 2),
    ('horn', 'brass', 'train', VS, rf'Brass/F Horn/sus/.*_{N}_v\d_1\.wav', 2),
    ('trombone', 'brass', 'test', VS, rf'Brass/Tenor Trombone/sus/.*_{N}_v\d_1\.wav', 2),
    # strings
    ('violins', 'strings', 'train', VS, rf'Strings/Violin Section/susVib/VlnEns_susVib_{N}_v1\.wav', 1),
    ('cellos', 'strings', 'train', VS, rf'Strings/Cello Section/susvib/susvib_{N}_v1_1\.wav', 1),
    ('solo_violin', 'strings', 'train', VS, rf'Strings/Solo Violin/Arco Vib/.*_{N}_.*\.wav', 2),
    ('violas', 'strings', 'test', VS, rf'Strings/Viola Section/susvib/.*_{N}_.*\.wav', 2),
    ('harp', 'harp', 'train', V, rf'.*Folk Harp/EWHarp_Normal_{N}_v3_RR1\.wav', 1),
    ('harp_concert', 'harp', 'test', V, rf'.*Concert Harp/KSHarp_{N}_mf1?\.wav', 1),
    ('vibes', 'mallet', 'train', V, rf'.*Vibraphone/Soft Mallets/Vibes_soft_{N}_v2_rr1_Main\.wav', 1),
    ('marimba', 'mallet', 'train', V, rf'.*Marimba/Marimba_hit_Outrigger_{N}_loud_01\.wav', 1),
]
FLUID = dict(acoustic_guitar_steel='guitar', electric_guitar_clean='guitar', electric_guitar_jazz='guitar',
             electric_guitar_muted='guitar', overdriven_guitar='guitar', distortion_guitar='guitar',
             electric_bass_finger='bass', electric_bass_pick='bass', slap_bass_1='bass', fretless_bass='bass',
             synth_bass_1='bass', electric_piano_1='epiano', electric_piano_2='epiano', clavinet='epiano',
             drawbar_organ='organ', rock_organ='organ', church_organ='organ', accordion='organ', reed_organ='organ',
             string_ensemble_1='strings', synth_strings_1='strings', violin='strings', viola='strings', cello='strings',
             choir_aahs='voice', voice_oohs='voice', synth_choir='voice', alto_sax='reed', baritone_sax='reed',
             soprano_sax='reed', trumpet='brass', brass_section='brass', synth_brass_1='brass', pad_2_warm='synth',
             pad_3_polysynth='synth', lead_1_square='synth', lead_2_sawtooth='synth', banjo='guitar', pizzicato_strings='strings')
SPECS += [('gm_' + k, f, 'train', 'gleitz/midi-js-soundfonts', rf'FluidR3_GM/{k}-mp3/([A-G]b?\d)\.mp3', 1) for k, f in FLUID.items()]


def name_to_midi(n):
    m = re.match(r'([a-g])([#bs]?)(-?\d)$', n.lower())
    return STEP[m[1]] + (1 if m[2] in ('#', 's') and m[2] else -1 if m[2] == 'b' else 0) + 12 * (int(m[3]) + 1)


def git(folder, *args, **kw):
    return subprocess.run(['git', '-c', 'gc.auto=0', '-C', folder, *args], check=True, capture_output=True, **kw).stdout


def partials(x, f0s):
    """Peak amplitude at partials 1..10 of each f0, from 0.1-0.9 s."""
    seg = x[int(.1 * FS):int(.9 * FS)]
    nfft = 1 << 17
    A = np.abs(np.fft.rfft(seg * np.hanning(len(seg)), nfft))
    out = []
    for f0 in f0s:
        row = []
        for h in range(1, 11):
            k = h * f0 * nfft / FS
            w = max(2, int(k * .004))
            k = int(round(k))
            row.append(A[max(0, k - w):k + w + 1].max() if k + w < len(A) else 0.0)
        out.append(row)
    return np.array(out), A, nfft


def load(path):
    x, sr = sf.read(path, always_2d=True)
    x = x.mean(1)
    if sr != FS:
        g = gcd(FS, sr)
        x = resample_poly(x, FS // g, sr // g)
    a = np.abs(x)
    if a.max() < 1e-4:
        return None
    i0 = max(0, int(np.argmax(a > a.max() * 10 ** (-36 / 20))) - int(.004 * FS))
    x = x[i0:i0 + 6 * FS].copy()
    if len(x) < .5 * FS:
        return None
    k = int(.05 * FS)
    x[-k:] *= np.linspace(1, 0, k)
    return x


def octave_scores(args):
    """For one file: share of the energy in odd partials when read an octave lower / as named / higher."""
    path, midi = args
    x = load(path)
    if x is None or len(x) < FS:
        return None
    f = [440 * 2 ** ((midi + o - 69) / 12) for o in (-12, 0, 12)]
    best = []
    for f0 in f:
        P, _, _ = partials(x, [f0 * 2 ** (c / 1200) for c in range(-60, 61, 5)])
        i = int(np.argmax((P / np.arange(1, 11)).sum(1)))
        p = P[i] ** 2
        best.append((p[0::2].sum() / (p.sum() + 1e-12), p.sum()))
    return best


def finish(args):
    path, midi, out = args
    x = load(path)
    if x is None:
        return None
    cents = np.arange(-90, 91, 1.0)
    P, A, nfft = partials(x, [440 * 2 ** ((midi - 69 + c / 100) / 12) for c in cents])
    score = (P / np.arange(1, 11)).sum(1)
    f0 = 440 * 2 ** ((midi - 69 + cents[int(np.argmax(score))] / 100) / 12)
    est, wt = [], []
    for h in (1, 2, 3):
        k = h * f0 * nfft / FS
        lo, hi = int(k * .991), int(k * 1.009) + 2
        if hi >= len(A) - 1:
            break
        i = lo + int(np.argmax(A[lo:hi]))
        l = np.log(A[i - 1:i + 2] + 1e-12)
        est.append((i + .5 * (l[0] - l[2]) / (l[0] - 2 * l[1] + l[2] - 1e-12)) * FS / nfft / h)
        wt.append(A[i])
    true = 69 + 12 * np.log2(np.average(est, weights=wt) / 440)
    if abs(true - midi) > .85:
        return None
    sf.write(out, (x / np.abs(x).max() * .5).astype(np.float32), FS, subtype='PCM_16')
    return round(float(true), 3), round(len(x) / FS, 2)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('lib')
    ap.add_argument('--role', default='all')
    a = ap.parse_args()
    lib = os.path.abspath(a.lib)
    os.makedirs(f'{lib}/notes', exist_ok=True)
    specs = [s for s in SPECS if a.role in ('all', s[2])]
    want = {}
    for inst, fam, role, repo, rx, per in specs:
        folder = f'{lib}/{repo.split("/")[1]}'
        if not os.path.isdir(folder):
            subprocess.run(['git', 'clone', '-q', '--depth', '1', '--filter=blob:none', '--no-checkout',
                            f'https://github.com/{repo}', folder], check=True)
        rev = PIN.get(repo, 'HEAD')
        if rev != 'HEAD':
            subprocess.run(['git', '-C', folder, 'fetch', '-q', '--depth', '1', '--filter=blob:none', 'origin', rev], check=True)
        names = git(folder, 'ls-tree', '-r', '-z', '--name-only', rev).decode().split('\0')
        by = {}
        for f in names:
            m = re.fullmatch(rx, f)
            if m:
                by.setdefault(name_to_midi(m[1]), []).append(f)
        files = []
        for midi, fs in sorted(by.items()):
            if not 20 <= midi <= 110:
                continue
            fs = sorted(fs)
            keep = fs if len(fs) <= per else [fs[i] for i in np.linspace(0, len(fs) - 1, per).round().astype(int)]
            files += [(midi, f) for f in keep]
        print(f'{inst:22s} {role:5s} {len(files):4d} files, {len(by)} notes', flush=True)
        want[inst] = (folder, rev, fam, role, files)
    folders = {}
    for folder, rev, _, _, files in want.values():
        folders.setdefault((folder, rev), set()).update(f for _, f in files)
    for (folder, rev), files in folders.items():
        todo = [f for f in sorted(files) if not os.path.exists(f'{folder}/{f}')]
        print('fetching', os.path.basename(folder), len(todo), flush=True)
        for i in range(0, len(todo), 250):
            git(folder, 'checkout', rev, '--', *todo[i:i + 250])
    catalog = []
    with ProcessPoolExecutor() as pool:
        for inst, (folder, rev, fam, role, files) in want.items():
            if not files:
                continue
            probe = files[len(files) // 5: 4 * len(files) // 5 + 1][:: max(1, len(files) // 12)]
            r = [s for s in pool.map(octave_scores, [(f'{folder}/{f}', m) for m, f in probe]) if s]
            r = np.array(r)                                   # [files, octave, (odd share, energy)]
            odd = np.median(r[:, :, 0], 0)
            e = np.median(10 * np.log10(r[:, :, 1] + 1e-12) - 10 * np.log10(r[:, :, 1].max(1, keepdims=True) + 1e-12), 0)
            # the named octave holds unless its odd partials are all but empty (it sounds higher) or the octave
            # below has odd partials of its own (it sounds lower)
            shift = -12 if odd[0] > .12 else 12 if odd[1] < .12 else 0
            jobs = [(f'{folder}/{f}', m + shift, f'{lib}/notes/{inst}_{m + shift:03d}_{i}.wav') for i, (m, f) in enumerate(files)]
            kept = 0
            for (src, m, out), res in zip(jobs, pool.map(finish, jobs)):
                if res:
                    kept += 1
                    catalog.append(dict(inst=inst, family=fam, role=role, midi=res[0], seconds=res[1],
                                        path=os.path.relpath(out, lib), source=os.path.relpath(src, lib)))
            print(f'{inst:22s} octave {shift:+d} (odd shares {odd.round(3)}), kept {kept} of {len(files)}', flush=True)
    json.dump(catalog, open(f'{lib}/catalog.json', 'w'), indent=0)
    print(len(catalog), 'recordings')


if __name__ == '__main__':
    main()
