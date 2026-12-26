# Names the functions of the client from the text its own code uses: names.py <libsteamclient.so> <output of the probe> [user friends engine]
import sys,struct,re
f=open(sys.argv[1],'rb').read()
phoff=struct.unpack_from('<Q',f,32)[0]; n=struct.unpack_from('<H',f,56)[0]; segs=[]
for i in range(n):
    t,fl,off,va,pa,fs,ms,al=struct.unpack_from('<IIQQQQQQ',f,phoff+56*i)
    if t==1: segs.append((va,off,fs))
def o(va):
    for v,of,s in segs:
        if v<=va<v+s: return of+va-v
def cstr(va):
    p=o(va)
    if p is None: return None
    e=f.find(b'\0',p,p+200)
    if e<=p: return None
    b=f[p:e]
    return b.decode() if all(32<=c<127 for c in b) and len(b)>3 else None
def strings(va,count=400):
    reg={}; out=[]
    for i in range(count):
        a=va+4*i; w=struct.unpack_from('<I',f,o(a))[0]
        if (w&0x9f000000)==0x90000000:
            imm=((w>>5)&0x7ffff)<<2|((w>>29)&3); imm-= (1<<21) if imm&(1<<20) else 0
            reg[w&31]=(a&~0xfff)+(imm<<12)
        elif (w&0xffc00000)==0x91000000 and ((w>>5)&31) in reg:
            s=cstr(reg[(w>>5)&31]+((w>>10)&0xfff))
            if s: out.append(s)
        if w==0xd65f03c0 and i>3: break
    return out
for l in open(sys.argv[2]):
    m=re.match(r'(\w+)\[(\d+)\] (\w+)',l)
    if m and (len(sys.argv)<4 or m[1] in sys.argv[3:]): print(m[1],m[2],m[3],strings(int(m[3],16))[:4])
