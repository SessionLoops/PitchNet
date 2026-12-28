# Tuning of a moved chord note, partial by partial, against the recording's own stem moved exactly; and of the notes left alone.
# python3 evaluate_tuning.py --work DIR --cli polyphonic_cli --model nmp.onnx   (DIR as made by make_corpora.py)
import argparse,glob,json,os,subprocess
import numpy as np
from scipy.io import wavfile
P=argparse.ArgumentParser(); P.add_argument('--work',required=True); P.add_argument('--cli',required=True); P.add_argument('--model',required=True); A=P.parse_args()
M=A.model; fs=44100; W=A.work+'/tune'; os.makedirs(W,exist_ok=True)
def rd(p): x=wavfile.read(p)[1].astype(float); return x if x.ndim==1 else x[:,0]
def run(*a): return subprocess.run([A.cli,*a],capture_output=True,text=True,check=True)
def dev(X0,Y0,g,k):
    # amplitude-weighted cents between B's partials (at k g) and A's (at g)
    n=len(X0); H=np.hanning(n); X,Y=(np.abs(np.fft.rfft(x*H,8*n)) for x in(X0,Y0)); hz=fs/(8*n)
    def pk(Z,f):
        lo,hi=int(f*2**(-.6/12)/hz),int(f*2**(.6/12)/hz)+2; i=lo+int(Z[lo:hi].argmax())
        if i in(lo,hi-1): return None
        a,b,c=np.log(Z[i-1:i+2]+1e-12); return (i+.5*(a-c)/(a-2*b+c+1e-15))*hz,Z[i]
    P=[(h,pk(X,h*g)) for h in range(1,13) if h*g*k<8000]; P=[p for p in P if p[1]]; 
    if not P: return None
    top=max(p[1][1] for p in P); s=w=0
    for h,(f,a) in P:
        if a<top*.1: continue
        q=pk(Y,h*g*k)
        if q is None: continue
        s+=a*1200*np.log2(q[0]/k/f); w+=a
    return s/w if w else None
rng=np.random.default_rng(1); res=[]; kept=[]; absent=0
rms=lambda x:np.sqrt((x**2).mean())+1e-12
for corp in('tcorpus','vcorpus'):
    for jf in sorted(glob.glob(f'{A.work}/{corp}/*.json'))[:40]:
        T=json.load(open(jf))['notes']; z=np.load(jf[:-4]+'npz'); mix=z['mix'].astype(np.float32); stems=z['stems']
        wavfile.write(W+'/i.wav',fs,mix); run(W+'/i.wav','--model',M,'--json',W+'/n.json'); N=json.load(open(W+'/n.json'))['notes']
        act=[(i,69+12*np.log2(np.median(n['f0'])/440)) for i,n in enumerate(N) if n['active']]
        T2=[t for t in T if t['offset']-t['onset']>.6]
        done=0
        for ti in rng.permutation(len(T2)):
            if done==2: break
            t=T2[ti]; a=int((t['onset']+.12)*fs); L=min(16384,int((t['offset']-t['onset']-.2)*fs)); stem=stems[t['id']]
            if a+L>len(mix) or rms(stem[a:a+L])<1e-4: continue
            best=None
            for i,m in act:
                if abs(m-t['midi'])>.6: continue
                run(W+'/i.wav','--model',M,'--solo',str(i),W+'/s.wav'); s=rd(W+'/s.wav')
                if len(s)>=a+L and (best is None or rms(s[a:a+L])>rms(best[1][a:a+L])): best=(i,s.copy())
            if best is None or rms(best[1][a:a+L])<.1*rms(stem[a:a+L]): absent+=1; continue
            done+=1; i,s=best; st=float(rng.choice([-12,-7,-5,-3,-2,-1,1,2,3,4,7,12]))
            run(W+'/i.wav','--model',M,'--edit',f'{i}:{st}','--take-background','--out',W+'/o.wav'); o=rd(W+'/o.wav'); q=min(len(s),len(o),len(mix)); mv=s[:q]+o[:q]-mix[:q]
            g=440*2**((t['midi']-69)/12); d=dev(stem[a:a+L],mv[a:a+L],g,2**(st/12)); n=0
            for u in T:
                if u['id']==t['id'] or u['onset']>t['onset']+.1 or u['offset']<t['onset']+.12+L/fs: continue
                n+=1; gu=440*2**((u['midi']-69)/12)
                if abs(u['midi']-t['midi'])<1.5: continue
                e=dev(stems[u['id']][a:a+L],mix[a:a+L]-s[a:a+L],gu,1.); kept.append(e) if e is not None else None
            res.append((corp,os.path.basename(jf)[:-5],t['inst'],t['midi'],st,d,n))
def say(nm,v): v=np.abs(np.array([x for x in v if x is not None],float)); print(f'{nm:34} n={len(v)} median {np.median(v):.1f}, 90% {np.percentile(v,90):.1f}, worst {v.max():.1f} cents; over 10: {(v>10).sum()}')
say('moved, note on its own',[r[5] for r in res if r[6]==0]); say('moved, in a chord',[r[5] for r in res if r[6]>0]); say('notes left alone',kept)
print('not detected there',absent)
# every pair = interval: error of moved minus error of kept is bounded by the two above
for r in sorted(res,key=lambda r:-abs(r[5] or 0))[:10]: print(r)
json.dump(res,open(W+'/tuning.json','w'))
