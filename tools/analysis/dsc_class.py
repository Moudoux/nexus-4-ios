"""Methods of an Objective-C class in the 32-bit dyld cache: dsc_class.py CACHE CLASS"""
import mmap, struct, sys
f=open(sys.argv[1],'rb'); b=mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ)
mo,mc=struct.unpack_from('<II',b,16)
maps=[struct.unpack_from('<QQQ',b,mo+32*i) for i in range(mc)]
def off(v):
    for a,s,o in maps:
        if a<=v<a+s: return v-a+o
def va(o):
    for a,s,f0 in maps:
        if f0<=o<f0+s: return o-f0+a
def w(v): return struct.unpack_from('<I',b,off(v))[0]
def s(v):
    o=off(v); return b[o:b.find(b'\0',o)].decode('latin1')
name=sys.argv[2].encode(); at=-1; seen=set()
while (at:=b.find(b'\0'+name+b'\0',at+1))>=0:
    key=struct.pack('<I',va(at+1)); a,sz,o=maps[1]; p=o
    while (p:=b.find(key,p,o+sz))>=0:
        ro=va(p)-16               # class_ro: flags,start,size,ivarlayout,name,methods
        try:
            m=w(ro+20)
            if p%4==0 and ro not in seen and m and off(m) is not None and (w(m)&~3)==12 and w(m+4)<500:
                seen.add(ro); print('ro',hex(ro),'flags',w(ro),'methods',w(m+4))
                for i in range(w(m+4)):
                    q=m+8+12*i; print(hex(w(q+8)),s(w(q)))
        except (TypeError,struct.error): pass
        p+=1
