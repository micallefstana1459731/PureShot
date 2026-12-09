"""End-to-end checks for PureShotGuard.exe: clipboard policy, stale-write protection and folder watching.

Runs the real guard in --guard-only mode against a temporary config, drives the Windows clipboard through
ctypes and watches a temporary directory. Clipboard checks are skipped (not failed) when the session has no
usable clipboard, e.g. some headless CI agents.
"""
import ctypes
import ctypes.wintypes as wt
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import numpy as np
from PIL import Image

REPO_ROOT = Path(__file__).resolve().parent.parent
BIN_DIR = REPO_ROOT / "QQScreenShot" / "Bin"
GUARD_EXE = BIN_DIR / "PureShotGuard.exe"
CLI_EXE = BIN_DIR / "PureShotClean.exe"

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

user32.OpenClipboard.argtypes = [wt.HWND]
user32.OpenClipboard.restype = wt.BOOL
user32.CloseClipboard.restype = wt.BOOL
user32.EmptyClipboard.restype = wt.BOOL
user32.SetClipboardData.argtypes = [wt.UINT, wt.HANDLE]
user32.SetClipboardData.restype = wt.HANDLE
user32.GetClipboardData.argtypes = [wt.UINT]
user32.GetClipboardData.restype = wt.HANDLE
user32.IsClipboardFormatAvailable.argtypes = [wt.UINT]
user32.IsClipboardFormatAvailable.restype = wt.BOOL
user32.RegisterClipboardFormatW.argtypes = [wt.LPCWSTR]
user32.RegisterClipboardFormatW.restype = wt.UINT
user32.GetClipboardSequenceNumber.restype = wt.DWORD
kernel32.GlobalAlloc.argtypes = [wt.UINT, ctypes.c_size_t]
kernel32.GlobalAlloc.restype = wt.HGLOBAL
kernel32.GlobalLock.argtypes = [wt.HGLOBAL]
kernel32.GlobalLock.restype = ctypes.c_void_p
kernel32.GlobalUnlock.argtypes = [wt.HGLOBAL]
kernel32.GlobalSize.argtypes = [wt.HGLOBAL]
kernel32.GlobalSize.restype = ctypes.c_size_t

CF_UNICODETEXT = 13
CF_DIB = 8
GMEM_MOVEABLE = 0x0002


class SkipTest(Exception):
    pass


def _open_clipboard():
    for _ in range(50):
        if user32.OpenClipboard(None):
            return
        time.sleep(0.02)
    raise SkipTest("clipboard unavailable in this session")


def _hglobal(data: bytes):
    h = kernel32.GlobalAlloc(GMEM_MOVEABLE, len(data))
    p = kernel32.GlobalLock(h)
    ctypes.memmove(p, data, len(data))
    kernel32.GlobalUnlock(h)
    return h


def make_dib(w, h, seed=0) -> bytes:
    rng = np.random.default_rng(seed)
    arr = np.full((h, w, 3), 240, dtype=np.uint8)
    arr[h // 4: h // 2, w // 4: w // 2] = (30, 90, 200)
    arr += rng.integers(0, 4, size=arr.shape, dtype=np.uint8)  # LSB-style payload
    stride = (w * 3 + 3) & ~3
    header = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, stride * h, 0, 0, 0, 0)
    rows = bytearray()
    for y in range(h - 1, -1, -1):
        row = arr[y, :, ::-1].tobytes()
        rows += row + b"\x00" * (stride - len(row))
    return header + bytes(rows)


def set_clipboard(dib: bytes = None, text: str = None, extra_formats=()):
    _open_clipboard()
    try:
        user32.EmptyClipboard()
        if dib is not None:
            user32.SetClipboardData(CF_DIB, _hglobal(dib))
        if text is not None:
            user32.SetClipboardData(CF_UNICODETEXT, _hglobal((text + "\0").encode("utf-16-le")))
        for name in extra_formats:
            fmt = user32.RegisterClipboardFormatW(name)
            user32.SetClipboardData(fmt, _hglobal(b"\x00\x00\x00\x00"))
    finally:
        user32.CloseClipboard()


def read_clipboard():
    """Returns (dib_width, dib_height or None, text or None)."""
    _open_clipboard()
    try:
        dims = None
        if user32.IsClipboardFormatAvailable(CF_DIB):
            h = user32.GetClipboardData(CF_DIB)
            p = kernel32.GlobalLock(h)
            hdr = ctypes.string_at(p, 12)
            kernel32.GlobalUnlock(h)
            _, w, hh = struct.unpack("<Iii", hdr)
            dims = (w, abs(hh))
        text = None
        if user32.IsClipboardFormatAvailable(CF_UNICODETEXT):
            h = user32.GetClipboardData(CF_UNICODETEXT)
            p = kernel32.GlobalLock(h)
            text = ctypes.wstring_at(p)
            kernel32.GlobalUnlock(h)
        return dims, text
    finally:
        user32.CloseClipboard()


def image_size(path: Path):
    """Size of an image file without keeping a handle open; None while the guard holds it exclusively."""
    import io
    try:
        data = path.read_bytes()
    except (PermissionError, FileNotFoundError):
        return None
    try:
        with Image.open(io.BytesIO(data)) as im:
            return im.size
    except Exception:
        return None


def wait_for(pred, timeout=8.0, step=0.1):
    end = time.time() + timeout
    while time.time() < end:
        if pred():
            return True
        time.sleep(step)
    return pred()


def write_config(path: Path, watch_dir: Path):
    path.write_text(
        "[Privacy]\r\n"
        "Enabled=1\r\nStripMetadata=1\r\nRemoveWatermark=1\r\nWatermarkLevel=standard\r\n"
        "WatchClipboard=1\r\nClipboardScope=all\r\nClipboardSkipRichContent=1\r\n"
        f"WatchFolders=1\r\nWatchPaths={watch_dir}\r\nFilePatterns=ScreenShot*\r\n"
        "NotifyOnClean=0\r\nBackupOriginal=0\r\nAutoCompatMode=0\r\nLaunchQQScreenShot=0\r\n"
        "ExitWithQQScreenShot=0\r\nAllowMicroCrop=1\r\nKeepColorProfile=1\r\n",
        encoding="utf-8",
    )


def test_clipboard(results):
    print("[Guard 1] Plain screenshot on the clipboard is purified...")
    set_clipboard(dib=make_dib(320, 200, 1))
    ok = wait_for(lambda: read_clipboard()[0] == (319, 199))
    assert ok, f"plain clipboard screenshot was not purified: {read_clipboard()[0]}"
    print("  PASS")

    print("[Guard 2] Image copied together with text (Excel/web style) is left untouched...")
    set_clipboard(dib=make_dib(320, 200, 2), text="A1\tB1\r\n1\t2")
    time.sleep(2.0)
    dims, text = read_clipboard()
    assert text == "A1\tB1\r\n1\t2", f"rich clipboard text was destroyed: {text!r}"
    assert dims == (320, 200), f"rich clipboard image was rewritten: {dims}"
    print("  PASS")

    print("[Guard 3] Sources that opt out of clipboard monitoring are respected...")
    set_clipboard(dib=make_dib(320, 200, 3), extra_formats=["ExcludeClipboardContentFromMonitorProcessing"])
    time.sleep(2.0)
    assert read_clipboard()[0] == (320, 200), "excluded clipboard content was rewritten"
    print("  PASS")

    print("[Guard 4] Newer clipboard content is never overwritten by a stale cleaned screenshot...")
    set_clipboard(dib=make_dib(3840, 2160, 4))
    time.sleep(0.05)
    set_clipboard(text="copied while cleaning")
    time.sleep(4.0)
    dims, text = read_clipboard()
    assert text == "copied while cleaning" and dims is None, f"stale screenshot overwrote newer copy: {dims} {text!r}"
    print("  PASS")
    results.append("clipboard")


def test_folder_watch(watch_dir: Path, results):
    print("[Guard 5] Saved screenshot is purified exactly once (no repeated re-cropping)...")
    src = watch_dir.parent / "src.png"
    arr = np.full((240, 320, 3), 235, dtype=np.uint8)
    arr[60:180, 80:240] = (20, 120, 220)
    arr = arr + np.random.default_rng(5).integers(0, 4, size=arr.shape, dtype=np.uint8)
    Image.fromarray(arr.astype(np.uint8)).save(src)
    target = watch_dir / "ScreenShot_once.png"
    shutil.copy2(src, target)
    assert wait_for(lambda: image_size(target) == (319, 239), timeout=10), \
        f"watched screenshot not purified: {image_size(target)}"
    # Touch the cleaned file the way editors / sync clients do (rewrite identical bytes, bump mtime).
    data = target.read_bytes()
    for _ in range(3):
        time.sleep(1.5)
        target.write_bytes(data)
    time.sleep(3.0)
    assert image_size(target) == (319, 239), f"cleaned file was re-purified: {image_size(target)}"
    print("  PASS")

    print("[Guard 6] Mark-of-the-Web (Zone.Identifier) survives in-place cleaning...")
    motw_file = watch_dir / "ScreenShot_motw.png"
    shutil.copy2(src, motw_file)
    # Create the stream before the guard reaches the file is racy, so write via a staging name then rename.
    staging = watch_dir / "staging_motw.png"
    shutil.copy2(src, staging)
    with open(str(staging) + ":Zone.Identifier", "w") as f:
        f.write("[ZoneTransfer]\nZoneId=3\n")
    motw_file.unlink()
    staging.rename(motw_file)
    assert wait_for(lambda: image_size(motw_file) == (319, 239), timeout=10), "MOTW test file not purified"
    with open(str(motw_file) + ":Zone.Identifier") as f:
        assert "ZoneId=3" in f.read(), "Zone.Identifier stream lost"
    print("  PASS")
    results.append("folder")


def main():
    if not GUARD_EXE.exists():
        print(f"ERROR: {GUARD_EXE} missing. Run build.ps1 first.", file=sys.stderr)
        sys.exit(1)
    tl = subprocess.run(["tasklist", "/FI", "IMAGENAME eq PureShotGuard.exe"], capture_output=True, text=True)
    if "PureShotGuard.exe" in tl.stdout:
        print("ERROR: a PureShotGuard.exe instance is already running; close it first.", file=sys.stderr)
        sys.exit(1)

    results = []
    with tempfile.TemporaryDirectory(prefix="pureshot_guard_") as td:
        tmp = Path(td)
        watch_dir = tmp / "watch"
        watch_dir.mkdir()
        cfg = tmp / "config.ini"
        write_config(cfg, watch_dir)
        proc = subprocess.Popen([str(GUARD_EXE), "--guard-only", f"--config={cfg}"])
        try:
            time.sleep(1.5)
            assert proc.poll() is None, f"guard exited early with {proc.returncode}"
            legacy = subprocess.run(["tasklist", "/FI", "IMAGENAME eq QQScreenShotGuard.exe"],
                                    capture_output=True, text=True)
            if "QQScreenShotGuard.exe" in legacy.stdout:
                print("[Guard 1-4] SKIP clipboard checks: a legacy QQScreenShotGuard.exe is running and rewrites "
                      "the clipboard itself; exit it to run these checks.")
            else:
                try:
                    test_clipboard(results)
                except SkipTest as e:
                    print(f"  SKIP clipboard checks: {e}")
            test_folder_watch(watch_dir, results)
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    print(f"\nGUARD CHECKS PASSED ({', '.join(results)})")


if __name__ == "__main__":
    main()
