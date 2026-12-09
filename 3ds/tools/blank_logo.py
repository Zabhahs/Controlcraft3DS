import sys,struct
def lz11_dec(d):
    assert d[0]==0x11
    n=d[1]|d[2]<<8|d[3]<<16; o=bytearray(); p=4
    while len(o)<n:
        fl=d[p]; p+=1
        for b in range(8):
            if len(o)>=n: break
            if fl&(0x80>>b):
                t=d[p]>>4
                if t==0:
                    ln=((d[p]&0xF)<<4|d[p+1]>>4)+0x11; disp=((d[p+1]&0xF)<<8|d[p+2])+1; p+=3
                elif t==1:
                    ln=((d[p]&0xF)<<12|d[p+1]<<4|d[p+2]>>4)+0x111; disp=((d[p+2]&0xF)<<8|d[p+3])+1; p+=4
                else:
                    ln=t+1; disp=((d[p]&0xF)<<8|d[p+1])+1; p+=2
                for _ in range(ln): o.append(o[-disp])
            else:
                o.append(d[p]); p+=1
    return bytes(o),p
def lz11_enc(d):
    out=bytearray([0x11,len(d)&255,len(d)>>8&255,len(d)>>16&255]); i=0; n=len(d)
    while i<n:
        fp=len(out); out.append(0)
        for b in range(8):
            if i>=n: break
            best=0;bd=0
            lo=max(0,i-0x1000)
            mx=min(n-i,0x110)
            if mx>=3:
                j=i-1
                while j>=lo:
                    if d[j]==d[i]:
                        k=1
                        while k<mx and d[j+k]==d[i+k]: k+=1
                        if k>best: best=k;bd=i-j
                        if k==mx: break
                    j-=1
            if best>=3:
                out[fp]|=0x80>>b; disp=bd-1
                if best<=0x10:
                    out+=bytes([(best-1)<<4|disp>>8,disp&255])
                else:
                    v=best-0x11; out+=bytes([v>>4,(v&0xF)<<4|disp>>8,disp&255])
                i+=best
            else:
                out.append(d[i]); i+=1
    return bytes(out)
raw=open(sys.argv[1],'rb').read()
dec,used=lz11_dec(raw)
print('compressed used',used,'of',len(raw),'decompressed',len(dec)); print('tail after lz',raw[used:used+16].hex(), 'nonzero tail bytes',sum(1 for x in raw[used:] if x))
assert dec[:4]==b'darc'
bom,hl,ver,fsz,toff,tlen,doff=struct.unpack_from('<HHIIIII',dec,4)
print('darc',hex(fsz),hex(toff),hex(tlen),hex(doff))
root=struct.unpack_from('<III',dec,toff); cnt=root[2]; names=toff+cnt*12
def name(o):
    s=b''; p=names+o
    while dec[p:p+2]!=b'\0\0': s+=dec[p:p+2]; p+=2
    return s.decode('utf-16le')
out=bytearray(dec)
for i in range(cnt):
    no,off,ln=struct.unpack_from('<III',dec,toff+i*12)
    isdir=no>>24; nm=name(no&0xFFFFFF)
    print(i,'dir' if isdir else 'file',nm,hex(off),ln, dec[off:off+4] if not isdir else '')
    if not isdir and nm.endswith('.bclim'):
        f=dec[off:off+ln]
        # footer: CLIM header (0x14) + imag (0x10) + u32 datasize at end
        ci=f.rfind(b'CLIM'); w,h,fmt=struct.unpack_from('<HHI',f,ci+0x14+8); ds=struct.unpack_from('<I',f,ci+0x24)[0]
        print('   CLIM at',ci,'w,h,fmt',w,h,fmt,'datasize',ds)
        if len(sys.argv)>2:
            for k in range(off,off+ds): out[k]=0
if len(sys.argv)>2:
    assert lz11_dec(lz11_enc(bytes(out)))[0]==bytes(out)
    c=lz11_enc(bytes(out)); print('new compressed',len(c))
    tail=raw[used:]
    res=c+tail
    assert len(res)<=0x2000
    res=res+b'\0'*(0x2000-len(res))
    open(sys.argv[2],'wb').write(res)
