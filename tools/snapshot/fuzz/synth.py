#!/usr/bin/env python3
"""A small synthetic big-endian snapshot that validates (snapshot_format.cpp):
a second fuzzer seed with ExtFS items and an open fork, which a snapshot
taken at a fresh Finder may not have.   synth.py OUT.msnap"""
import struct, zlib, sys
E='>'
def u8(x): return struct.pack(E+'B',x)
def u16(x): return struct.pack(E+'H',x)
def u32(x): return struct.pack(E+'I',x)
def u64(x): return struct.pack(E+'Q',x)
def st(s): s=s.encode(); return u32(len(s))+s
RAM=4<<20; RAML=RAM+0x100000
ch=[]
ch.append(('CPU ', u32(0x3f0000)+u16(0x2000)+u32(0)+u32(0x3e0000)+b'\0'*108+b'\0'*70))
ch.append(('IRQF', u32(1)))
ch.append(('BIND', st("rom=x\n")))
ch.append(('XPRM', b'\0'*256))
ch.append(('SCRA', u32(0x60000000)+b'\x11'*0x10000))
ch.append(('DISK', u8(1)+u32(1)+u32(8)+u64(0)+u32(1000)+u8(0)+u8(0)+u32(0x1234)))
ch.append(('SONY', u8(0)+u32(0)))
cd=u32(9)+u32(512)+u32(0)+u64(0)+u8(0)+u8(0)+b'\0'*813+u8(0)+u8(0)+u8(0)+u8(0)+u32(0)+u8(0)+u8(0)+u16(0)
ch.append(('CDRM', u8(1)+u32(1)+cd))
ch.append(('TIME', u32(2)+u32(0x5000)+u64(50000000)+u32(0x5100)+u64(2**64-1000)))
adb=u32(10)+u32(20)+u32(10)+u32(20)+b'\0'*6+u8(1)+b'\0'*32+u32(3)+u32(5)+b'\0'*32+u32(1)+u32(2)+b'\0'*6+u8(5)
ch.append(('ADB ', adb))
vid=u8(0x80)+u32(0)+u32(0x70000000)+b'\0'*768+u8(0)*3+u32(0)+u32(0)+u16(0x80)+u32(1)+u16(0x80)+u32(1)+u32(0)+b'\0'*12
ch.append(('VIDE', u32(1)+vid))
x,y,bpr=64,48,64
ch.append(('SCRN', u32(0x70000000)+u32(4096)+u32(x)+u32(y)+u32(8)+u32(bpr)+u32(bpr*y)+b'\x22'*(bpr*y)))
ch.append(('ETHR', u32(0x9000)+u32(1)+u16(0x800)+u32(0x9100)))
items=[(1,0,""),(2,1,"Unix"),(3,2,"a"),(4,3,"Desktop"),(5,2,"b")]
ex=u8(1)+u32(0x8000)+u32(3)+u32(6)+u32(len(items))
for i,p,n in items: ex+=u32(i)+u32(p)+st(n)+b'\0'*32
FCBS=0x2000; FLEN=0x5e
ex+=u32(1)+u32(2+FLEN)+u32(4)+u8(0)+u32(2)
ch.append(('EXTF', ex))
ch.append(('AUDI', u32(0)+u32(0)+u8(0)+b'\0'*20+u32(0xffffffff)+b'\0'*15))
ch.append(('SERD', u8(1)+u8(0)+u8(0)+u8(0)+u8(0)+u32(0)+u32(0)+u8(0)))
ch.append(('UPTM', u64(10**8)))
ident=u64(1000*512)+u64(0)+u32(1)+u32(2)+u32(3)+u32(0)
ch.append(('DSKB', u32(1)+u8(1)+st("/dev/sda")+ident))
ch.append(('FLPB', u32(1)+st("/f.img")+u8(1)+ident))
ch.append(('PTY ', u32(49)))
ch.append(('RTB ', u32(48)+u32(7)+u8(1)))
ch.append(('PVSR', u32(1)+u32(RAML)+u32(1024)+u32(0x12345678)))
state=b''
for t,b in ch:
    state+=t.encode()+u32(len(b))+b+b'\0'*((4-len(b)%4)%4)
ram_off=(4096+len(state)+4095)&~4095
ram=bytearray(RAML)
ram[0x34e:0x352]=u32(FCBS); ram[0x3f6:0x3f8]=u16(FLEN)
ram[FCBS:FCBS+2]=u16(2+FLEN*20)
ram[FCBS+2+FLEN:FCBS+2+FLEN+4]=u32(4)
h=bytearray(b'MBXSNAP2'+u32(2)+u32(160)+u64(1)+u64(0)+u64(4096)+u64(len(state))+u64(ram_off)+u64(RAML)
  +u32(zlib.crc32(state))+u32(0)+u64(0)+u32(0)*3+b'\0'*20+u32(4)+u32(RAM)+u32(10)+b'Finder'.ljust(32,b'\0')+u32(0))
assert len(h)==160
h[156:160]=u32(zlib.crc32(bytes(h)))
f=bytearray(ram_off+RAML); f[0:160]=h; f[4096:4096+len(state)]=state; f[ram_off:]=ram
open(sys.argv[1],'wb').write(f)
