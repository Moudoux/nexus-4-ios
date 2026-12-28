"""Thumb code of an iOS program with selectors, strings and stubs named: the functions that use a string or selector, or a range.

    app_dis.py PROGRAM STRING...
    app_dis.py PROGRAM @START SIZE
"""
import re, struct, subprocess, sys, tempfile
b=open(sys.argv[1],'rb').read(); segs=[]; secs={}; at=28; sym=None; ind=None
for _ in range(struct.unpack_from('<I',b,16)[0]):
    c,n=struct.unpack_from('<II',b,at)
    if c==1:
        va,vs,fo,fs=struct.unpack_from('<4I',b,at+24); segs.append((va,vs,fo))
        for i in range(struct.unpack_from('<I',b,at+48)[0]):
            q=at+56+68*i; secs[b[q:q+16].rstrip(b'\0').decode()]=struct.unpack_from('<9I',b,q+32)
    if c==2: sym=struct.unpack_from('<4I',b,at+8)
    if c==11: ind=struct.unpack_from('<II',b,at+56)
    at+=n
def off(v):
    for va,vs,fo in segs:
        if va<=v<va+vs: return v-va+fo
def word(v):
    o=off(v); return struct.unpack_from('<I',b,o)[0] if o is not None and o+4<=len(b) else 0
def text(v):
    o=off(v)
    if not v or o is None: return None
    s=b[o:b.find(b'\0',o)]
    return s.decode() if 1<len(s)<160 and all(31<c<127 for c in s) else None
def name(i):
    n=struct.unpack_from('<I',b,sym[0]+12*i)[0]; return b[sym[2]+n:b.find(b'\0',sym[2]+n)].decode()
ptr={}
for s,(va,size,fo,al,ro,nr,fl,r1,r2) in secs.items():
    t=fl&255
    if t in(6,7,8):
        st=r2 if t==8 else 4
        for i in range(size//st):
            k,=struct.unpack_from('<I',b,ind[0]+4*(r1+i))
            if k<0x40000000: ptr[va+i*st]=name(k)
va,size,fo=secs['__text'][:3]
tmp=tempfile.NamedTemporaryFile(); tmp.write(b[fo:fo+size]); tmp.flush()
out=subprocess.run(['arm-none-eabi-objdump','-D','-b','binary','-m','arm','-M','force-thumb',f'--adjust-vma={va:#x}',tmp.name],capture_output=True,text=True).stdout
val={}; L=[]
for l in out.splitlines():
    f=l.split('\t')
    if len(f)<3: continue
    pc=int(f[0].strip(' :'),16); ins=f[2]; a=(f[3].split('@')[0].strip() if len(f)>3 else ''); note=''
    if ins=='movw' and (m:=re.match(r'(\w+), #(\d+)',a)): val[m[1]]=int(m[2])
    elif ins=='movt' and (m:=re.match(r'(\w+), #(\d+)',a)): val[m[1]]=val.get(m[1],0)&0xffff|int(m[2])<<16
    elif ins=='add' and a.endswith(', pc') and a.split(',')[0] in val:
        x=(val.pop(a.split(',')[0])+pc+4)&0xffffffff; w=word(x)
        note=f"{x:#x} {ptr.get(x) or text(x) or text(w) or text(word(x+8)) or text(word(w+8)) or ''}"
    elif ins in('bl','blx') and (m:=re.search(r'0x([0-9a-f]+)',a)): note=ptr.get(int(m[1],16),'')
    L.append((pc,ins,a,note))
if sys.argv[2][0]=='@':
    lo=int(sys.argv[2][1:],16); hi=lo+int(sys.argv[3],16)
    show=[(lo,hi)]
else:
    starts=[i for i,x in enumerate(L) if x[1].startswith('push') and 'lr' in x[2]]; show=[]
    for i,x in enumerate(L):
        if any(x[3].split(' ',1)[-1]==s for s in sys.argv[2:]):
            a=max(j for j in starts if j<=i); e=min([j for j in starts if j>i] or [len(L)-1]); r=(L[a][0],L[e][0])
            if r not in show: show.append(r)
for lo,hi in show:
    print('=====',hex(lo))
    for pc,ins,a,note in L:
        if lo<=pc<hi and (note or ins[0]=='b' or ins.startswith(('cb','cmp','pop','it'))): print(hex(pc),ins,a,'  ;'+note if note else '')
