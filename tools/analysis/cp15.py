# every aligned word in executable code that is an ARM mcr/mrc p15; and thumb2 variants (halfword aligned)
import struct,sys,collections
b=open(sys.argv[1],'rb').read();base=0x80001000
rng=[(0x80002000,0x80393478),(0x8045c000,0x8045cce0),(0x804b7000,0x811ac000)]
out=collections.defaultdict(list)
def rec(w,va,k):
    L=(w>>20)&1;o1=(w>>21)&7;n=(w>>16)&15;rt=(w>>12)&15;cp=(w>>8)&15;o2=(w>>5)&7;m=w&15
    if cp!=15 or not w&0x10 or rt==15 and not L: return
    out[(k,'mrc' if L else 'mcr',o1,n,m,o2)].append((va,rt))
for lo,hi in rng:
    for va in range(lo,hi,2):
        o=va-base
        if va%4==0:
            w=struct.unpack_from('<I',b,o)[0]
            if w&0xff000f10==0xee000f10: rec(w,va,'A')
        h1,h2=struct.unpack_from('<HH',b,o)
        if h1&0xff00==0xee00 and h2&0xf10==0xf10: rec(h1<<16|h2,va,'T')
for k,v in sorted(out.items(),key=lambda x:(x[0][0],x[0][3],x[0][4],x[0][2],x[0][5])):
    print(k[0],k[1],f'p15,{k[2]},rX,c{k[3]},c{k[4]},{k[5]}',len(v),' '.join(hex(a) for a,_ in v[:14]))
