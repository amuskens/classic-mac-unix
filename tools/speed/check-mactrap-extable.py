#!/usr/bin/env python3
"""Check the exception table of the Mac personality's assembly fast
paths in a built kernel: mactrap (patches 0070/0071) and mac_aline, the
Line-A entry (patch 0237), that is everything from mactrap up to
ret_from_fork, the same range as the MacBoxSamples "mactrap" bucket
(arch/m68k/mac/via.c).  The rules are those of the kernel's own uaccess
code (arch/m68k/include/asm/uaccess.h):

  - every MOVES load has an __ex_table entry for its own address;
  - every MOVES store has one for its own address AND one for the address
    of the next instruction (__put_user_asm's "2b"): a 68040 may report a
    store that fails in its write-back buffers with the PC of the
    instruction after it;
  - every fixup lands inside that range;
  - mac_aline, if present, starts on a 16-byte cache line;
  - on a kernel with 68020/030 support (patch 0235), a NOP follows every
    MOVES store: a 68030 runs the instructions after a store while the
    write is on the bus and reports a fault at the first one that has not
    run, so without the NOP the frame's PC can be past both entries.
    The check applies when --sync is given or when any store in the range
    is followed by a NOP; then every store must be.

QEMU and Snow restart the faulting instruction, so this case cannot be
forced in an emulator; this static check is what covers it.

usage: tools/speed/check-mactrap-extable.py [--sync] [out/vmlinux]
Runs m68k-linux-gnu-objdump/nm; outside the build container it re-runs
itself in the apple-linux-build image. Exit 0 = all entries present.
"""
import os, re, shutil, struct, subprocess, sys

args = sys.argv[1:]
want_sync = "--sync" in args
args = [a for a in args if a != "--sync"]
vmlinux = args[0] if args else "out/vmlinux"
OBJDUMP, NM = "m68k-linux-gnu-objdump", "m68k-linux-gnu-nm"

if not shutil.which(OBJDUMP):
    here = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
    rel = os.path.relpath(os.path.abspath(vmlinux), here)
    sys.exit(subprocess.call(["docker", "run", "--rm", "-v", f"{here}:/src", "-w", "/src",
                              "apple-linux-build", "python3",
                              "tools/speed/check-mactrap-extable.py"]
                             + (["--sync"] if want_sync else []) + [rel]))

syms = []
for line in subprocess.check_output([NM, "-n", vmlinux], text=True).splitlines():
    p = line.split()
    if len(p) == 3 and p[1] in "tTwW":
        syms.append((int(p[0], 16), p[2]))
start = next(a for a, n in syms if n == "mactrap")
# mactrap and mac_aline up to ret_from_fork: the same range as the
# MacBoxSamples "mactrap" bucket (arch/m68k/mac/via.c)
end = next(a for a, n in syms if n == "ret_from_fork")
assert end > start, "ret_from_fork does not follow mactrap"
entries = [(a, n) for a, n in syms if start <= a < end]

dis = subprocess.check_output([OBJDUMP, "-d", f"--start-address={start:#x}",
                               f"--stop-address={end:#x}", vmlinux], text=True)
insns = []
for line in dis.splitlines():
    m = re.match(r"\s*([0-9a-f]+):\s+((?:[0-9a-f]{4} )+)\s*(\S+)\s*(.*)", line)
    if m:
        insns.append((int(m.group(1), 16), m.group(3), m.group(4).strip()))

# __ex_table: pairs of absolute addresses (m68k has no relative extable)
with open(vmlinux, "rb") as f:
    elf = f.read()
assert elf[:4] == b"\x7fELF" and elf[4] == 1 and elf[5] == 2, "ELF32 big-endian expected"
shoff, = struct.unpack_from(">I", elf, 0x20)
shentsize, shnum, shstrndx = struct.unpack_from(">HHH", elf, 0x2e)
secs = [struct.unpack_from(">IIIIIIIIII", elf, shoff + i * shentsize) for i in range(shnum)]
strtab = secs[shstrndx]
def name(s):
    o = strtab[4] + s[0]
    return elf[o:elf.index(b"\0", o)].decode()
ext = next(s for s in secs if name(s) == "__ex_table")
table = {}
for o in range(ext[4], ext[4] + ext[5], 8):
    insn, fixup = struct.unpack_from(">II", elf, o)
    if start <= insn < end:
        table[insn] = fixup

def is_store(op, args):
    if not op.startswith("moves"):
        return False
    src, dst = [x.strip() for x in args.split(",", 1)]
    return "@" in dst and "@" not in src

stores = [i for i, (a, op, ar) in enumerate(insns) if is_store(op, ar)]
synced = [i for i in stores if i + 1 < len(insns) and insns[i + 1][1] == "nop"]
sync = want_sync or bool(synced)

bad = 0
nload = nstore = 0
for a, n in entries:
    if n == "mac_aline" and a % 16:
        print(f"BAD      mac_aline at {a:#x}: not on a 16-byte line")
        bad += 1
for i, (addr, op, args) in enumerate(insns):
    if not op.startswith("moves"):
        continue
    store = is_store(op, args)
    if store and sync and i not in synced:
        print(f"NO NOP   {addr:#x} {op} {args}: next insn is {insns[i + 1][1]}, not nop")
        bad += 1
    need = [addr] + ([insns[i + 1][0]] if store else [])
    if store:
        nstore += 1
    else:
        nload += 1
    for a in need:
        f = table.get(a)
        what = "store" if store else "load"
        where = "itself" if a == addr else f"next insn {a:#x}"
        if f is None:
            print(f"MISSING  {addr:#x} {op} {args} ({what}): no entry for {where}")
            bad += 1
        elif not (start <= f < end):
            print(f"BAD      {addr:#x} {op} {args}: fixup {f:#x} outside mactrap..ret_from_fork")
            bad += 1
        else:
            print(f"ok       {addr:#x} {op:7} {args:28} {what:5} {where:18} -> {f:#x}")
print("entries: " + ", ".join(f"{n} {a:#x}" for a, n in entries))
print(f"mactrap..ret_from_fork {start:#x}-{end:#x}: {nload} MOVES loads, {nstore} MOVES stores, "
      f"{len(table)} __ex_table entries; {bad} missing"
      + (f"; {len(synced)} stores followed by a NOP" if sync else ""))
if nload + nstore == 0:
    print("no MOVES in mactrap: kernel without patch 0070?")
    sys.exit(1)
sys.exit(1 if bad else 0)
