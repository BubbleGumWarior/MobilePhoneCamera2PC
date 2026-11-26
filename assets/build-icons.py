"""Builds every app icon from the generated artwork assets/bubblelink-icon-source.webp (1024x1024,
a navy rounded tile with white corners outside it).

Writes:
  assets/bubblelink-1024.png          full-bleed square (corners filled with the background) - master
  assets/bubblelink-512.png           Google Play store icon (Play applies its own rounding)
  assets/bubblelink-rounded-1024.png  rounded tile with transparent corners (Windows, Microsoft Store)
  assets/bubblelink-store-300.png     Microsoft Store logo
  assets/bubblelink.ico               Windows icon, 16-256 px (exe, window, tray, installer)
  android/app/src/main/res/drawable-nodpi/ic_launcher_art.png   launcher artwork (432 px)

Needs only Python 3 and ffmpeg on PATH:  python assets/build-icons.py
"""
import math
import pathlib
import struct
import subprocess
import tempfile

ASSETS = pathlib.Path(__file__).resolve().parent
ROOT = ASSETS.parent
SOURCE = ASSETS / "bubblelink-icon-source.webp"
SIZE = 1024
RADIUS = 208  # corner radius of the tile in the source artwork (measured)
BEVEL = 8     # width of the light rim the artwork draws just inside the tile's edge


def ffmpeg(*args, data=None):
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", *args], input=data, check=True)


def decode_rgb(path):
    with tempfile.TemporaryDirectory() as tmp:
        raw = pathlib.Path(tmp) / "src.rgb"
        ffmpeg("-i", str(path), "-vf", f"scale={SIZE}:{SIZE}", "-f", "rawvideo", "-pix_fmt", "rgb24", str(raw))
        return bytearray(raw.read_bytes())


def write_png(path, raw, pix_fmt, size=SIZE, out_size=None):
    vf = [] if not out_size or out_size == size else ["-vf", f"scale={out_size}:{out_size}:flags=lanczos"]
    ffmpeg("-f", "rawvideo", "-pix_fmt", pix_fmt, "-s", f"{size}x{size}", "-i", "-", *vf,
           "-pix_fmt", "rgba" if pix_fmt == "rgba" else "rgb24", str(path), data=bytes(raw))


def corner_distance(x, y):
    """Distance past the rounded-corner arc (>0 = outside the tile), or None if not in a corner square."""
    cx = RADIUS if x < RADIUS else (SIZE - 1 - RADIUS if x > SIZE - 1 - RADIUS else None)
    cy = RADIUS if y < RADIUS else (SIZE - 1 - RADIUS if y > SIZE - 1 - RADIUS else None)
    if cx is None or cy is None:
        return None
    return math.hypot(x - cx, y - cy) - RADIUS


def edge_inset(row):
    """How far the tile's edge is from the image side on this row (0 on the straight part)."""
    if row < RADIUS:
        dy = RADIUS - row
    elif row > SIZE - 1 - RADIUS:
        dy = row - (SIZE - 1 - RADIUS)
    else:
        return 0.0
    return RADIUS - math.sqrt(max(0.0, RADIUS * RADIUS - dy * dy))


def reference(rgb, x, y):
    """Background colour for a corner pixel: the same rows, just inside the tile's edge."""
    # Average a short run of pixels over neighbouring rows so the fill has no streaks; each row's
    # samples start inside the tile on *that* row (so none pick up the white outside).
    total = [0, 0, 0]
    n = 0
    for ry in range(max(0, y - 3), min(SIZE, y + 4)):
        inset = edge_inset(ry) + BEVEL + 2
        for step in range(16):
            rx = int(inset) + step if x < SIZE // 2 else int(SIZE - 1 - inset) - step
            i = (ry * SIZE + rx) * 3
            for k in range(3):
                total[k] += rgb[i + k]
            n += 1
    return bytes(round(t / n) for t in total)


def main():
    rgb = decode_rgb(SOURCE)
    full = bytearray(rgb)                      # full-bleed RGB
    rounded = bytearray(SIZE * SIZE * 4)       # RGBA with transparent corners
    for y in range(SIZE):
        for x in range(SIZE):
            i3, i4 = (y * SIZE + x) * 3, (y * SIZE + x) * 4
            d = corner_distance(x, y)
            color = rgb[i3:i3 + 3]
            alpha = 255
            if d is not None and d > -BEVEL:
                # Outside the tile, and the artwork's light bevel just inside its edge: fade to the
                # plain background so neither the white corners nor the bevel arc show.
                ref = reference(rgb, x, y)
                t = min(1.0, (d + BEVEL) / BEVEL)
                color = bytes(round(color[k] * (1 - t) + ref[k] * t) for k in range(3))
                alpha = round(255 * min(1.0, max(0.0, 0.5 - d)))
            elif min(x, y, SIZE - 1 - x, SIZE - 1 - y) < BEVEL:
                # Straight edges: the same bevel runs along them; take the colour from just inside.
                ix = min(max(x, BEVEL), SIZE - 1 - BEVEL)
                iy = min(max(y, BEVEL), SIZE - 1 - BEVEL)
                j = (iy * SIZE + ix) * 3
                color = rgb[j:j + 3]
            full[i3:i3 + 3] = color
            rounded[i4:i4 + 3] = color
            rounded[i4 + 3] = alpha

    write_png(ASSETS / "bubblelink-1024.png", full, "rgb24")
    write_png(ASSETS / "bubblelink-512.png", full, "rgb24", out_size=512)
    write_png(ASSETS / "bubblelink-rounded-1024.png", rounded, "rgba")
    write_png(ASSETS / "bubblelink-store-300.png", rounded, "rgba", out_size=300)
    art = ROOT / "android/app/src/main/res/drawable-nodpi/ic_launcher_art.png"
    art.parent.mkdir(parents=True, exist_ok=True)
    write_png(art, full, "rgb24", out_size=432)

    # Windows .ico with PNG-compressed entries (Vista+).
    sizes = [16, 24, 32, 48, 64, 128, 256]
    pngs = []
    with tempfile.TemporaryDirectory() as tmp:
        for s in sizes:
            p = pathlib.Path(tmp) / f"{s}.png"
            write_png(p, rounded, "rgba", out_size=s)
            pngs.append(p.read_bytes())
    header = struct.pack("<HHH", 0, 1, len(sizes))
    entries, offset = b"", 6 + 16 * len(sizes)
    for s, data in zip(sizes, pngs):
        dim = 0 if s >= 256 else s
        entries += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    (ASSETS / "bubblelink.ico").write_bytes(header + entries + b"".join(pngs))
    print("icons written")


if __name__ == "__main__":
    main()
