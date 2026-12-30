"""Generate the dark and white tiles for light and dark Windows shells.

Pure standard library. Usage: python tools/make_icon.py resources/AstraDesk.ico
"""
import math
from pathlib import Path
import struct
import sys
import zlib


def png_bytes(width, height, rgba):
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw.extend(rgba[y * width * 4:(y + 1) * width * 4])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr)
            + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def smooth(edge0, edge1, x):
    if edge0 == edge1:
        return 0.0 if x < edge0 else 1.0
    t = max(0.0, min(1.0, (x - edge0) / (edge1 - edge0)))
    return t * t * (3.0 - 2.0 * t)


def mix(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(len(a)))


def star_alpha(x, y, cx, cy, radius, power=0.55, soft=0.035):
    """Concave four-point star: (|dx|/r)^p + (|dy|/r)^p <= 1."""
    dx = abs(x - cx) / radius
    dy = abs(y - cy) / radius
    v = (dx ** power + dy ** power) ** (1.0 / power)
    return 1.0 - smooth(1.0 - soft, 1.0 + soft, v)


def render(size, white=False):
    ss = 4
    n = size * ss
    out = bytearray(size * size * 4)
    bg_top = (255, 255, 255) if white else (22, 26, 36)
    bg_bottom = (246, 248, 255) if white else (11, 13, 18)
    border = (206, 214, 228) if white else (44, 52, 70)
    accent_top = (59, 106, 234) if white else (150, 190, 255)
    accent_bottom = (28, 48, 137) if white else (79, 110, 255)
    accent_soft = (76, 112, 220) if white else (120, 160, 255)
    center = (16, 30, 81) if white else (240, 246, 255)

    for py in range(size):
        for px in range(size):
            r = g = b = a = 0.0
            for sy in range(ss):
                for sx in range(ss):
                    x = (px * ss + sx + 0.5) / n
                    y = (py * ss + sy + 0.5) / n
                    # rounded square
                    inset = 0.055
                    radius = 0.21
                    qx = max(abs(x - 0.5) - (0.5 - inset - radius), 0.0)
                    qy = max(abs(y - 0.5) - (0.5 - inset - radius), 0.0)
                    dist = math.hypot(qx, qy) - radius
                    alpha = 1.0 - smooth(-0.004, 0.004, dist)
                    if alpha <= 0.0:
                        continue
                    # interior colour
                    col = mix(bg_top, bg_bottom, y)
                    # subtle inner border
                    ring = smooth(0.004, 0.0, abs(dist + 0.012)) * 0.55
                    col = mix(col, border, ring)
                    # main sparkle, slightly lower-left of centre
                    s1 = star_alpha(x, y, 0.46, 0.55, 0.34, 0.52, 0.05)
                    # small companion sparkle
                    s2 = star_alpha(x, y, 0.735, 0.265, 0.105, 0.55, 0.07)
                    s = max(s1, s2)
                    if s > 0.0:
                        grad = mix(accent_top, accent_bottom, min(1.0, max(0.0, (y - 0.2) / 0.62)))
                        col = mix(col, grad, s)
                        # bright core
                        core = star_alpha(x, y, 0.46, 0.55, 0.17, 0.52, 0.12)
                        col = mix(col, center, core * 0.55)
                    # faint horizon line ("desk")
                    if 0.66 < y < 0.685 and 0.24 < x < 0.62:
                        col = mix(col, accent_soft, 0.45 * (1.0 - abs(x - 0.43) / 0.19))
                    r += col[0] * alpha
                    g += col[1] * alpha
                    b += col[2] * alpha
                    a += alpha
            if a > 0.0:
                idx = (py * size + px) * 4
                out[idx] = int(round(r / a))
                out[idx + 1] = int(round(g / a))
                out[idx + 2] = int(round(b / a))
                out[idx + 3] = int(round(255.0 * a / (ss * ss)))
    return bytes(out)


def write_icon(target, white):
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    images = [(s, png_bytes(s, s, render(s, white))) for s in sizes]
    header = struct.pack("<HHH", 0, 1, len(images))
    entries = b""
    offset = 6 + 16 * len(images)
    for s, data in images:
        entries += struct.pack("<BBBBHHII", s if s < 256 else 0, s if s < 256 else 0,
                               0, 0, 1, 32, len(data), offset)
        offset += len(data)
    with open(target, "wb") as f:
        f.write(header + entries + b"".join(d for _, d in images))
    print(f"wrote {target} ({offset} bytes)")


if __name__ == "__main__":
    target = Path(sys.argv[1] if len(sys.argv) > 1 else "resources/AstraDesk.ico")
    write_icon(target, False)
    write_icon(target.with_name(target.stem + "White.ico"), True)
