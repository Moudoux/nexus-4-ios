import struct,sys
d=open(sys.argv[1],'rb').read();want=sys.argv[2:]
def w(o,p):
    n,c=struct.unpack_from('<II',d,o);o+=8;pr={}
    for _ in range(n):
        k=d[o:o+32].split(b'\0')[0].decode();l=struct.unpack_from('<I',d,o+32)[0];r=l&0x7fffffff
        pr[k]=(l,d[o+36:o+36+r]);o+=36+(r+3&~3)
    nm=pr.get('name',(0,b'?'))[1].split(b'\0')[0].decode();q=p+'/'+nm
    if not want: print(q,'children',c)
    elif any(q.endswith(x) for x in want):
        print(q)
        for k,(l,v) in pr.items():
            s=v.rstrip(b'\0');t=repr(s.decode()) if s and all(32<=x<127 for x in s) else ' '.join(f'{x:08x}' for x in struct.unpack(f'<{len(v)//4}I',v[:len(v)//4*4])) if len(v)<=96 else f'<{len(v)} bytes>'
            print('   ',k,'(placeholder)' if l>>31 else '',t)
    for _ in range(c): o=w(o,q)
    return o
w(0,'')
