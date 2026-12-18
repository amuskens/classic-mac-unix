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
        "sys/class/input/input0/name": "ADB keyboard",
        "sys/class/input/input0/id/bustype": "0017",
        "sys/class/input/input0/phys": "adb2:2.01/input0",
        "sys/class/input/input1/name": "Trackball",
        "sys/class/input/input1/id/bustype": "0017",
        "sys/class/input/input2/name": "USB mouse",
        "sys/class/input/input2/id/bustype": "0003",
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
    adb, other = report.split("Apple Desktop Bus (ADB)")[1].split("Other input devices")
    assert "ADB keyboard" in adb and "adb2:2.01/input0" in adb and "Trackball" in adb
    assert "USB mouse" not in adb and "USB mouse" in other and "Trackball" not in other
    for device in ("input0", "input1"):
        (root / "sys/class/input" / device / "id/bustype").unlink()
    report = subprocess.check_output(["system-profiler", "--text"], env=env, text=True)
    assert "No ADB input devices" in report
