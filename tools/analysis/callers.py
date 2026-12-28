import struct,sys
b=open(sys.argv[1],'rb').read();base=0x80001000
tg={int(x,16) for x in sys.argv[2:]}
for lo,hi in((0x80002000,0x80393478),(0x804b7000,0x811ac000)):
    for va in range(lo,hi,2):
        h1,h2=struct.unpack_from('<HH',b,va-base)
        if h1&0xf800==0xf000 and h2&0xc000==0xc000:
            s=h1>>10&1;i1=~((h2>>13&1)^s)&1;i2=~((h2>>11&1)^s)&1
            o=(-s<<24)|i1<<23|i2<<22|(h1&0x3ff)<<12|(h2&0x7ff)<<1
            t=(va+4+o)&0xffffffff
            if not h2&0x1000:t&=~3
            if t in tg: print(hex(t),'<-',hex(va),'T')
        if va%4==0:
            w=struct.unpack_from('<I',b,va-base)[0]
            if w>>24 in(0xeb,0xea,0xfa,0xfb):
                o=(w&0xffffff)-((w&0x800000)<<1)
                t=(va+8+o*4+((w>>24&1)*2 if w>>28==15 else 0))&0xffffffff
                if t in tg: print(hex(t),'<-',hex(va),'A')
