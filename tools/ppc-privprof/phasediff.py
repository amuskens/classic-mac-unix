#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Profile of the interval between two privprof site dumps.

usage: phasediff.py PREFIX.sites.A PREFIX.sites.B [top-N]

Prints guest instruction rate, supervisor privileged instructions by class
and by site, exceptions by vector, top exception sites and the busiest
supervisor translation blocks for the time between the two dumps. Choose
the dumps from the phases of the run (idle, benchmark, ...); `rates.py`
shows which dump times fit.
"""
import sys
def load(fn):
    P={};B={};E={};hdr=open(fn).readline().split()
    for l in open(fn):
        w=l.split()
        if w[0]=='P': P[(w[1],w[2],w[3],w[4])]=int(w[5])
        elif w[0]=='B': B[(w[1],w[2])]=int(w[3])
        elif w[0]=='E': E[(w[1],w[2],w[3])]=int(w[4])
    return float(hdr[2]),int(hdr[4])+int(hdr[6]),int(hdr[4]),P,B,E
t0,i0,s0,P0,B0,E0=load(sys.argv[1]); t1,i1,s1,P1,B1,E1=load(sys.argv[2])
dt=t1-t0; di=i1-i0; ntop=int(sys.argv[3]) if len(sys.argv)>3 else 40
print('dt %.1f s, guest insns %.3g (%.1f M/s), supervisor insns %.3g (%.1f%%)'%(dt,di,di/dt/1e6,s1-s0,100*(s1-s0)/di))
d={k:v-P0.get(k,0) for k,v in P1.items() if v-P0.get(k,0)>0}
tot=sum(v for k,v in d.items() if k[2]=='s')
totu=sum(v for k,v in d.items() if k[2]=='u')
print('supervisor priv insns: %d = %.0f/s = %.1f per M guest insns; user-mode priv-class: %d (%.0f/s)'%(tot,tot/dt,tot/di*1e6,totu,totu/dt))
cl={}
for k,v in d.items(): cl[(k[2],k[3])]=cl.get((k[2],k[3]),0)+v
print('-- by class')
for k,v in sorted(cl.items(),key=lambda x:-x[1])[:40]: print('  %s %-18s %10d %9.0f/s %8.2f/Minsn %5.1f%%'%(k[0],k[1],v,v/dt,v/di*1e6,100*v/max(tot,1) if k[0]=='s' else 0))
print('-- top sites')
for k,v in sorted(d.items(),key=lambda x:-x[1])[:ntop]: print('  %s %s %s %-16s %10d %9.0f/s %7.2f%%'%(k[0],k[1],k[2],k[3],v,v/dt,100*v/max(tot,1)))
e={k:v-E0.get(k,0) for k,v in E1.items() if v-E0.get(k,0)>0}
ev={}
for k,v in e.items(): ev[(k[0],k[1])]=ev.get((k[0],k[1]),0)+v
print('-- exceptions (selected vectors) by vector/from-mode')
for k,v in sorted(ev.items(),key=lambda x:-x[1]): print('  %s %s %9d %8.0f/s'%(k[0],k[1],v,v/dt))
print('-- top exception sites')
for k,v in sorted(e.items(),key=lambda x:-x[1])[:15]: print('  %s %s %s %9d %8.0f/s'%(k[0],k[1],k[2],v,v/dt))
b={k:(v-B0.get(k,0))*int(k[1]) for k,v in B1.items() if v-B0.get(k,0)>0}
tb=sum(b.values())
print('-- top supervisor TBs by insns executed (total sup insns via TB cb %d = %.0f/s)'%(tb,tb/dt))
for k,v in sorted(b.items(),key=lambda x:-x[1])[:ntop]: print('  %s n=%s %10d %5.1f%%'%(k[0],k[1],v,100*v/tb))
