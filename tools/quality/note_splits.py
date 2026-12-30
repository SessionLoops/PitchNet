"""Notes found in single-voice takes against notes marked by people (vocadito: two annotators, CSV of start s, Hz, length s).

    pitchnet_takes --notes *.wav > found.txt
    note_splits.py found.txt <folder with vocadito_<n>_notesA1.csv / A2.csv>

For each pair (found or annotator A2, against A1 and A2): F1 with start within 50 ms and pitch within 50 cents, the same without the
pitch, and what went wrong with each marked note: split (two or more found notes, each over it for 60 ms or more, sharing it), joined
(a found note lying over two marked ones for 60 ms or more each), missed, wrong pitch. The two people against each other is the ceiling.
"""
import csv, glob, math, os, re, sys

def read(path):
    rows = []
    for r in csv.reader(open(path)):
        try: a, hz, d = map(float, r[:3])
        except ValueError: continue
        if hz > 0 and d > 0: rows.append((a, a + d, 69 + 12 * math.log2(hz / 440)))
    return sorted(rows)

def match(ref, est, cents, onset=0.05):
    pairs = sorted((abs(r[0] - e[0]), i, j) for i, r in enumerate(ref) for j, e in enumerate(est) if abs(r[0] - e[0]) <= onset and (cents is None or abs(r[2] - e[2]) * 100 <= cents))
    a, b = set(), set()
    for _, i, j in pairs:
        if i not in a and j not in b: a.add(i); b.add(j)
    return len(a)

def over(r, e): return max(0.0, min(r[1], e[1]) - max(r[0], e[0]))

def score(sets):
    t = dict(ref=0, est=0, full=0, start=0, split=0, joined=0, missed=0, pitch=0, slur=0); worst = []
    for name, ref, est in sets:
        t['ref'] += len(ref); t['est'] += len(est); t['full'] += match(ref, est, 50); t['start'] += match(ref, est, None); bad = 0
        for r in ref:
            on = [e for e in est if over(r, e) >= 0.06]; need = 0.06
            if not on:
                if sum(over(r, e) for e in est) < 0.3 * (r[1] - r[0]): t['missed'] += 1; bad += 1
                continue
            inside = [e for e in on if over(r, e) >= 0.5 * (e[1] - e[0])]
            if len(inside) >= 2: t['split'] += 1; bad += 1
            main = max(on, key=lambda e: over(r, e))
            if any(q is not r and over(q, main) >= need for q in ref): t['joined'] += 1; bad += 1
            elif abs(main[2] - r[2]) > 0.5: t['pitch'] += 1; bad += 1
        worst.append((bad / max(1, len(ref)), name))
    # what it costs a harmony: marked time whose found note is another semitone; joins by how far apart the two marked notes are; start times
    whole = wrong = 0.0; far = near = 0; late = []
    for name, ref, est in sets:
        for i, q in enumerate(ref):
            whole += q[1] - q[0]; wrong += sum(over(q, e) for e in est if abs(e[2] - q[2]) > 0.6)
            if i + 1 < len(ref) and any(over(q, e) >= 0.06 and over(ref[i + 1], e) >= 0.06 for e in est):
                if abs(ref[i + 1][2] - q[2]) >= 0.8: far += 1
                else: near += 1
            c = [e[0] - q[0] for e in est if abs(e[0] - q[0]) < 0.15 and abs(e[2] - q[2]) < 0.6]
            if c: late.append(min(c, key=abs))
    late.sort(); L = len(late)
    print('  sung time on another semitone %.1f %% | joins: %d of notes a semitone or more apart, %d on the same pitch | starts %+.0f ms (median), middle 80 %% from %+.0f to %+.0f; same note at 100 ms %.0f %%' % (100 * wrong / max(whole, 1e-9), far, near, 1000 * late[L // 2], 1000 * late[L // 10], 1000 * late[-L // 10], 200 * sum(match(r2, e2, 50, 0.1) for _, r2, e2 in sets) / max(1, t['ref'] + t['est'])))
    f = lambda k: 200 * t[k] / max(1, t['ref'] + t['est'])
    p = lambda k: 100 * t[k] / max(1, t['ref'])
    print('  %d marked, %d found | same note (start, pitch) %.0f %% | same start %.0f %% | of the marked notes: split %.1f %%, joined %.1f %%, wrong pitch %.1f %%, missed %.1f %%' % (t['ref'], t['est'], f('full'), f('start'), p('split'), p('joined'), p('pitch'), p('missed')))
    return sorted(worst, reverse=True)

found = {}
for line in open(sys.argv[1], errors='replace'):
    w = line.rstrip().split('|')
    m = re.search(r'vocadito_(\d+)$', w[0])
    if not m: continue
    found.setdefault(int(m.group(1)), [])
    if len(w) == 4: found[int(m.group(1))].append(tuple(map(float, w[1:])))
marks = {}
for path in glob.glob(os.path.join(sys.argv[2], '**', '*notes*.csv'), recursive=True):
    m = re.search(r'vocadito_(\d+)_notes(A\d)', os.path.basename(path))
    if m: marks[(int(m.group(1)), m.group(2))] = read(path)
ids = sorted(k for k in found if (k, 'A1') in marks and (k, 'A2') in marks)
print(len(ids), 'takes'); 
for a in ('A1', 'A2'):
    print('PitchNet against', a); w = score([(k, marks[(k, a)], found[k]) for k in ids]); print('  most trouble in takes', ', '.join('%d (%.0f %%)' % (n, 100 * b) for b, n in w[:8]))
print('A2 against A1 (two people)'); score([(k, marks[(k, 'A1')], marks[(k, 'A2')]) for k in ids])
