#!/usr/bin/env python3
"""Check the exception table of mactrap's assembly fast path (patches
0070/0071) in a built kernel, the way the kernel's own uaccess code does
it (arch/m68k/include/asm/uaccess.h):

  - every MOVES load has an __ex_table entry for its own address;
  - every MOVES store has one for its own address AND one for the address
    of the next instruction (__put_user_asm's "2b"): a 68040 may report a
    store that fails in its write-back buffers with the PC of the
    instruction after it;
  - every fixup lands inside mactrap.

QEMU and Snow restart the faulting instruction, so this case cannot be
forced in an emulator; this static check is what covers it.

usage: tools/speed/check-mactrap-extable.py [out/vmlinux]
Runs m68k-linux-gnu-objdump/nm; outside the build container it re-runs
itself in the apple-linux-build image. Exit 0 = all entries present.
"""
import os, re, shutil, struct, subprocess, sys

vmlinux = sys.argv[1] if len(sys.argv) > 1 else "out/vmlinux"
OBJDUMP, NM = "m68k-linux-gnu-objdump", "m68k-linux-gnu-nm"

if not shutil.which(OBJDUMP):
    here = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
    rel = os.path.relpath(os.path.abspath(vmlinux), here)
    sys.exit(subprocess.call(["docker", "run", "--rm", "-v", f"{here}:/src", "-w", "/src",
                              "apple-linux-build", "python3",
                              "tools/speed/check-mactrap-extable.py", rel]))

syms = []
for line in subprocess.check_output([NM, "-n", vmlinux], text=True).splitlines():
    p = line.split()
    if len(p) == 3 and p[1] in "tTwW":
        syms.append((int(p[0], 16), p[2]))
start = next(a for a, n in syms if n == "mactrap")
end = min(a for a, n in syms if a > start)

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

bad = 0
nload = nstore = 0
for i, (addr, op, args) in enumerate(insns):
    if not op.startswith("moves"):
        continue
    src, dst = [x.strip() for x in args.split(",", 1)]
    store = "@" in dst and "@" not in src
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
            print(f"BAD      {addr:#x} {op} {args}: fixup {f:#x} outside mactrap")
            bad += 1
        else:
            print(f"ok       {addr:#x} {op:7} {args:28} {what:5} {where:18} -> {f:#x}")
print(f"mactrap {start:#x}-{end:#x}: {nload} MOVES loads, {nstore} MOVES stores, "
      f"{len(table)} __ex_table entries; {bad} missing")
if nload + nstore == 0:
    print("no MOVES in mactrap: kernel without patch 0070?")
    sys.exit(1)
sys.exit(1 if bad else 0)
