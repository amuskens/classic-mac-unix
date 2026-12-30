#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Print one window of an m68kwake trace as entries, RTEs and runs of
kernel functions: sequence.py TRACE VMLINUX INDEX. Counts only."""
import struct,sys,bisect,subprocess
tr,vml,which=sys.argv[1],sys.argv[2],int(sys.argv[3])
syms=[]
for l in subprocess.run(["m68k-elf-nm","-n",vml],capture_output=True,text=True).stdout.splitlines():
    p=l.split()
    if len(p)==3 and p[1] in "tTwW": syms.append((int(p[0],16),p[2]))
sa=[a for a,_ in syms]
def sym(pc):
    i=bisect.bisect_right(sa,pc)-1; return syms[i][1] if i>=0 else "?"
f=open(tr,"rb"); k=0
while True:
    h=f.read(8)
    if len(h)<8: break
    kind,n=struct.unpack("=II",h); r=struct.unpack(f"={2*n}I",f.read(8*n))
    if kind!=1: continue
    if k==which:
        last=None; cnt=0; ucnt=0
        for i in range(0,len(r),2):
            a,b=r[i],r[i+1]; t=b>>28
            if t==1:
                s=(b>>24)&1
                if s:
                    fn=sym(a)
                    if fn!=last:
                        if last: print(f"   {cnt:5d} {last}")
                        last=fn; cnt=0
                    cnt+=1
                else: ucnt+=1
            elif t==3: print(f"ENTRY vec {a} oldsr {b&0xffff:04x} (user ins so far {ucnt})")
            elif t==4: 
                if last: print(f"   {cnt:5d} {last}"); last=None; cnt=0
                print(f"RTE to user pc {a:08x}")
        break
    k+=1
