"""The averaged shape of a recording's attacks, before and after a move: how far each band jumps, how steeply, and how much sounds
in the first 9 ms (dB against the recording; 0 is the same). shape(x, y, semitones, hits(x)); `hits` runs a small program around
polyphonic::findHits that prints "sample strength" per hit: set HITS to it. It found what evaluate_strums.py's mean error had not: the owner
heard dull attacks, and the basses had lost 7 dB of steepness above 2 kHz.
"""
import numpy as np, soundfile as sf, subprocess, os
from scipy.signal import butter, sosfiltfilt
FS=44100
def hits(x,thr=7):
    f=f'/tmp/h{os.urandom(6).hex()}.f32'; x.astype('<f4').tofile(f); o=[l.split() for l in subprocess.run([os.environ['HITS'],f],capture_output=True,text=True).stdout.split('\n') if l]; os.remove(f)
    h=[(int(a),float(b)) for a,b in o if float(b)>=thr and int(a)>1500]; k=[]
    for a,b in h:
        if k and a-k[-1]<2200: continue
        k.append(a)
    return [a for a in k if a<len(x)-4000]
def env(x,lo,hi):
    s=butter(3,[lo,min(hi,20000)],'band',fs=FS,output='sos'); e=sosfiltfilt(s,x)**2; m=len(e)//44; return e[:m*44].reshape(m,44).mean(1)
def shape(x,y,st,on):
    r=2**(st/12); out={}
    for nm,lo,hi in (('low',60,300),('mid',400,1500),('high',2000,7000)):
        a,b=env(x,lo,hi),env(y,lo*r,hi*r); n=min(len(a),len(b)); a,b=a[:n],b[:n]; b=b*a.sum()/b.sum(); J=[];S=[];P=[]
        for t in on:
            i=t//44
            if i+45>=n: continue
            wa,wb=a[i-12:i+45],b[i-12:i+45]; f=wa.max()*1e-3; da,db=10*np.log10(wa+f),10*np.log10(wb+f)
            # the jump: level 0-10 ms after against 12-3 ms before
            j=lambda w:10*np.log10((w[12:24].max()+f)/(w[0:9].mean()+f)); J.append(j(wb)-j(wa)); 
            s=lambda w:np.max(np.diff(10*np.log10(np.convolve(w+f,np.ones(2)/2,'valid')),2)) if 0 else np.max(10*np.log10((w[11:30]+f)/(w[8:27]+f))); S.append(s(wb)-s(wa))
            P.append(10*np.log10(wb[11:20].sum()/wa[11:20].sum()))
        out[nm]=(np.mean(J),np.mean(S),np.mean(P))
    return out
