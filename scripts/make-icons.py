#!/usr/bin/env python3
"""Render the Curuk app icon for every OS from one geometry (stdlib only).

Writes platform/windows/curuk.ico (BMP entries for XP, PNG 256 for Vista+),
platform/linux/curuk-{48,256}.png, curuk.svg and curuk_icon.h, and on macOS
platform/macos/Curuk.icns through iconutil. Run from the repo root; the
outputs are committed, so builds do not need Python.
"""
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

# Overlay palette (src/panel.c).
BG_TOP, BG_BOTTOM = (0x30, 0x44, 0x5A), (0x1D, 0x2A, 0x38)
GRID = (0xEE, 0xF4, 0xFA)
ACCENT = (0xFF, 0xB8, 0x6C)
ROPE = (0x8B, 0xE9, 0xFD)
COLS, ROWS = 5, 4
INNER = (0.17, 0.24, 0.83, 0.76)  # x0, y0, x1, y1 in unit space, y down
HOT = (3, 1)                       # highlighted cell


def sd_round_box(px, py, cx, cy, hw, hh, r):
    qx, qy = abs(px - cx) - hw + r, abs(py - cy) - hh + r
    return math.hypot(max(qx, 0), max(qy, 0)) + min(max(qx, qy), 0) - r


def sd_segment(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay
    t = max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy)))
    return math.hypot(px - ax - t * dx, py - ay - t * dy)


def render(size):
    """RGBA rows, premultiplied-free, top to bottom."""
    s = float(size)
    small = size <= 24
    x0, y0, x1, y1 = (v * s for v in INNER)
    cw, ch = (x1 - x0) / COLS, (y1 - y0) / ROWS
    hx0, hy0 = x0 + HOT[0] * cw, y0 + HOT[1] * ch
    aim = (hx0 + cw / 2, hy0 + ch / 2)
    stroke = max(1.0, s * 0.028)
    line = max(1.0, s * 0.012)
    rows = []
    for j in range(size):
        row = bytearray()
        py = j + 0.5
        for i in range(size):
            px = i + 0.5
            # Background tile with a soft vertical gradient.
            d = sd_round_box(px, py, s / 2, s / 2, s * 0.46, s * 0.46, s * 0.2)
            a = max(0.0, min(1.0, 0.5 - d))
            if a == 0:
                row += b"\0\0\0\0"
                continue
            t = py / s
            c = [BG_TOP[k] + (BG_BOTTOM[k] - BG_TOP[k]) * t for k in range(3)]

            def over(col, cov):
                for k in range(3):
                    c[k] = c[k] + (col[k] - c[k]) * cov

            # Highlighted cell.
            d = sd_round_box(px, py, hx0 + cw / 2, hy0 + ch / 2, cw / 2, ch / 2, 0)
            over(ACCENT, max(0.0, min(1.0, 0.5 - d)))
            if not small:
                # Inner grid lines.
                for k in range(1, COLS):
                    gx = x0 + k * cw
                    d = sd_segment(px, py, gx, y0, gx, y1) - line / 2
                    over(GRID, 0.35 * max(0.0, min(1.0, 0.5 - d)))
                for k in range(1, ROWS):
                    gy = y0 + k * ch
                    d = sd_segment(px, py, x0, gy, x1, gy) - line / 2
                    over(GRID, 0.35 * max(0.0, min(1.0, 0.5 - d)))
            # Region frame.
            d = abs(sd_round_box(px, py, (x0 + x1) / 2, (y0 + y1) / 2,
                                 (x1 - x0) / 2, (y1 - y0) / 2, 0)) - stroke / 2
            over(ACCENT if small else GRID, max(0.0, min(1.0, 0.5 - d)))
            # Aim: a ring on large sizes, a dot where a ring would blur.
            dist = math.hypot(px - aim[0], py - aim[1])
            if size >= 64:
                ring_r = min(cw, ch) * 0.24
                d = abs(dist - ring_r) - stroke * 0.85
                over(BG_BOTTOM, 0.7 * max(0.0, min(1.0, 0.5 - d)))
                d = abs(dist - ring_r) - stroke * 0.4
                over(ROPE, max(0.0, min(1.0, 0.5 - d)))
            else:
                d = dist - max(1.0, min(cw, ch) * 0.2)
                over(BG_BOTTOM, max(0.0, min(1.0, 0.5 - d)))
            row += bytes((int(c[0] + 0.5), int(c[1] + 0.5), int(c[2] + 0.5), int(a * 255 + 0.5)))
        rows.append(bytes(row))
    return rows


def png(rows, size):
    raw = b"".join(b"\0" + r for r in rows)

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def ico_bmp(rows, size):
    """32-bit BGRA DIB plus AND mask: the entry format Windows XP reads."""
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    pixels = bytearray()
    for r in reversed(rows):
        for i in range(size):
            red, green, blue, alpha = r[4 * i:4 * i + 4]
            pixels += bytes((blue, green, red, alpha))
    stride = ((size + 31) // 32) * 4
    mask = bytearray()
    for r in reversed(rows):
        bits = bytearray(stride)
        for i in range(size):
            if r[4 * i + 3] == 0:
                bits[i // 8] |= 0x80 >> (i % 8)
        mask += bits
    return header + bytes(pixels) + bytes(mask)


def write_ico(path, entries):
    out = struct.pack("<HHH", 0, 1, len(entries))
    offset = 6 + 16 * len(entries)
    blobs = []
    for size, blob in entries:
        dim = 0 if size >= 256 else size
        out += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
        blobs.append(blob)
    with open(path, "wb") as f:
        f.write(out + b"".join(blobs))


SVG = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256">
  <defs><linearGradient id="bg" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0" stop-color="#30445A"/><stop offset="1" stop-color="#1D2A38"/>
  </linearGradient></defs>
  <rect x="10.24" y="10.24" width="235.52" height="235.52" rx="51.2" fill="url(#bg)"/>
  <rect x="{hx:.2f}" y="{hy:.2f}" width="{cw:.2f}" height="{ch:.2f}" fill="#FFB86C"/>
  <g stroke="#EEF4FA" stroke-opacity="0.35" stroke-width="3.07">{grid}</g>
  <rect x="{x0:.2f}" y="{y0:.2f}" width="{w:.2f}" height="{h:.2f}" fill="none" stroke="#EEF4FA" stroke-width="7.17"/>
  <circle cx="{ax:.2f}" cy="{ay:.2f}" r="{r:.2f}" fill="none" stroke="#1D2A38" stroke-opacity="0.7" stroke-width="12.19"/>
  <circle cx="{ax:.2f}" cy="{ay:.2f}" r="{r:.2f}" fill="none" stroke="#8BE9FD" stroke-width="5.73"/>
</svg>
"""


def svg():
    s = 256.0
    x0, y0, x1, y1 = (v * s for v in INNER)
    cw, ch = (x1 - x0) / COLS, (y1 - y0) / ROWS
    grid = "".join('<line x1="%.2f" y1="%.2f" x2="%.2f" y2="%.2f"/>' % (x0 + k * cw, y0, x0 + k * cw, y1)
                   for k in range(1, COLS))
    grid += "".join('<line x1="%.2f" y1="%.2f" x2="%.2f" y2="%.2f"/>' % (x0, y0 + k * ch, x1, y0 + k * ch)
                    for k in range(1, ROWS))
    hx, hy = x0 + HOT[0] * cw, y0 + HOT[1] * ch
    return SVG.format(hx=hx, hy=hy, cw=cw, ch=ch, grid=grid, x0=x0, y0=y0, w=x1 - x0, h=y1 - y0,
                      ax=hx + cw / 2, ay=hy + ch / 2, r=min(cw, ch) * 0.24)


def main():
    cache = {}

    def get(n):
        if n not in cache:
            cache[n] = render(n)
        return cache[n]

    write_ico("platform/windows/curuk.ico",
              [(n, ico_bmp(get(n), n)) for n in (16, 24, 32, 48)] + [(256, png(get(256), 256))])
    os.makedirs("platform/linux", exist_ok=True)
    for n in (48, 256):
        with open("platform/linux/curuk-%d.png" % n, "wb") as f:
            f.write(png(get(n), n))
    with open("platform/linux/curuk.svg", "w") as f:
        f.write(svg())
    # The same SVG inside the binary, for `curuk install` (no data files needed).
    with open("platform/linux/curuk_icon.h", "w") as f:
        f.write("/* Generated by scripts/make-icons.py from platform/linux/curuk.svg. */\n")
        f.write("static const char CURUK_ICON_SVG[] =\n")
        for line in svg().splitlines():
            f.write('    "%s\\n"\n' % line.replace("\\", "\\\\").replace('"', '\\"'))
        f.write("    ;\n")
    if sys.platform == "darwin" and shutil.which("iconutil"):
        tmp = tempfile.mkdtemp()
        try:
            iconset = os.path.join(tmp, "Curuk.iconset")
            os.mkdir(iconset)
            for n in (16, 32, 128, 256, 512):
                for scale in (1, 2):
                    with open(os.path.join(iconset, "icon_%dx%d%s.png" % (n, n, "@2x" if scale == 2 else "")),
                              "wb") as f:
                        f.write(png(get(n * scale), n * scale))
            subprocess.check_call(["iconutil", "-c", "icns", "-o", "platform/macos/Curuk.icns", iconset])
        finally:
            shutil.rmtree(tmp)
    else:
        print("iconutil not found: platform/macos/Curuk.icns left unchanged", file=sys.stderr)


if __name__ == "__main__":
    main()
