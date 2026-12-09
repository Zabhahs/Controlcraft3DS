import numpy as np, wave
SR=44100; DUR=33.0; N=int(SR*DUR)
mix=np.zeros(N)
def note(f): return 440*2**((f-69)/12)
def add(t0,sig,g=1.0):
    i=int(t0*SR); j=min(N,i+len(sig)); mix[i:j]+=g*sig[:j-i]
def env(n,a=.005,r=.1):
    t=np.arange(n)/SR; e=np.minimum(1,t/a)*np.exp(-t/r); return e
def sq(f,d,duty=.5):
    t=np.arange(int(d*SR))/SR; return np.where((t*f)%1<duty,1.,-1.)
def tri(f,d):
    t=np.arange(int(d*SR))/SR; return 2*np.abs(2*((t*f)%1)-1)-1
BPM=120; B=60/BPM
prog=[(48,[60,64,67]),(45,[57,60,64]),(41,[57,60,65]),(43,[59,62,67])]  # C Am F G
start=1.0
for bar in range(16):
    t0=start+bar*4*B
    if t0>31.5: break
    root,ch=prog[bar%4]
    for b in range(8):  # bass eighths
        f=note(root+(12 if b%2 else 0)); d=B/2
        add(t0+b*d, sq(f,d*.9,.25)*env(int(d*.9*SR),.003,.12), .10)
    for s in range(16):  # arp sixteenths
        f=note(ch[s%3]+12); d=B/4
        add(t0+s*d, sq(f,d*.8,.5)*env(int(d*.8*SR),.002,.05), .045 if bar>=1 else .0)
    for b in range(4):  # kick + hat
        k=int(.18*SR); tt=np.arange(k)/SR
        add(t0+b*B, np.sin(2*np.pi*(50+120*np.exp(-tt*30))*tt)*np.exp(-tt*14), .35)
        h=int(.04*SR); add(t0+b*B+B/2, np.random.randn(h)*np.exp(-np.arange(h)/SR*90), .05)
        if b in (1,3): s_=int(.12*SR); add(t0+b*B, np.random.randn(s_)*np.exp(-np.arange(s_)/SR*25), .10)
def blip(t,f,g=.18,d=.08): add(t, sq(f,d,.5)*env(int(d*SR),.001,.03), g)
def chime(t):
    for i,m in enumerate([72,76,79,84]): blip(t+i*.07,note(m),.14,.18)
for tt in [7.3,8.5,20.1,22.15,23.75,24.5]: blip(tt,1400,.12,.05)            # stylus taps
for tt in [21.6,23.0]: blip(tt,600,.12,.06)                                   # drops
for i in range(8): blip(9.9+i*.76, note(76+(i%4)*2), .15, .09)               # button -> action
chime(4.9)
for tt in [27.95,28.65,29.35]:
    k=int(.25*SR); x=np.arange(k)/SR; add(tt, np.sin(2*np.pi*(180-120*x)*x)*np.exp(-x*12), .35)
chime(30.5)
# fade in/out
fi=int(.3*SR); mix[:fi]*=np.linspace(0,1,fi)
fo=int(2.0*SR); mix[-fo:]*=np.linspace(1,0,fo)
mix=mix/np.max(np.abs(mix))*.85
pcm=(mix*32767).astype(np.int16)
w=wave.open('music.wav','wb'); w.setnchannels(1); w.setsampwidth(2); w.setframerate(SR); w.writeframes(pcm.tobytes()); w.close()
