"""Preview and Quick Look (docs/preview.md) in disposable QEMU at 640x480:
Quick Look shows a picture through Preview's decoders, opening a picture
that has no application starts Preview, and its zoom, turn and close keys;
then the same for the text of a .docx and for a PDF.

  python3 tools/desktop/preview-test.py [OUT]

Needs Pillow for the test pictures, out/vmlinux, out/initramfs.cpio.gz and
out/appbase.dsk.
"""
import base64
import io
import re
import sys
import time
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = sys.argv[1] if len(sys.argv) > 1 else "out/preview-test"
d = Desk(out, ["out/appbase.dsk"], geometry="640x480x8", append="desktop rootshell")
key = d.key
RED, GREEN, BLUE, YELLOW = (255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)


def snap(name, wait=.8):
    time.sleep(wait)
    return d.screen(name)


def mac(cmd):
    return d.sh(f"su mac -c '{cmd}'")


def put(name, data):
    """Write a file into the guest's Documents through the serial shell."""
    text = base64.b64encode(data).decode()
    mac(f": > /tmp/{name}.b64")
    for i in range(0, len(text), 800):
        mac(f"echo {text[i:i + 800]} >> /tmp/{name}.b64")
    mac(f"base64 -d /tmp/{name}.b64 > ~/Documents/{name}; rm /tmp/{name}.b64")
    assert str(len(data)) in mac(f"wc -c ~/Documents/{name}"), name


def encoded(im, fmt, **kw):
    b = io.BytesIO()
    im.save(b, fmt, **kw)
    return b.getvalue()


def count(shot, colour):
    w, h, px = shot
    return sum(1 for i in range(0, len(px), 3) if (px[i], px[i + 1], px[i + 2]) == colour)


def preview_window(title):
    m = re.findall(r'client Preview: window (\d+) "%s" (\d+)x(\d+) at (\d+),(\d+)' % re.escape(title), d.desk_log())
    return tuple(int(v) for v in m[-1]) if m else None


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 120, 1)
    d.serial().sendall(b"\n")
    time.sleep(3)
    # Four flat quarters in colours the desktop palette has exactly, so the
    # screen can be counted; and a photograph-like JPEG to look at.
    quarters = Image.new("RGB", (240, 180))
    for i, c in enumerate((RED, GREEN, BLUE, YELLOW)):
        quarters.paste(c, (i % 2 * 120, i // 2 * 90, i % 2 * 120 + 120, i // 2 * 90 + 90))
    photo = Image.new("RGB", (800, 600))
    photo.putdata([(x * 255 // 799, y * 255 // 599, (x ^ y) & 255) for y in range(600) for x in range(800)])
    put("Quarters.png", encoded(quarters, "PNG"))
    put("Photo.jpg", encoded(photo, "JPEG", quality=85))
    put("Wide.gif", encoded(quarters.resize((480, 60)), "GIF"))
    mac("echo plain > ~/Documents/Notes.txt")
    quarter = 120 * 90
    d.ptr_home()
    key("meta_l-shift-o")
    snap("01-documents")
    first = d.screen()
    base, base_white = count(first, BLUE), count(first, (255, 255, 255))

    # Quick Look: the details at once, then the picture from the child.
    d.type("quarters")
    key("spc")
    shot = snap("02-quick-look", 2.5)
    for c in (RED, GREEN, BLUE, YELLOW):
        n = count(shot, c) - (base if c == BLUE else 0)
        assert quarter * .9 < n < quarter * 1.2, (c, n)
    d.note("Quick Look shows the four quarters")
    key("spc")
    d.type("photo")
    key("spc")
    shot = snap("03-quick-look-photo", 5)
    # 800 x 600 fitted into the 504 x 324 area: little white is left.
    assert count(shot, (255, 255, 255)) < base_white, "the JPEG did not appear"
    key("spc")
    assert '"Quick Look"' in d.desk_log()

    # Open: no application is set for .png, so Preview shows it.
    d.type("quarters")
    key("meta_l-o")
    assert d.wait_for(lambda: preview_window("Quarters.png"), 30, 1), "no Preview window"
    win = preview_window("Quarters.png")
    d.note(f"Preview window {win}")
    assert win[1] >= 240 and win[2] >= 180, win
    shot = snap("04-preview")
    for c in (RED, GREEN, YELLOW):
        n = count(shot, c)
        assert quarter * .9 < n < quarter * 1.2, (c, n)
    assert "deskpreview" in d.sh("ps | grep deskpreview | grep -v grep")
    # Zoom in twice (150%, 200%) about the middle: the picture now fills
    # the window, where it had a gray border.
    key("meta_l-equal")
    key("meta_l-equal")
    shot = snap("05-zoom-200")
    filled = sum(count(shot, c) for c in (RED, GREEN, YELLOW)) + count(shot, BLUE) - base
    assert filled > (win[1] - 15) * (win[2] - 41) * .95, filled
    key("meta_l-9")		# fit again
    key("meta_l-r")		# a quarter turn: blue is now at the top left
    shot = snap("06-turned")
    w, h, px = shot
    x, y = win[3] + (win[1] - 15) // 2 - 60, win[4] + 26 + (win[2] - 41) // 2 - 60
    assert tuple(px[(y * w + x) * 3:(y * w + x) * 3 + 3]) == BLUE, (x, y, tuple(px[(y * w + x) * 3:(y * w + x) * 3 + 3]))
    key("meta_l-w")
    assert d.wait_for(lambda: "deskpreview" not in d.sh("ps | grep deskpreview | grep -v grep"), 15, 1), "Preview stayed"

    # A picture larger than the screen opens fitted; a text file still
    # opens in the text viewer.
    key("meta_l-shift-o")
    d.type("photo")
    key("meta_l-o")
    assert d.wait_for(lambda: preview_window("Photo.jpg"), 60, 1), "no Preview window for the JPEG"
    win = preview_window("Photo.jpg")
    assert win[1] <= 640 and win[2] <= 480, win
    snap("07-photo", 3)
    key("meta_l-0")
    snap("08-photo-100", 3)
    key("meta_l-w")
    key("meta_l-shift-o")
    d.type("notes")
    key("meta_l-o")
    time.sleep(2)
    snap("09-text-viewer")
    assert "desktext" in d.sh("ps | grep desktext | grep -v grep")
    assert "deskpreview" not in d.sh("ps | grep deskpreview | grep -v grep")
    # A damaged file does not take Finder with it.
    mac("head -c 700 ~/Documents/Photo.jpg > ~/Documents/Broken.jpg; head -c 4000 /dev/urandom >> ~/Documents/Broken.jpg")
    key("meta_l-w")
    key("meta_l-shift-o")
    key("meta_l-alt-r")		# Refresh: the file came from the shell
    time.sleep(2)
    d.type("broken")
    key("spc")
    snap("10-broken", 3)
    key("spc")
    key("meta_l-o")
    assert d.wait_for(lambda: preview_window("Broken.jpg"), 30, 1), "no Preview window for the damaged file"
    snap("11-broken-open", 2)
    key("meta_l-w")
    assert "deskfinder" in d.sh("ps | grep deskfinder | grep -v grep")

    # A word processor document: Quick Look and Preview show its text.
    put("Letter.docx", (Path(__file__).resolve().parents[2] / "desktop/tests/docs/sample.textutil.docx").read_bytes())
    key("meta_l-shift-o")
    key("meta_l-alt-r")
    time.sleep(2)
    d.type("letter")
    key("spc")
    snap("12-letter-look", 3)
    key("spc")
    key("meta_l-o")
    assert d.wait_for(lambda: preview_window("Letter.docx"), 30, 1), "no Preview window for the document"
    win = preview_window("Letter.docx")
    shot = snap("13-letter", 2)

    def black(shot):
        w, h, px = shot
        return sum(1 for y in range(win[4] + 26, win[4] + win[2] - 15) for x in range(win[3], win[3] + win[1] - 15)
                   if px[(y * w + x) * 3:(y * w + x) * 3 + 3] == bytes((0, 0, 0)))

    words = black(shot)
    assert words > 3000, words
    key("meta_l-a")		# Select All: the text is now white on black
    shot = snap("14-letter-selected", 2)
    assert black(shot) > words * 3, (words, black(shot))
    key("meta_l-c")
    key("meta_l-equal")
    snap("15-letter-larger", 2)
    key("meta_l-w")
    assert d.wait_for(lambda: "deskpreview" not in d.sh("ps | grep deskpreview | grep -v grep"), 15, 1), "Preview stayed"

    # A PDF: Quick Look shows the first page, Preview every page.
    pdfs = Path(__file__).resolve().parents[2] / "desktop/tests/pdfs"
    put("Pages.pdf", (pdfs / "filters.pdf").read_bytes())
    put("Words.pdf", (pdfs / "text.pdf").read_bytes())
    key("meta_l-shift-o")
    key("meta_l-alt-r")
    time.sleep(2)
    d.type("pages")
    key("spc")
    shot = snap("16-pdf-look", 3)
    assert count(shot, RED) > 20000, count(shot, RED)
    key("spc")
    key("meta_l-o")
    assert d.wait_for(lambda: preview_window("Pages.pdf"), 30, 1), "no Preview window for the PDF"
    shot = snap("17-pdf", 2)
    assert count(shot, RED) > 200 * 120 * .8, count(shot, RED)
    key("pgdn")		# the page fits, so this turns it
    shot = snap("18-pdf-page-2", 2)
    assert count(shot, GREEN) > 200 * 120 * .8 and count(shot, RED) < 100, (count(shot, GREEN), count(shot, RED))
    key("meta_l-equal")
    key("meta_l-equal")	# 200%: drawn again at twice the size, filling the window
    shot = snap("19-pdf-200", 3)
    assert count(shot, GREEN) > 28000, count(shot, GREEN)
    key("meta_l-w")
    key("meta_l-shift-o")
    d.type("words")
    key("meta_l-o")
    assert d.wait_for(lambda: preview_window("Words.pdf"), 30, 1), "no Preview window for the second PDF"
    key("meta_l-equal")
    snap("20-pdf-words", 3)
    key("meta_l-w")
    assert d.wait_for(lambda: "deskpreview" not in d.sh("ps | grep deskpreview | grep -v grep"), 15, 1), "Preview stayed"
    assert "deskfinder" in d.sh("ps | grep deskfinder | grep -v grep")
    d.note("PASS")
finally:
    d.finish()
