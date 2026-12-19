"""Play Test Sound through the q800 ASC and verify QEMU's WAV output."""
from array import array
from pathlib import Path
import struct
import sys
import time
import wave

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

image = Path(sys.argv[1])
out = image.parent / "speaker-test"
wav = out / "speaker.wav"
wav.unlink(missing_ok=True)
cmd = next(line.split(": ", 1)[1] for line in (image.parent / "build.log").read_text(
    errors="replace").splitlines() if line.startswith("cmdline: "))
d = Desk(str(out), [image], geometry="800x600x8", ram=48, initrd=None,
         append=cmd, audio_wav=wav)
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text() or d.qemu.poll() is not None, 90, 1)
    assert d.qemu.poll() is None, (out / "qemu.out").read_text()
    assert "desk: desktop started" in d.log_text(), "Desktop unavailable, see serial.log"
    time.sleep(3)
    d.ptr_home()
    d.ptr_to(15, 10)
    d.press()
    d.ptr_to(90, 59)
    d.ptr_to(200, 59)
    d.ptr_to(235, 59)
    d.ptr_to(235, 123)
    d.release()
    time.sleep(1)
    d.screen("panel")
    for _ in range(2):
        d.click(525, 123)
        time.sleep(1)
    d.screen("after")
finally:
    if d.qemu.poll() is None:
        d.monitor("quit")
        d.qemu.wait(10)
    d.cleanup()

assert "unexpected interrupt" not in d.log_text(), "See serial.log for unhandled interrupts"
# Some QEMU versions leave both size fields at zero after monitor quit.
data = bytearray(wav.read_bytes())
assert len(data) > 44
if data[:12] == b"RIFF\0\0\0\0WAVE" and data[36:44] == b"data\0\0\0\0":
    struct.pack_into("<I", data, 4, len(data) - 8)
    struct.pack_into("<I", data, 40, len(data) - 44)
    wav.write_bytes(data)
with wave.open(str(wav)) as f:
    assert f.getsampwidth() == 2
    rate = f.getframerate()
    assert f.getnchannels() == 2
    frames = array("h", f.readframes(f.getnframes()))
    pcm = frames[::2]
    assert pcm == frames[1::2], "Mono must reach both channels"
    if sys.byteorder == "big":
        pcm.byteswap()
# Count upward crossings in active 50 ms windows, tolerating gaps
# between FIFO refills under emulation.
width = rate // 20
tones = 0
for start in range(0, len(pcm), width):
    block = pcm[start:start + width]
    if max(block) - min(block) > 500:
        crossings = sum(a <= 0 < b for a, b in zip(block, block[1:]))
        tones += 19 <= crossings <= 25
print(f"{tones} windows near 440 Hz, peak {max(pcm, default=0)}")
assert tones >= 9
