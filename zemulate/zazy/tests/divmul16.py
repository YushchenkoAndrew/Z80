#!/usr/bin/env python3
"""16 bit signed / unsigned *, /, % on variables against Python, at -O0, -O1 (compact runtime), -O2 and -O3.
usage: tests/divmul16.py"""
import os,re,subprocess,sys,shutil,tempfile,random
ROOT=os.path.dirname(os.path.dirname(os.path.abspath(__file__))); asm=os.environ.get("ZAZY_ASM","/home/claude/work/harness/zasm")
work=tempfile.mkdtemp(); shutil.copytree(ROOT+"/tests/fixtures",work,dirs_exist_ok=True)
random.seed(5)
E=[0,1,-1,2,-2,7,-7,10,-10,127,-128,255,256,-256,1000,-1000,32767,-32768,12345,-12345,300,-300]
pairs=[(a,b) for a in E for b in E if b!=0]+[(random.randint(-32768,32767),random.choice([x for x in range(-32768,32768,977) if x])) for _ in range(300)]
pairs=pairs[:700]
n=len(pairs)
def cdiv(a,b):
    q=abs(a)//abs(b); q=q if (a<0)==(b<0) else -q; return q,a-q*b
src=f"int16_t A[{n}] = {{{','.join(map(str,[p[0] for p in pairs]))}}}; int16_t B[{n}] = {{{','.join(map(str,[p[1] for p in pairs]))}}};\nuint16_t Q[{n}]; uint16_t R[{n}]; uint16_t P[{n}]; uint16_t UQ[{n}]; uint16_t UR[{n}];\nvoid main() {{ for (uint16_t i = 0; i < {n}; i++) {{ int16_t a = A[i]; int16_t b = B[i]; Q[i] = a / b; R[i] = a % b; P[i] = a * b; uint16_t ua = a; uint16_t ub = b; UQ[i] = ua / ub; UR[i] = ua % ub; }} }}\n"
for o in ["-O0","-O1","-O2","-O3"]:
    open(work+"/d.zz","w").write(src)
    r=subprocess.run([ROOT+"/zazy","--bare"]+o.split()+["-o",work+"/d.z80",work+"/d.zz"],capture_output=True,text=True)
    if r.returncode: print(r.stderr); sys.exit(1)
    text=open(work+"/d.z80").read()
    bss=0x8000+int(re.search(r"ZZ_BSS EQU ZZ_DATA\+(\d+)",text).group(1))
    def addr(nm):
        m=re.search(r"^%s EQU (ZZ_DATA|ZZ_BSS)\+(\d+)"%nm,text,re.M); return (0x8000 if m.group(1)=="ZZ_DATA" else bss)+int(m.group(2))
    subprocess.run([asm,"d.z80","d.bin","d.sym"],cwd=work,check=True,capture_output=True)
    args=[]
    for nm in "Q R P UQ UR".split(): args+=["--dump","0x%x,%d"%(addr("_"+nm),2*n)]
    r=subprocess.run([ROOT+"/tools/z80run","-m","2000000000"]+args+[work+"/d.bin"],capture_output=True,text=True)
    assert "HALT" in r.stderr, r.stderr[-200:]
    d=[bytes(int(v,16) for v in l.split(":")[1].split()) for l in r.stderr.splitlines() if l.startswith("@")]
    w=lambda b,i:b[2*i]|b[2*i+1]<<8
    bad=0
    for i,(a,b) in enumerate(pairs):
        q,rm=cdiv(a,b)
        exp=[q&0xFFFF,rm&0xFFFF,(a*b)&0xFFFF,((a&0xFFFF)//(b&0xFFFF)),((a&0xFFFF)%(b&0xFFFF))]
        got=[w(x,i) for x in d]
        if got!=exp:
            bad+=1
            if bad<4: print(o,a,b,got,exp)
    print(o,n,"pairs, bad:",bad)
    if bad: sys.exit(1)
