# list strings/pointers referenced by Thumb movw/movt/add-pc in a range
import struct,sys
b=open(sys.argv[1],'rb').read();base=0x80001000
def i16(h1,h2): return (h1&0xf)<<12|(h1>>10&1)<<11|(h2>>12&7)<<8|(h2&0xff)
va,hi=int(sys.argv[2],16),int(sys.argv[3],16);r={}
while va<hi:
    h1,h2=struct.unpack_from('<HH',b,va-base);L=4 if h1>>11 in(0x1d,0x1e,0x1f) else 2
    if L==4 and h1&0xfbf0==0xf240 and not h2&0x8000:r[h2>>8&15]=i16(h1,h2)
    elif L==4 and h1&0xfbf0==0xf2c0 and not h2&0x8000:
        d=h2>>8&15;r[d]=r.get(d,0)&0xffff|i16(h1,h2)<<16
    elif L==4 and h1&0xf800==0xf000 and h2&0xd000 in(0xd000,0xc000):
        s=h1>>10&1;i1=~((h2>>13&1)^s)&1;i2=~((h2>>11&1)^s)&1
        o=(-s<<24)|i1<<23|i2<<22|(h1&0x3ff)<<12|(h2&0x7ff)<<1
        t=(va+4+o)&0xffffffff
        print(hex(va),'call',hex(t if h2&0x1000 else t&~3))
    elif L==2 and h1&0xff78==0x4478:
        d=(h1&7)|(h1>>4&8)
        if d in r:
            a=(r.pop(d)+va+4)&0xffffffff;o=a-base;s=b''
            if 0<=o<len(b): s=b[o:o+60].split(b'\0')[0]
            print(hex(va),'r%d'%d,hex(a),s.decode() if len(s)>2 and all(31<c<127 or c==10 for c in s) else '')
    va+=L
