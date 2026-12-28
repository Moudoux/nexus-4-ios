"""Annotated Thumb code from the dyld cache: dsc_dis.py CACHE START SIZE"""
import mmap,re,struct,subprocess,sys,tempfile
f=open(sys.argv[1],'rb'); b=mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ)
mo,mc=struct.unpack_from('<II',b,16); maps=[struct.unpack_from('<QQQ',b,mo+32*i) for i in range(mc)]
def off(v):
    for a,s,o in maps:
        if a<=v<a+s: return v-a+o
def w(v):
    o=off(v); return struct.unpack_from('<I',b,o)[0] if o is not None else 0
def t(v):
    o=off(v)
    if o is None or not v: return None
    s=b[o:b.find(b'\0',o)][:120]
    return s.decode() if len(s)>1 and all(31<c<127 for c in s) else None
st,n=int(sys.argv[2],16)&~1,int(sys.argv[3],16); o=off(st)
tmp=tempfile.NamedTemporaryFile(); tmp.write(b[o:o+n]); tmp.flush()
out=subprocess.run(['arm-none-eabi-objdump','-D','-b','binary','-m','arm','-M','force-thumb',f'--adjust-vma={st:#x}',tmp.name],capture_output=True,text=True).stdout
val={}
for l in out.splitlines():
    c=l.split('\t')
    if len(c)<3: continue
    pc=int(c[0].strip(' :'),16); ins=c[2]; a=c[3].split('@')[0].strip() if len(c)>3 else ''; note=''
    if ins=='movw' and (m:=re.match(r'(\w+), #(\d+)',a)): val[m[1]]=int(m[2])
    elif ins=='movt' and (m:=re.match(r'(\w+), #(\d+)',a)): val[m[1]]=val.get(m[1],0)&0xffff|int(m[2])<<16
    elif ins=='add' and a.endswith(', pc') and a.split(',')[0] in val:
        x=(val.pop(a.split(',')[0])+pc+4)&0xffffffff; note=f"{x:#x} {t(x) or t(w(x)) or t(w(x+8)) or ''}"
    print(hex(pc),ins,a,'   ;'+note if note else '')
