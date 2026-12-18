"""Check the read-only System Profiler against synthetic Linux hardware."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    subprocess.run([sys.executable, "tools/cards/mock-root.py", tmp, "--pt"], check=True)
    env = dict(os.environ, PATH=f"{Path('rootfs/usr/bin').absolute()}:{os.environ['PATH']}",
               NUBUS_REPORT_ROOT=tmp, NUBUS_REPORT_DMESG=f"{tmp}/dmesg")
    for path, data in {
        "proc/cpuinfo": "CPU: 68030",
        "proc/meminfo": "MemTotal: 16384 kB",
        "sys/block/fd0/size": "2880",
        "sys/bus/pci/devices/0000:01:02.0/vendor": "0x1234",
        "sys/bus/pci/devices/0000:01:02.0/device": "0x5678",
        "sys/bus/pci/devices/0000:01:02.0/class": "0x020000",
        "sys/bus/scsi/devices/0:0:2:0/type": "5",
        "sys/bus/scsi/devices/0:0:2:0/model": "Test optical drive",
    }.items():
        target = root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(data + "\n")
    report = subprocess.check_output(["system-profiler", "--text"], env=env, text=True)
    print(report)
    for expected in ("68030", "/dev/fd0", "CD-ROM", "Test optical drive", "slot 9", "slot A",
                     "slot B", "0x1234:0x5678", "0000:01:02.0"):
        assert expected in report, expected
