import struct,sys
m=open(sys.argv[1],'rb').read()
off=28;segs=[]
for _ in range(struct.unpack_from('<I',m,16)[0]):
    c,s=struct.unpack_from('<II',m,off)
    if c==1:
        n=m[off+8:off+24].rstrip(b'\0').decode();va,vs,fo,fs=struct.unpack_from('<4I',m,off+24)
        ns=struct.unpack_from('<I',m,off+48)[0]
        print(f'{n:16} va {va:#x} size {vs:#x} file {fo:#x} {fs:#x}')
        for i in range(ns):
            b=off+56+68*i
            sn=m[b:b+16].rstrip(b'\0').decode();a,z=struct.unpack_from('<II',m,b+32)
            print(f'    {sn:16} {a:#x} {z:#x}')
        segs.append((va,vs,fo,fs))
    elif c==5: print('entry',hex(struct.unpack_from('<I',m,off+16+60)[0]))
    off+=s
lo=min(s[0] for s in segs if s[1]);hi=max(s[0]+s[1] for s in segs)
img=bytearray(hi-lo)
for va,vs,fo,fs in segs: img[va-lo:va-lo+min(fs,vs)]=m[fo:fo+min(fs,vs)]
open(sys.argv[2],'wb').write(img);print('base',hex(lo),'end',hex(hi))
