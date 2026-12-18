"""Append importable CPython bytecode to the stripped m68k executable."""
from pathlib import Path
import importlib.util
import marshal
import sys
import zipfile

if sys.version_info[:2] != (3, 13):
    sys.exit("Use a Python 3.13 build interpreter")

# Leave out test suites, desktop tools and packages needing absent extensions.
omit = {
    "test", "tests", "idlelib", "tkinter", "turtledemo", "turtle.py",
    "ensurepip", "venv", "ctypes", "sqlite3", "curses", "_pyrepl",
    "multiprocessing", "concurrent/futures/process.py", "ssl.py", "lzma.py",
    "bz2.py", "_ios_support.py", "msilib", "winreg", "pydoc_data",
}
with zipfile.ZipFile("python3", "a", compression=zipfile.ZIP_DEFLATED) as out:
    for source in sorted(Path("Lib").rglob("*.py")):
        path = source.relative_to("Lib")
        if omit.intersection(path.parts) or str(path) in omit:
            continue
        code = compile(source.read_bytes(), str(path), "exec", dont_inherit=True)
        # Timestamp pyc with no source counterpart. Fixed dates keep the
        # executable stable and avoid compiling modules on a 68030.
        pyc = importlib.util.MAGIC_NUMBER + bytes(12) + marshal.dumps(code)
        out.writestr(zipfile.ZipInfo(str(path) + "c"), pyc, zipfile.ZIP_DEFLATED)
    for name in ("LICENSE", "zlib-1.4/LICENSE"):
        out.writestr(zipfile.ZipInfo(name), Path(name).read_bytes())
