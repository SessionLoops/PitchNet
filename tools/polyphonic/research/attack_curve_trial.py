import sys; sys.path.insert(0,'/tmp/att')
from atk import *
import soundfile as sf
def split(x,edges):   # complementary zero-phase bands
    N=len(x); X=np.fft.rfft(x); f=np.arange(len(X))*FS/N; low=[]
    for e in edges: low.append(np.clip(.5-.5*np.sin(np.pi*np.clip(np.log2(np.maximum(f,1)/e)/.7,-.5,.5)),0,1))
    L=[low[0]]+[low[i]-low[i-1] for i in range(1,len(edges))]+[1-low[-1]]
    return [np.fft.irfft(X*h,N) for h in L]
def smooth(e,w):
    k=np.hanning(w+2)[1:-1]; k/=k.sum(); return np.convolve(e,k,'same')
def impose(x,y,st,on,edges=(160,500,1200,3000,7000),ms=(6,3,2,1.5,1.2,1.2),lim=9,pre=12,full=25,tail=60,amount=1.):
    r=2**(st/12); n=len(x); y=y[:n]; X=split(x,edges); Y=split(y,[e*r for e in edges]); w=np.zeros(n)
    for t in on:
        a=np.arange(n)[max(0,t-int(pre*44.1)-132):t+int(tail*44.1)]; d=(a-t)/44.1
        v=np.clip((d+pre+3)/3,0,1)*np.where(d<full,1,.5+.5*np.cos(np.pi*np.clip((d-full)/(tail-full),0,1))); w[a]=np.maximum(w[a],v)
    out=np.zeros(n)
    for b,(p,q) in enumerate(zip(X,Y)):
        W=int(ms[b]*44.1); ep=smooth(p**2,W); eq=smooth(q**2,W); L=int(.15*FS); lp=smooth(p**2,L)+1e-12; lq=smooth(q**2,L)+1e-12  # relative to the band's own local level: tone stays
        fl=1e-4; g=5*np.log10((ep/lp+fl)/(eq/lq+fl)*1); g=np.clip(g*2,-lim*2,lim)*amount*w; out+=q*10**(smooth(g,max(3,W//2))/20)
    return out
if __name__=='__main__':
    import json
    for c in ('1_Body_-_Acoustic','1_Body_-_Acoustic_2','1_Body_-_Electric','1_Body_-_Bass'):
        x=sf.read(f'/tmp/m/fb/{c}_-_0_original.wav',always_2d=True)[0].mean(1); on=hits(x)
        for i,nm in ((0,'as heard'),(1,'more cuts')):
            y=sf.read(f'/tmp/att/t_{i}_{c}_-3.wav',always_2d=True)[0].mean(1)[:len(x)]
            for t,z in ((nm,y),(nm+' + curve',impose(x,y,-3,on))):
                q=shape(x,z,-3,on); print(f'{c[9:]:12s}{t:20s} '+' | '.join(f"{b}: jump {q[b][0]:+4.1f} steep {q[b][1]:+4.1f} first {q[b][2]:+4.1f}" for b in q))
