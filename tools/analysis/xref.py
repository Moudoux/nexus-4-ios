# find Thumb movw/movt/add-pc and ARM movw/movt/ldr-pc references to given addresses
import struct,sys
b=open(sys.argv[1],'rb').read();base=0x80001000
tg=[int(x,16) for x in sys.argv[2:]]
lo,hi=0x80002000,0x80393478
r={}
va=lo
def i16(h1,h2): return (h1&0xf)<<12|(h1>>10&1)<<11|(h2>>12&7)<<8|(h2&0xff)
while va<hi:
    h1,h2=struct.unpack_from('<HH',b,va-base)
    L=4 if h1>>11 in(0x1d,0x1e,0x1f) else 2
    if L==4 and h1&0xfbf0==0xf240 and not h2&0x8000: r[h2>>8&15]=[va,i16(h1,h2),None]
    elif L==4 and h1&0xfbf0==0xf2c0 and not h2&0x8000:
        d=h2>>8&15
        if d in r: r[d][1]=r[d][1]&0xffff|i16(h1,h2)<<16
    elif L==2 and h1&0xff78==0x4478:
        d=(h1&7)|(h1>>4&8)
        if d in r and va-r[d][0]<120:
            a=(r[d][1]+va+4)&0xffffffff
            for t in tg:
                if a==t: print(hex(t),'ref thumb',hex(va),'r%d'%d)
            r.pop(d)
    va+=L
for va in range(0x800c3000,0x800ca000,4):
    w=struct.unpack_from('<I',b,va-base)[0]
    if w&0x0ff00000==0x03000000:
        d=w>>12&15;w2=struct.unpack_from('<I',b,va+4-base)[0];w3=struct.unpack_from('<I',b,va+8-base)[0]
        if w2&0x0ff00000==0x03400000 and w3&0x0fff0000==0x079f0000:
            v=((w>>4&0xf000)|w&0xfff)|((w2>>4&0xf000)|w2&0xfff)<<16
            a=(v+va+8+8)&0xffffffff
            p=struct.unpack_from('<I',b,a-base)[0]
            for t in tg:
                if t in(a,p): print(hex(t),'ref arm',hex(va))
