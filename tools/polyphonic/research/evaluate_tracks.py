# Scores the polyphonic engine on real tracks, with no answer key: every note found is moved and the result is compared
# with the recording. python3 evaluate_tracks.py --cli polyphonic_cli --model nmp.onnx --out table.txt [--jobs 6] DIR
# DIR holds 44.1 kHz mono wav files (pitchnet_takes --classify --keep DIR). Per track:
#   notes     found in the loudest 12 s;  held  how much of the track's sound belongs to them (dB; 0 = all of it)
#   null      the track taken apart and put back unedited, against itself (dB)
#   per shift: cents  how far the harmonics really moved, against what was asked;  old  the old pitch left behind (dB under the new)
#             level, peak  against the recording (dB);  hits  the first 10 ms of its attacks above 700 Hz against the same attack played by a sampler, median and worst tenth (dB);  smear  sound that comes before them and did not (dB);  clicks a second
import argparse,glob,json,os,subprocess,sys,tempfile,time
from concurrent.futures import ThreadPoolExecutor
import numpy as np
from scipy.io import wavfile
from scipy.ndimage import median_filter
from scipy.signal import butter,sosfilt
P=argparse.ArgumentParser(); P.add_argument('dir'); P.add_argument('--cli',required=True); P.add_argument('--model',required=True); P.add_argument('--out',required=True); P.add_argument('--jobs',type=int,default=6); P.add_argument('--shifts',default='2,-3,5'); P.add_argument('--detector',default='harmonic'); P.add_argument('--only',default=''); P.add_argument('--args',default='',help='more arguments for the cli, e.g. --args="--shares sharenet.onnx"'); A=P.parse_args()
fs=44100; HP=butter(4,6000,'high',fs=fs,output='sos'); AT=butter(2,700,'high',fs=fs,output='sos')
def rd(p):
    x=wavfile.read(p)[1]; x=x.astype(float)/(32768 if x.dtype==np.int16 else 2147483648 if x.dtype==np.int32 else 1); return x if x.ndim==1 else x[:,0]
db=lambda v:10*np.log10(np.maximum(v,1e-20)); pw=lambda x:float((x**2).mean())
BINS=120                                                        # per octave: 10 cents
F=70*2**(np.arange(int(BINS*6.3))/BINS)
def tonal(x):                                                   # log-frequency spectrogram without its floor
    n=8192; w=np.hanning(n); k=F*n*2/fs; out=[]
    for a in range(0,len(x)-n,4096):
        s=np.abs(np.fft.rfft(x[a:a+n]*w,2*n)); out.append(np.interp(k,np.arange(len(s)),s))
    S=np.array(out).T; return np.maximum(0,S-2*median_filter(S,(41,1)))
def shifted(S,b):
    o=np.zeros_like(S); b=int(round(b))
    if b>=0: o[b:]=S[:len(S)-b] if b else S
    else: o[:b]=S[-b:]
    return o
def moved(S,O,st):
    want=st*BINS/12; r=np.arange(-10,11); c=[float((shifted(S,want+d)*O).sum()) for d in r]; i=int(np.argmax(c))
    e=float(r[i]);
    if 0<i<len(r)-1: a,b,d=c[i-1:i+2]; e+=.5*(a-d)/(a-2*b+d)
    X=np.stack([shifted(S,want).ravel(),S.ravel()],1); G=X.T@X; y=X.T@O.ravel()
    try: a,b=np.linalg.solve(G,y)
    except np.linalg.LinAlgError: return np.nan,np.nan
    return e*1200/BINS, 20*np.log10(max(b,1e-3)/max(a,1e-3))
def hits(x):
    x=sosfilt(AT,x); h=441; e=np.array([pw(x[a:a+h]) for a in range(0,len(x)-h,h//2)])+1e-12; top=e.max(); return [i for i in range(6,len(e)-2) if e[i]>top*1e-3 and e[i]>16*e[i-6:i-2].max() and e[i]>=e[i-1]*2],e
def ahead(x,H):                                                 # the 25 ms before each attack, dB under it
    z=sosfilt(AT,x); return np.array([db((pw(z[h*220-1100:h*220-110])+1e-12)/(pw(z[h*220:h*220+441])+1e-12)) for h in H if 1200<h*220<len(z)-500])
def ideal(x,h,st):                                              # the same attack, played at the new pitch as a sampler would (dB)
    q=2**(st/12); a=h*220; t=a-1323+np.arange(3528); u=a+(t-a)*q; u=np.clip(u,0,len(x)-2); i=u.astype(int); y=x[i]+(u-i)*(x[i+1]-x[i])
    f=lambda z:max(pw(sosfilt(AT,z)[1323+k:1323+k+441]) for k in(0,220)); return float(db(f(y)/(f(x[np.clip(t,0,len(x)-1)])+1e-12)))
def clicks(x,y):
    a,b=sosfilt(HP,x),sosfilt(HP,y); n=min(len(a),len(b))//44; a=(a[:n*44].reshape(n,44)**2).mean(1); b=(b[:n*44].reshape(n,44)**2).mean(1)
    loc=np.array([a[max(0,i-20):i+21].max() for i in range(n)])+1e-9; return float((b>16*loc).sum())/(len(x)/fs)
def one(p):
    t0=time.time(); name=os.path.basename(p)[:-4]; x=rd(p); n=12*fs
    if len(x)>n:
        c=np.concatenate([[0],np.cumsum(x**2)]); s=np.arange(0,len(x)-n,fs//4); a=int(s[np.argmax(c[s+n]-c[s])]); x=x[a:a+n]
    if pw(x)<1e-9: return name,None
    x=x*min(1.,.9/np.abs(x).max()); r={}
    with tempfile.TemporaryDirectory() as d:
        i=d+'/i.wav'; o=d+'/o.wav'; wavfile.write(i,fs,x.astype(np.float32)); run=lambda *a:subprocess.run([A.cli,i,'--model',A.model,'--detector',A.detector,*A.args.split(),*a],capture_output=True)
        os.mkdir(d+'/s'); run('--json',d+'/n.json','--solo-all',d+'/s','--out',o)
        N=json.load(open(d+'/n.json'))['notes']; act=[k for k,q in enumerate(N) if q['active']]; y=rd(o)[:len(x)]
        tot=np.zeros(len(x))
        for q in glob.glob(d+'/s/*.wav'): z=rd(q); m=min(len(z),len(tot)); tot[:m]+=z[:m]
        r.update(notes=len(act),held=float(db(pw(tot)/pw(x))),null=float(db(pw(y-x[:len(y)])/pw(x)))); S=tonal(x); H,e=hits(x); r['nhits']=len(H)
        r['midi']=[round(float(69+12*np.log2(np.median(N[k]['f0'])/440)),1) for k in act]
        for st in [float(v) for v in A.shifts.split(',')] if act else []:
            run(*sum([['--edit',f'{k}:{st}'] for k in act],[]),'--take-background','--out',o); y=rd(o)[:len(x)]; c,old=moved(S,tonal(y),st); _,g=hits(y)
            at=[float(db(max(g[h:h+2])/max(e[h:h+2])))-ideal(x,h,st) for h in H if h+2<min(len(e),len(g))]
            r[str(int(st))]=dict(cents=c,old=old,level=float(db(pw(y)/pw(x))),peak=20*float(np.log10(np.abs(y).max()/np.abs(x).max())),hit=float(np.median(at)) if at else None,hit10=float(np.percentile(at,10)) if at else None,smear=float(np.median(ahead(y,H)-ahead(x,H))) if at and len(y)==len(x) else None,clicks=clicks(x,y))
    r['secs']=time.time()-t0; return name,r
if __name__=='__main__':
    files=[f for f in sorted(glob.glob(A.dir+'/*.wav')) if not A.only or os.path.basename(f)[:-4] in A.only.split(',')]; res={}
    with ThreadPoolExecutor(A.jobs) as ex:
        for name,r in ex.map(one,files): res[name]=r; print(name,'silent' if r is None else f"{r['notes']} notes",flush=True)
    json.dump(res,open(A.out,'w'))
