import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont

REPO_ROOT = Path(__file__).resolve().parent.parent
BIN_DIR = REPO_ROOT / "QQScreenShot" / "Bin"
CLI_EXE = BIN_DIR / "PureShotClean.exe"
GUARD_EXE = BIN_DIR / "PureShotGuard.exe"
CONFIG_INI = BIN_DIR / "config.ini"


def run_cli(args, check=True):
    cmd = [str(CLI_EXE)] + [str(a) for a in args]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if check and proc.returncode != 0:
        raise AssertionError(f"CLI failed ({proc.returncode}): {' '.join(cmd)}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}")
    return proc


def make_synthetic_ui_screenshot(w=640, h=480):
    """Create a realistic UI screenshot with light panel, dark sidebar, gradient header, and crisp text."""
    img = Image.new("RGB", (w, h), (244, 246, 249))
    draw = ImageDraw.Draw(img)

    # Dark sidebar
    draw.rectangle([0, 0, 170, h], fill=(28, 34, 46))
    # Gradient header bar
    for x in range(170, w):
        t = (x - 170) / max(1, w - 170)
        r = int(30 + 25 * t)
        g = int(110 + 40 * t)
        b = int(200 - 20 * t)
        draw.line([(x, 0), (x, 48)], fill=(r, g, b))

    # Card panels
    mid_y = h // 2
    if w > 210 and mid_y > 80:
        draw.rectangle([190, 65, w - 20, mid_y - 10], fill=(255, 255, 255), outline=(215, 222, 232))
    if w > 210 and h - 20 > mid_y + 10:
        draw.rectangle([190, mid_y + 10, w - 20, h - 20], fill=(250, 252, 255), outline=(215, 222, 232))

    font = ImageFont.load_default()
    for i, txt in enumerate([
        "Project Dashboard",
        "User: Alice <alice@example.com>",
        "Status: Confidential Build #2026-12",
        "Latency: 12.4 ms | Throughput: 98.2%",
    ]):
        draw.text((210, 90 + i * 34), txt, fill=(22, 28, 38), font=font)

    for i, txt in enumerate(["Overview", "Reports", "Audit Log", "Settings"]):
        draw.text((22, 70 + i * 36), txt, fill=(230, 236, 245), font=font)

    # Crisp thin chart lines
    pts = [(220 + i * 25, 420 - int(55 * math.sin(i * 0.6) + 50)) for i in range(16)]
    draw.line(pts, fill=(16, 130, 210), width=2)
    return img


def psnr_u8(a: np.ndarray, b: np.ndarray) -> float:
    diff = a.astype(np.float64) - b.astype(np.float64)
    mse = float(np.mean(diff * diff))
    if mse == 0.0:
        return float("inf")
    return 10.0 * math.log10((255.0 * 255.0) / mse)


def ssim_gray(a: np.ndarray, b: np.ndarray) -> float:
    a = a.astype(np.float64)
    b = b.astype(np.float64)
    if a.ndim == 3:
        a = 0.299 * a[:, :, 0] + 0.587 * a[:, :, 1] + 0.114 * a[:, :, 2]
    if b.ndim == 3:
        b = 0.299 * b[:, :, 0] + 0.587 * b[:, :, 1] + 0.114 * b[:, :, 2]
    c1 = (0.01 * 255) ** 2
    c2 = (0.03 * 255) ** 2
    mu1 = cv2.GaussianBlur(a, (11, 11), 1.5)
    mu2 = cv2.GaussianBlur(b, (11, 11), 1.5)
    mu1_sq = mu1 * mu1
    mu2_sq = mu2 * mu2
    mu1_mu2 = mu1 * mu2
    sig1_sq = cv2.GaussianBlur(a * a, (11, 11), 1.5) - mu1_sq
    sig2_sq = cv2.GaussianBlur(b * b, (11, 11), 1.5) - mu2_sq
    sig12 = cv2.GaussianBlur(a * b, (11, 11), 1.5) - mu1_mu2
    num = (2 * mu1_mu2 + c1) * (2 * sig12 + c2)
    den = (mu1_sq + mu2_sq + c1) * (sig1_sq + sig2_sq + c2)
    return float(np.mean(num / den))


def align_by_template(ref: np.ndarray, target: np.ndarray):
    """Find best translation alignment of target inside ref (handles 1-2px micro-crop / small scale)."""
    if ref.shape == target.shape:
        return ref, target
    th, tw = target.shape[:2]
    rh, rw = ref.shape[:2]
    if th <= rh and tw <= rw:
        # Try fast offset check for small crops (up to 4px)
        best_psnr = -1.0
        best_pair = (ref[:th, :tw], target)
        for dy in range(0, min(5, rh - th + 1)):
            for dx in range(0, min(5, rw - tw + 1)):
                crop = ref[dy:dy + th, dx:dx + tw]
                p = psnr_u8(crop, target)
                if p > best_psnr:
                    best_psnr = p
                    best_pair = (crop, target)
        return best_pair
    resized = cv2.resize(target, (rw, rh), interpolation=cv2.INTER_LINEAR)
    return ref, resized


# ---------------------------------------------------------------------------
# Test 1: Metadata & EOF Trailing Payload Stripping
# ---------------------------------------------------------------------------
def build_png_chunk(ctype: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(ctype + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", crc)


def inspect_png_chunks(data: bytes):
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos = 8
    chunks = []
    while pos + 12 <= len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        ctype = data[pos + 4:pos + 8].decode("ascii", errors="replace")
        chunks.append(ctype)
        pos += 12 + length
        if ctype == "IEND":
            break
    trailing = len(data) - pos
    return chunks, trailing


def inspect_jpeg_segments(data: bytes):
    assert data[:2] == b"\xFF\xD8"
    pos = 2
    segs = []
    while pos < len(data):
        if data[pos] != 0xFF:
            raise AssertionError("Invalid JPEG marker stream")
        while pos < len(data) and data[pos] == 0xFF:
            pos += 1
        marker = data[pos]
        pos += 1
        if marker == 0xD9:
            segs.append("EOI")
            break
        if marker == 0x00 or marker == 0x01 or (0xD0 <= marker <= 0xD8):
            continue
        seg_len = struct.unpack(">H", data[pos:pos + 2])[0]
        segs.append(f"0x{marker:02X}")
        pos += seg_len
        if marker == 0xDA:
            while pos < len(data):
                if data[pos] == 0xFF:
                    if pos + 1 >= len(data):
                        pos += 1
                        break
                    nxt = data[pos + 1]
                    if nxt == 0x00 or (0xD0 <= nxt <= 0xD7) or nxt == 0xFF:
                        pos += 2 if nxt != 0xFF else 1
                        continue
                    break
                pos += 1
    trailing = len(data) - pos
    return segs, trailing


def test_metadata_and_eof_stripping(tmp: Path):
    print("[Test 1] Metadata & EOF Payload Stripping (PNG / JPEG / BMP / WebP)...")
    base_img = make_synthetic_ui_screenshot(320, 240)

    # 1a. PNG with tEXt, iTXt, eXIf, tIME, pHYs, iCCP, private qqWm, and trailing EOF secret
    raw_png = tmp / "raw_meta.png"
    base_img.save(raw_png, format="PNG")
    png_bytes = raw_png.read_bytes()
    iend_pos = png_bytes.rfind(b"IEND") - 4
    assert iend_pos > 8
    inject = (
        build_png_chunk(b"tEXt", b"Author\x00SecretUser123")
        + build_png_chunk(b"iTXt", b"XML:com.adobe.xmp\x00\x00\x00\x00\x00<xmp>secret</xmp>")
        + build_png_chunk(b"eXIf", b"Exif\x00\x00MM\x00*\x00\x00\x00\x08\x00\x00\x00\x00\x00\x00")
        + build_png_chunk(b"tIME", struct.pack(">HBBBBB", 2026, 12, 7, 18, 0, 0))
        + build_png_chunk(b"pHYs", struct.pack(">IIB", 3780, 3780, 1))
        + build_png_chunk(b"iCCP", b"ICC Profile\x00\x00" + zlib.compress(b"FAKE_ICC_DATA"))
        + build_png_chunk(b"qqWm", b"HIDDEN_QQ_TRACE_PAYLOAD")
    )
    evil_png = tmp / "evil.png"
    evil_png.write_bytes(png_bytes[:iend_pos] + inject + png_bytes[iend_pos:] + b"SECRET_EOF_PAYLOAD_128B" * 6)

    core = ("IHDR", "PLTE", "tRNS", "IDAT", "IEND")
    color = ("sRGB", "gAMA", "cHRM", "cICP", "iCCP")
    for lvl in ["metadata", "light", "standard", "strong"]:
        out_png = tmp / f"clean_{lvl}.png"
        run_cli(["--clean", evil_png, out_png, f"--level={lvl}", "--verify"])
        chunks, trailing = inspect_png_chunks(out_png.read_bytes())
        assert trailing == 0, f"PNG trailing bytes remain in {lvl}: {trailing}"
        # metadata mode keeps colour-only chunks by default (KeepColorProfile=1); re-encoded output has none
        allowed = core + color if lvl == "metadata" else core
        bad = [c for c in chunks if c not in allowed]
        assert not bad, f"PNG ancillary chunks remain in {lvl}: {bad}"
    out_png = tmp / "clean_metadata_nocolor.png"
    run_cli(["--clean", evil_png, out_png, "--level=metadata", "--strip-color-profile", "--verify"])
    chunks, _ = inspect_png_chunks(out_png.read_bytes())
    assert all(c in core for c in chunks), f"--strip-color-profile left chunks: {chunks}"

    # 1b. JPEG with APP1 EXIF, APP1 XMP, COM comment, and trailing EOF secret
    raw_jpg = tmp / "raw.jpg"
    base_img.save(raw_jpg, format="JPEG", quality=92)
    jpg_bytes = raw_jpg.read_bytes()
    app1_exif = b"\xFF\xE1" + struct.pack(">H", 2 + 14) + b"Exif\x00\x00TRACE_ID"
    app1_xmp = b"\xFF\xE1" + struct.pack(">H", 2 + 24) + b"http://ns.adobe.com/xap\x00"
    com_seg = b"\xFF\xFE" + struct.pack(">H", 2 + 12) + b"SECRET_COM!!"
    evil_jpg = tmp / "evil.jpg"
    evil_jpg.write_bytes(jpg_bytes[:2] + app1_exif + app1_xmp + com_seg + jpg_bytes[2:] + b"EOF_JPEG_SECRET" * 8)

    for lvl in ["metadata", "light", "standard", "strong"]:
        out_jpg = tmp / f"clean_{lvl}.jpg"
        run_cli(["--clean", evil_jpg, out_jpg, f"--level={lvl}", "--verify"])
        segs, trailing = inspect_jpeg_segments(out_jpg.read_bytes())
        assert trailing == 0, f"JPEG trailing bytes remain in {lvl}: {trailing}"
        forbidden = [s for s in segs if s in [f"0x{m:02X}" for m in range(0xE1, 0xF0)] + ["0xFE"]]
        assert not forbidden, f"JPEG metadata segments remain in {lvl}: {forbidden}"

    # 1c. BMP with non-zero DPI and trailing EOF secret
    raw_bmp = tmp / "raw.bmp"
    base_img.save(raw_bmp, format="BMP")
    bmp_bytes = bytearray(raw_bmp.read_bytes())
    struct.pack_into("<II", bmp_bytes, 38, 3780, 3780)
    evil_bmp = tmp / "evil.bmp"
    evil_bmp.write_bytes(bytes(bmp_bytes) + b"BMP_TRAILING_SECRET" * 6)
    out_bmp = tmp / "clean_meta.bmp"
    run_cli(["--clean", evil_bmp, out_bmp, "--level=metadata", "--verify"])
    clean_bmp = out_bmp.read_bytes()
    assert len(clean_bmp) == len(bmp_bytes), "BMP trailing bytes not stripped"
    assert struct.unpack_from("<II", clean_bmp, 38) == (0, 0), "BMP DPI not zeroed"

    # 1d. WebP with EXIF and XMP RIFF chunks
    raw_webp = tmp / "raw.webp"
    base_img.save(raw_webp, format="WEBP", quality=90)
    webp_bytes = raw_webp.read_bytes()
    exif_payload = b"Exif\x00\x00WEBP_SECRET_EXIF"
    xmp_payload = b"<x:xmpmeta>WEBP_SECRET_XMP</x:xmpmeta>"
    def riff_chunk(fourcc: bytes, data: bytes) -> bytes:
        pad = b"\x00" if (len(data) & 1) else b""
        return fourcc + struct.pack("<I", len(data)) + data + pad
    evil_webp_body = webp_bytes[12:] + riff_chunk(b"EXIF", exif_payload) + riff_chunk(b"XMP ", xmp_payload)
    evil_webp = tmp / "evil.webp"
    evil_webp.write_bytes(b"RIFF" + struct.pack("<I", 4 + len(evil_webp_body)) + b"WEBP" + evil_webp_body)
    out_webp = tmp / "clean.webp"
    run_cli(["--clean", evil_webp, out_webp, "--level=standard", "--verify"])
    clean_webp = out_webp.read_bytes()
    assert b"WEBP_SECRET_EXIF" not in clean_webp and b"WEBP_SECRET_XMP" not in clean_webp
    print("  PASS: All metadata & EOF trailing payloads cleanly stripped.")


# ---------------------------------------------------------------------------
# Test 2: LSB Spatial Steganography Removal
# ---------------------------------------------------------------------------
def test_lsb_stego_removal(tmp: Path):
    print("[Test 2] LSB Spatial Steganography Removal (1-bit & 2-bit)...")
    img = make_synthetic_ui_screenshot(400, 300)
    arr = np.array(img, dtype=np.uint8)
    rng = np.random.default_rng(42)

    # Embed deterministic 2-bit LSB payload across entire image
    payload_2bit = rng.integers(0, 4, size=arr.shape, dtype=np.uint8)
    stego = (arr & 0xFC) | payload_2bit
    stego_path = tmp / "stego_lsb.png"
    Image.fromarray(stego, "RGB").save(stego_path)

    # Verify 100% extraction before cleaning
    loaded = np.array(Image.open(stego_path))
    assert np.array_equal(loaded & 0x03, payload_2bit)

    for lvl in ["light", "standard", "strong"]:
        out_path = tmp / f"lsb_clean_{lvl}.png"
        run_cli(["--clean", stego_path, out_path, f"--level={lvl}", "--no-crop"])
        cleaned = np.array(Image.open(out_path).convert("RGB"))
        # Only pixels that actually carried payload variation are meaningful (not saturated 0/255)
        carrier = (stego > 0) & (stego < 255)
        for bit in (0, 1):
            got = (cleaned[carrier] >> bit) & 1
            want = (payload_2bit[carrier] >> bit) & 1
            acc = float(np.mean(got == want))
            assert 0.45 <= acc <= 0.55, f"LSB bit{bit} payload survived in {lvl}: extraction accuracy {acc:.3f}"
        # Anti-fingerprint: output must not collapse onto a fixed lattice (e.g. multiples of 4)
        mid = cleaned[(cleaned > 0) & (cleaned < 255)]
        lattice_ratio = float(np.mean(mid % 4 == 0))
        assert lattice_ratio < 0.40, f"Output values collapse onto a multiple-of-4 lattice in {lvl}: {lattice_ratio:.3f}"
    print("  PASS: 1-bit & 2-bit LSB payloads randomized to chance level, no lattice fingerprint.")


# ---------------------------------------------------------------------------
# Test 3: Alpha-Channel Steganography Removal
# ---------------------------------------------------------------------------
def test_alpha_stego_removal(tmp: Path):
    print("[Test 3] Alpha-Channel Steganography Removal...")
    img = make_synthetic_ui_screenshot(320, 240).convert("RGBA")
    arr = np.array(img, dtype=np.uint8)
    rng = np.random.default_rng(7)
    arr[:, :, 3] = rng.choice([254, 255], size=(240, 320)).astype(np.uint8)
    stego_alpha = tmp / "stego_alpha.png"
    Image.fromarray(arr, "RGBA").save(stego_alpha)

    for lvl in ["light", "standard", "strong"]:
        out_path = tmp / f"alpha_clean_{lvl}.png"
        run_cli(["--clean", stego_alpha, out_path, f"--level={lvl}"])
        out_img = Image.open(out_path)
        assert out_img.mode == "RGB", f"Expected flattened 24-bit RGB PNG in {lvl}, got {out_img.mode}"
    print("  PASS: Alpha-channel steganography flattened to opaque 24-bit RGB.")


# ---------------------------------------------------------------------------
# Test 4: Invisible Enterprise Screen Watermark Removal
# ---------------------------------------------------------------------------
def test_enterprise_screen_watermark(tmp: Path):
    print("[Test 4] Invisible Enterprise Screen Watermark Removal (DingTalk/Feishu style)...")
    base = make_synthetic_ui_screenshot(640, 480)
    base_arr = np.array(base, dtype=np.int16)

    # Create diagonal repeating faint watermark mask
    wm_mask_img = Image.new("L", (640, 480), 0)
    wm_draw = ImageDraw.Draw(wm_mask_img)
    font = ImageFont.load_default()
    for y in range(-100, 600, 72):
        for x in range(-100, 740, 170):
            wm_draw.text((x, y), "USER-88412 CONFIDENTIAL", fill=255, font=font)
    wm_rot = wm_mask_img.rotate(22, resample=Image.NEAREST)
    wm_mask = (np.array(wm_rot) > 128).astype(np.int16)

    # Apply +6 delta on light pixels and -6 on dark pixels (realistic adaptive invisible watermark)
    delta = 6
    luma = (0.299 * base_arr[:, :, 0] + 0.587 * base_arr[:, :, 1] + 0.114 * base_arr[:, :, 2])
    sign = np.where(luma > 128, -1, 1)[:, :, None]
    watermarked = np.clip(base_arr + wm_mask[:, :, None] * sign * delta, 0, 255).astype(np.uint8)

    wm_path = tmp / "enterprise_wm.png"
    Image.fromarray(watermarked, "RGB").save(wm_path)

    # Measure normalized correlation of residual with watermark template in flat regions
    def wm_correlation(img_arr: np.ndarray, ref_arr: np.ndarray, mask: np.ndarray) -> float:
        a_ref, a_img = align_by_template(ref_arr, img_arr)
        a_mask, _ = align_by_template(mask[:, :, None], np.zeros_like(a_img))
        m = a_mask[:, :, 0] > 0
        diff = np.abs(a_img.astype(np.float64) - a_ref.astype(np.float64)).mean(axis=2)
        bg = (np.abs(cv2.Laplacian(a_ref[:, :, 1], cv2.CV_64F)) < 1.0)
        valid_wm = m & bg
        valid_clean = (~m) & bg
        if np.sum(valid_wm) < 50 or np.sum(valid_clean) < 50:
            return 0.0
        # Excess contrast specifically on watermark stroke pixels vs adjacent clean background
        return float(np.mean(diff[valid_wm]) - np.mean(diff[valid_clean]))

    orig_corr = wm_correlation(watermarked, np.array(base), wm_mask)
    assert orig_corr > 4.0, f"Watermark test fixture signal too weak: {orig_corr}"

    for lvl in ["standard", "strong"]:
        out_path = tmp / f"enterprise_clean_{lvl}.png"
        run_cli(["--clean", wm_path, out_path, f"--level={lvl}"])
        cleaned = np.array(Image.open(out_path).convert("RGB"))
        if lvl == "standard":
            res_corr = wm_correlation(cleaned, np.array(base), wm_mask)
            reduction = 1.0 - (res_corr / orig_corr)
            print(f"    [{lvl}] watermark excess residual: {orig_corr:.2f} -> {res_corr:.2f} (reduction={reduction*100:.1f}%)")
            assert reduction > 0.80, f"Expected >80% reduction in {lvl}, got {reduction*100:.1f}%"
        else:
            # Strong uses 98.5% rescale; check watermark-free smoothness on pure background [75:115, 450:600]
            a_ref, a_clean = align_by_template(np.array(base), cleaned)
            ssim_val = ssim_gray(a_ref, a_clean)
            panel_std = float(np.std(cleaned[75:115, 450:600, 1]))
            print(f"    [{lvl}] pure-bg std={panel_std:.2f}, aligned SSIM={ssim_val:.4f}")
            assert panel_std < 1.8, f"Expected watermark erased on flat panel, std={panel_std}"
    print("  PASS: Invisible enterprise screen watermark effectively erased.")


# ---------------------------------------------------------------------------
# Test 5: Frequency-Domain DWT-DCT Blind Watermark Removal
# ---------------------------------------------------------------------------
def haar_dwt2(channel: np.ndarray):
    a = channel.astype(np.float64)
    ll_h = (a[:, 0::2] + a[:, 1::2]) * 0.5
    lh_h = (a[:, 0::2] - a[:, 1::2]) * 0.5
    ll = (ll_h[0::2, :] + ll_h[1::2, :]) * 0.5
    hl = (ll_h[0::2, :] - ll_h[1::2, :]) * 0.5
    lh = (lh_h[0::2, :] + lh_h[1::2, :]) * 0.5
    hh = (lh_h[0::2, :] - lh_h[1::2, :]) * 0.5
    return ll, lh, hl, hh


def haar_idwt2(ll, lh, hl, hh):
    top_l = ll + hl
    bot_l = ll - hl
    top_h = lh + hh
    bot_h = lh - hh
    h2, w2 = ll.shape
    l_full = np.empty((h2 * 2, w2), dtype=np.float64)
    h_full = np.empty((h2 * 2, w2), dtype=np.float64)
    l_full[0::2, :] = top_l
    l_full[1::2, :] = bot_l
    h_full[0::2, :] = top_h
    h_full[1::2, :] = bot_h
    out = np.empty((h2 * 2, w2 * 2), dtype=np.float64)
    out[:, 0::2] = l_full + h_full
    out[:, 1::2] = l_full - h_full
    return out


def embed_dwt_dct_watermark(img_rgb: np.ndarray, bits: np.ndarray, strength=22.0):
    ycrcb = cv2.cvtColor(img_rgb, cv2.COLOR_RGB2YCrCb).astype(np.float64)
    y = ycrcb[:, :, 0]
    ll, lh, hl, hh = haar_dwt2(y)
    # Embed 1 bit per 8x8 DCT block of LL using pair comparison of mid-frequency coeffs (3,4) vs (4,3)
    bh, bw = ll.shape[0] // 8, ll.shape[1] // 8
    idx = 0
    for by in range(bh):
        for bx in range(bw):
            blk = ll[by * 8:(by + 1) * 8, bx * 8:(bx + 1) * 8]
            dct = cv2.dct(blk)
            c1, c2 = dct[3, 4], dct[4, 3]
            bit = bits[idx % len(bits)]
            avg = 0.5 * (c1 + c2)
            if bit == 1:
                if c1 - c2 < strength:
                    dct[3, 4] = avg + strength * 0.5
                    dct[4, 3] = avg - strength * 0.5
            else:
                if c2 - c1 < strength:
                    dct[3, 4] = avg - strength * 0.5
                    dct[4, 3] = avg + strength * 0.5
            ll[by * 8:(by + 1) * 8, bx * 8:(bx + 1) * 8] = cv2.idct(dct)
            idx += 1
    ycrcb[:, :, 0] = np.clip(haar_idwt2(ll, lh, hl, hh), 0, 255)
    return cv2.cvtColor(ycrcb.astype(np.uint8), cv2.COLOR_YCrCb2RGB)


def extract_dwt_dct_watermark(img_rgb: np.ndarray, num_bits: int):
    ycrcb = cv2.cvtColor(img_rgb, cv2.COLOR_RGB2YCrCb).astype(np.float64)
    y = ycrcb[:, :, 0]
    h = (y.shape[0] // 16) * 16
    w = (y.shape[1] // 16) * 16
    ll, _, _, _ = haar_dwt2(y[:h, :w])
    bh, bw = ll.shape[0] // 8, ll.shape[1] // 8
    votes = np.zeros(num_bits, dtype=np.int32)
    idx = 0
    for by in range(bh):
        for bx in range(bw):
            blk = ll[by * 8:(by + 1) * 8, bx * 8:(bx + 1) * 8]
            dct = cv2.dct(blk)
            bit = 1 if dct[3, 4] > dct[4, 3] else -1
            votes[idx % num_bits] += bit
            idx += 1
    return (votes > 0).astype(np.uint8)


def test_dwt_dct_blind_watermark(tmp: Path):
    print("[Test 5] Frequency-Domain DWT-DCT Blind Watermark Removal...")
    base = make_synthetic_ui_screenshot(640, 480)
    base_arr = np.array(base, dtype=np.uint8)
    rng = np.random.default_rng(123)
    bits = rng.integers(0, 2, size=64, dtype=np.uint8)

    wm_arr = embed_dwt_dct_watermark(base_arr, bits, strength=24.0)
    wm_path = tmp / "dwt_dct_wm.png"
    Image.fromarray(wm_arr, "RGB").save(wm_path)

    pre_bits = extract_dwt_dct_watermark(np.array(Image.open(wm_path)), len(bits))
    pre_acc = float(np.mean(pre_bits == bits))
    assert pre_acc >= 0.95, f"Pre-clean DWT-DCT extraction failed: {pre_acc}"

    for lvl in ["standard", "strong"]:
        out_path = tmp / f"dwt_dct_clean_{lvl}.png"
        run_cli(["--clean", wm_path, out_path, f"--level={lvl}"])
        cleaned = np.array(Image.open(out_path).convert("RGB"))
        post_bits = extract_dwt_dct_watermark(cleaned, len(bits))
        post_acc = float(np.mean(post_bits == bits))
        ber = 1.0 - post_acc
        print(f"    [{lvl}] DWT-DCT accuracy: {pre_acc*100:.1f}% -> {post_acc*100:.1f}% (BER={ber*100:.1f}%)")
        assert 0.30 <= post_acc <= 0.68 and ber >= 0.32, f"DWT-DCT watermark survived in {lvl}: acc={post_acc}"
    print("  PASS: DWT-DCT frequency blind watermark disrupted to random-chance level.")


# ---------------------------------------------------------------------------
# Test 6: Visual Quality Regression Gate
# ---------------------------------------------------------------------------
def test_visual_quality(tmp: Path):
    print("[Test 6] Visual Quality Regression Gate (PSNR & SSIM)...")
    base = make_synthetic_ui_screenshot(640, 480)
    base_arr = np.array(base, dtype=np.uint8)
    src = tmp / "quality_src.png"
    base.save(src)

    # metadata: pixel-identical
    out_meta = tmp / "q_meta.png"
    run_cli(["--clean", src, out_meta, "--level=metadata"])
    p_meta = psnr_u8(base_arr, np.array(Image.open(out_meta).convert("RGB")))
    assert math.isinf(p_meta), f"Metadata mode altered pixels! PSNR={p_meta}"

    # light: PSNR > 45 dB, SSIM > 0.998
    out_light = tmp / "q_light.png"
    run_cli(["--clean", src, out_light, "--level=light"])
    arr_light = np.array(Image.open(out_light).convert("RGB"))
    p_light = psnr_u8(base_arr, arr_light)
    s_light = ssim_gray(base_arr, arr_light)
    print(f"    [light] PSNR={p_light:.2f} dB, SSIM={s_light:.4f}")
    assert p_light > 45.0 and s_light > 0.998

    # standard: aligned PSNR > 42 dB, SSIM > 0.985
    out_std = tmp / "q_std.png"
    run_cli(["--clean", src, out_std, "--level=standard"])
    arr_std = np.array(Image.open(out_std).convert("RGB"))
    ref_a, std_a = align_by_template(base_arr, arr_std)
    p_std = psnr_u8(ref_a, std_a)
    s_std = ssim_gray(ref_a, std_a)
    print(f"    [standard] aligned PSNR={p_std:.2f} dB, SSIM={s_std:.4f}")
    assert p_std > 42.0 and s_std > 0.985

    # strong: blur-free asymmetric prime (3,2) crop + edge-protected 4:4:4 DCT/DWT -> PSNR > 38 dB, SSIM > 0.965
    out_str = tmp / "q_str.png"
    run_cli(["--clean", src, out_str, "--level=strong"])
    arr_str = np.array(Image.open(out_str).convert("RGB"))
    ref_s, str_s = align_by_template(base_arr, arr_str)
    p_str = psnr_u8(ref_s, str_s)
    s_str = ssim_gray(ref_s, str_s)
    print(f"    [strong] aligned PSNR={p_str:.2f} dB, SSIM={s_str:.4f}")
    assert p_str > 38.0 and s_str > 0.965
    print("  PASS: Visual quality within strict high-clarity thresholds.")


# ---------------------------------------------------------------------------
# Test 7: CLI --inspect, --batch, config.ini round-trip & Guard smoke test
# ---------------------------------------------------------------------------
def test_cli_config_and_guard(tmp: Path):
    print("[Test 7] CLI --inspect, --batch, config.ini integrity, and Guard smoke test...")
    evil_png = tmp / "evil.png"
    ins = run_cli(["--inspect", evil_png])
    assert "PNG:tEXt" in ins.stdout and "PNG:eXIf" in ins.stdout and "PNG:EOF_TRAILING" in ins.stdout, ins.stdout

    batch_dir = tmp / "batch_test"
    batch_dir.mkdir(exist_ok=True)
    for i in range(3):
        shutil.copy2(evil_png, batch_dir / f"ScreenShot_{i}.png")
    run_cli(["--batch", batch_dir, "--level=standard"])
    for i in range(3):
        chunks, trailing = inspect_png_chunks((batch_dir / f"ScreenShot_{i}.png").read_bytes())
        assert trailing == 0 and all(c in ("IHDR", "PLTE", "tRNS", "IDAT", "IEND") for c in chunks)

    # Verify config.ini retains [Global], [OCR], and [Privacy]
    ini_text = CONFIG_INI.read_text(encoding="utf-8")
    for required in ["[Global]", "HotKeyModel=256", "[OCR]", "OcrEngine=1", "[Privacy]", "WatermarkLevel=standard"]:
        assert required in ini_text, f"Missing {required} in config.ini"

    # Smoke-test PureShotGuard.exe --guard-only startup & clean exit (or single-instance exit if already active)
    tl = subprocess.run(["tasklist", "/FI", "IMAGENAME eq PureShotGuard.exe"], capture_output=True, text=True)
    already_running = "PureShotGuard.exe" in tl.stdout
    proc = subprocess.Popen([str(GUARD_EXE), "--guard-only"])
    time.sleep(1.5)
    if already_running:
        rc = proc.wait(timeout=5)
        assert rc == 0, f"Single-instance guard check failed with code {rc}"
        print("  PASS: CLI, batch, config.ini, and single-instance Guard mutex check passed.")
    else:
        assert proc.poll() is None, f"PureShotGuard.exe exited prematurely with code {proc.returncode}"
        proc.terminate()
        proc.wait(timeout=5)
        print("  PASS: CLI, batch, config.ini, and PureShotGuard.exe smoke test passed.")


# ---------------------------------------------------------------------------
# Test 8: Output container always matches the file name; unsupported formats are never mislabelled
# ---------------------------------------------------------------------------
def test_format_consistency(tmp: Path):
    print("[Test 8] Output format / extension consistency (JPEG-in-.png, TIFF, GIF, WebP)...")
    base = make_synthetic_ui_screenshot(200, 150)

    disguised = tmp / "ScreenShot_disguised.png"  # JPEG bytes behind a .png name
    base.save(disguised, format="JPEG", quality=90)
    run_cli(["--clean", disguised, "--level=standard"])
    assert disguised.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n", "a .png output must contain PNG data"

    tif = tmp / "ScreenShot_scan.tif"
    base.save(tif, format="TIFF")
    run_cli(["--clean", tif, "--level=standard"])
    with Image.open(tif) as im:
        assert im.format == "TIFF", f"TIFF in-place clean wrote {im.format}"

    gif = tmp / "anim.gif"
    base.convert("P").save(gif, format="GIF")
    before = gif.read_bytes()
    proc = run_cli(["--clean", gif, "--level=standard"], check=False)
    assert proc.returncode != 0, "GIF cannot be purified losslessly and must be rejected"
    assert gif.read_bytes() == before, "rejected GIF must be left untouched"

    webp = tmp / "photo.webp"
    base.save(webp, format="WEBP", quality=90)
    raw = webp.read_bytes()
    def riff_chunk(fourcc: bytes, data: bytes) -> bytes:
        return fourcc + struct.pack("<I", len(data)) + data + (b"\x00" if len(data) & 1 else b"")
    body = raw[12:] + riff_chunk(b"qqWM", b"PRIVATE_TRACKING_CHUNK") + riff_chunk(b"EXIF", b"Exif\x00\x00ID")
    webp.write_bytes(b"RIFF" + struct.pack("<I", 4 + len(body)) + b"WEBP" + body)
    proc = run_cli(["--clean", webp, "--level=standard"])
    cleaned = webp.read_bytes()
    assert cleaned[:4] == b"RIFF" and cleaned[8:12] == b"WEBP", "WebP must stay WebP"
    assert b"PRIVATE_TRACKING_CHUNK" not in cleaned, "unknown/private WebP chunk survived (whitelist)"
    assert b"Exif" not in cleaned
    assert "only metadata was removed" in proc.stdout, proc.stdout
    print("  PASS: containers match file names; GIF rejected untouched; WebP whitelisted.")


# ---------------------------------------------------------------------------
# Test 9: Mark-of-the-Web (Zone.Identifier) and file identity survive cleaning
# ---------------------------------------------------------------------------
def test_motw_preserved(tmp: Path):
    print("[Test 9] Mark-of-the-Web preserved on in-place and copy cleaning...")
    src = tmp / "downloaded.png"
    make_synthetic_ui_screenshot(160, 120).save(src)
    with open(str(src) + ":Zone.Identifier", "w") as f:
        f.write("[ZoneTransfer]\nZoneId=3\nHostUrl=https://example.invalid/\n")
    ctime_before = os.stat(src).st_birthtime if hasattr(os.stat(src), "st_birthtime") else os.stat(src).st_ctime
    time.sleep(0.05)
    run_cli(["--clean", src, "--level=standard"])
    with open(str(src) + ":Zone.Identifier") as f:
        assert "ZoneId=3" in f.read(), "in-place cleaning dropped Zone.Identifier"
    ctime_after = os.stat(src).st_birthtime if hasattr(os.stat(src), "st_birthtime") else os.stat(src).st_ctime
    assert abs(ctime_after - ctime_before) < 1e-3, "in-place cleaning changed the file creation time"

    copy_out = tmp / "downloaded_clean.png"
    run_cli(["--clean", src, copy_out, "--level=metadata"])
    with open(str(copy_out) + ":Zone.Identifier") as f:
        assert "ZoneId=3" in f.read(), "cleaned copy lost the Mark-of-the-Web"
    print("  PASS: Zone.Identifier and creation time preserved.")


# ---------------------------------------------------------------------------
# Test 10: Colour-critical JPEG segments
# ---------------------------------------------------------------------------
def test_jpeg_color_segments(tmp: Path):
    print("[Test 10] JPEG APP14 Adobe kept; ICC kept only when KeepColorProfile=1...")
    base = make_synthetic_ui_screenshot(160, 120)
    raw = tmp / "cmyk_like.jpg"
    base.save(raw, format="JPEG", quality=92)
    data = raw.read_bytes()
    app14 = b"\xFF\xEE" + struct.pack(">H", 2 + 12) + b"Adobe\x00\x64\x00\x00\x00\x00\x01"
    icc_payload = b"ICC_PROFILE\x00\x01\x01" + b"FAKEICC" * 4
    app2 = b"\xFF\xE2" + struct.pack(">H", 2 + len(icc_payload)) + icc_payload
    exif = b"\xFF\xE1" + struct.pack(">H", 2 + 14) + b"Exif\x00\x00TRACE_ID"
    src = tmp / "color_segments.jpg"
    src.write_bytes(data[:2] + app14 + app2 + exif + data[2:])

    out_keep = tmp / "color_keep.jpg"
    run_cli(["--clean", src, out_keep, "--level=metadata", "--verify"])
    segs, _ = inspect_jpeg_segments(out_keep.read_bytes())
    assert "0xEE" in segs, "APP14 Adobe colour transform segment was removed"
    assert "0xE2" in segs, "ICC profile should be kept with KeepColorProfile=1"
    assert "0xE1" not in segs

    out_strip = tmp / "color_strip.jpg"
    run_cli(["--clean", src, out_strip, "--level=metadata", "--strip-color-profile", "--verify"])
    segs, _ = inspect_jpeg_segments(out_strip.read_bytes())
    assert "0xEE" in segs and "0xE2" not in segs and "0xE1" not in segs, segs
    print("  PASS: APP14 preserved, ICC handling follows KeepColorProfile.")


def run_unit_tests():
    print("[Test 11] C++ unit tests (clipboard policy, wildcard matching)...")
    exe = REPO_ROOT / "build" / "unit_tests.exe"
    assert exe.exists(), f"{exe} missing; build.ps1 builds it"
    proc = subprocess.run([str(exe)], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print("    " + proc.stdout.strip().replace("\n", "\n    "))
    assert proc.returncode == 0, proc.stderr
    print("  PASS: unit tests passed.")


def main():
    if not CLI_EXE.exists() or not GUARD_EXE.exists():
        print(f"ERROR: Executables missing in {BIN_DIR}. Run build.ps1 first.", file=sys.stderr)
        sys.exit(1)

    with tempfile.TemporaryDirectory(prefix="qqss_verify_") as td:
        tmp = Path(td)
        test_metadata_and_eof_stripping(tmp)
        test_lsb_stego_removal(tmp)
        test_alpha_stego_removal(tmp)
        test_enterprise_screen_watermark(tmp)
        test_dwt_dct_blind_watermark(tmp)
        test_visual_quality(tmp)
        test_cli_config_and_guard(tmp)
        test_format_consistency(tmp)
        test_motw_preserved(tmp)
        test_jpeg_color_segments(tmp)
    run_unit_tests()

    print("\nALL 11 VERIFICATION SUITES PASSED!")


if __name__ == "__main__":
    main()
