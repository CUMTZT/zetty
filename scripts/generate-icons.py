#!/usr/bin/env python3
"""Generate bundled raster icons for zerminal.

The icons used by Qt style sheets (check marks, combo arrows) and the
application icon are rendered here with PyQt5 so the repository has no build
time image-generation dependency. Run from the repository root:

    python3 scripts/generate-icons.py
"""

import math
import struct
from pathlib import Path

from PyQt5.QtCore import QBuffer, QIODevice, QPointF, QRectF, Qt
from PyQt5.QtGui import QColor, QImage, QPainter, QPainterPath, QPolygonF, QPen

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / "assets"
ICONS = ASSETS / "icons"

# Application icon artwork.  The tile is a superellipse (squircle) with the
# white "Z_" terminal glyph; coordinates are in a 1254px reference canvas.
APP_ICON_CANVAS = 1254.0
APP_TILE = (626.0, 625.5, 562.0, 562.5, 4.4)
APP_TILE_COLOR = "#1C1C1D"
APP_GLYPH_COLOR = "#F8F9F8"
APP_GLYPH_RECTS = (
    (328, 407, 690, 469),
    (321, 759, 684, 820),
    (735, 759, 954, 820),
)
APP_GLYPH_POLYGONS = (
    ((598, 469), (688, 469), (421, 759), (330, 759)),
)


def save(image: QImage, path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    image.save(str(path))
    print("wrote", path.relative_to(ROOT))


def write_icns(image: QImage, path: Path) -> None:
    """Pack a 1024px source image into a macOS .icns container.

    Modern ICNS chunks can store PNG data directly.  Use the standard
    pixel-size types so Finder, Dock and LaunchServices pick the best icon.
    """
    chunks = []
    for kind, size in (
        ("icp4", 16),
        ("icp5", 32),
        ("icp6", 64),
        ("ic07", 128),
        ("ic08", 256),
        ("ic09", 512),
        ("ic10", 1024),
        ("ic11", 32),
        ("ic12", 64),
        ("ic13", 256),
        ("ic14", 512),
    ):
        scaled = image.scaled(size, size, Qt.KeepAspectRatio, Qt.SmoothTransformation)
        buffer = QBuffer()
        buffer.open(QIODevice.WriteOnly)
        if not scaled.save(buffer, "PNG"):
            raise RuntimeError(f"could not encode {size}px icon")
        data = bytes(buffer.data())
        buffer.close()
        chunks.append(kind.encode("ascii") + struct.pack(">I", len(data) + 8) + data)
    total = 8 + sum(len(chunk) for chunk in chunks)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"icns" + struct.pack(">I", total) + b"".join(chunks))
    print("wrote", path.relative_to(ROOT))


def write_ico(icns: Path, path: Path) -> None:
    """Reuse the existing PNG representations for Windows Explorer."""
    data = icns.read_bytes()
    images = []
    pos = 8
    while pos < len(data):
        kind, length = struct.unpack_from(">4sI", data, pos)
        if kind in (b"icp4", b"icp5", b"icp6", b"ic07", b"ic08"):
            images.append(data[pos + 8:pos + length])
        pos += length
    entries = []
    offset = 6 + 16 * len(images)
    for png in images:
        width, height = struct.unpack_from(">II", png, 16)
        entries.append(struct.pack("<BBBBHHII", width % 256, height % 256, 0, 0,
                                   1, 32, len(png), offset))
        offset += len(png)
    path.write_bytes(struct.pack("<HHH", 0, 1, len(images)) + b"".join(entries + images))
    print("wrote", path.relative_to(ROOT))


def _superellipse_points(count: int = 240) -> list:
    cx, cy, a, b, exponent = APP_TILE
    points = []
    for i in range(count):
        angle = 2.0 * math.pi * i / count
        cosine, sine = math.cos(angle), math.sin(angle)
        x = cx + a * math.copysign(abs(cosine) ** (2.0 / exponent), cosine)
        y = cy + b * math.copysign(abs(sine) ** (2.0 / exponent), sine)
        points.append((x, y))
    return points


def make_app_icon(size: int = 256) -> QImage:
    image = QImage(size, size, QImage.Format_ARGB32)
    image.fill(Qt.transparent)
    painter = QPainter(image)
    painter.setRenderHint(QPainter.Antialiasing, True)

    scale = size / APP_ICON_CANVAS
    polygon = QPolygonF([QPointF(x * scale, y * scale)
                         for x, y in _superellipse_points()])
    path = QPainterPath()
    path.addPolygon(polygon)
    path.closeSubpath()
    painter.fillPath(path, QColor(APP_TILE_COLOR))

    glyphColor = QColor(APP_GLYPH_COLOR)
    for left, top, right, bottom in APP_GLYPH_RECTS:
        painter.fillRect(QRectF(left * scale, top * scale,
                                (right - left) * scale, (bottom - top) * scale),
                         glyphColor)
    for points in APP_GLYPH_POLYGONS:
        glyph = QPainterPath()
        glyph.moveTo(points[0][0] * scale, points[0][1] * scale)
        for x, y in points[1:]:
            glyph.lineTo(x * scale, y * scale)
        glyph.closeSubpath()
        painter.fillPath(glyph, glyphColor)
    painter.end()
    return image


def write_app_svg(path: Path) -> None:
    def coords(points) -> str:
        return " ".join(f"{x:.2f},{y:.2f}" for x, y in points)

    tile = coords(_superellipse_points())
    lines = [
        '<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256"'
        ' viewBox="0 0 1254 1254">',
        f'  <polygon points="{tile}" fill="{APP_TILE_COLOR}"/>',
    ]
    for left, top, right, bottom in APP_GLYPH_RECTS:
        lines.append(
            f'  <rect x="{left}" y="{top}" width="{right - left}"'
            f' height="{bottom - top}" fill="{APP_GLYPH_COLOR}"/>')
    for points in APP_GLYPH_POLYGONS:
        lines.append(
            f'  <polygon points="{coords(points)}" fill="{APP_GLYPH_COLOR}"/>')
    lines.append("</svg>")
    path.write_text("\n".join(lines) + "\n")
    print("wrote", path.relative_to(ROOT))


def make_check(size: int = 48, color: str = "#ffffff") -> QImage:
    image = QImage(size, size, QImage.Format_ARGB32)
    image.fill(Qt.transparent)
    painter = QPainter(image)
    painter.setRenderHint(QPainter.Antialiasing, True)
    pen = QPen(QColor(color))
    pen.setWidthF(size * 0.13)
    pen.setCapStyle(Qt.RoundCap)
    pen.setJoinStyle(Qt.RoundJoin)
    painter.setPen(pen)
    path = QPainterPath()
    path.moveTo(size * 0.22, size * 0.52)
    path.lineTo(size * 0.41, size * 0.71)
    path.lineTo(size * 0.79, size * 0.30)
    painter.drawPath(path)
    painter.end()
    return image


def make_chevron(size: int, direction: str, color: str) -> QImage:
    image = QImage(size, size, QImage.Format_ARGB32)
    image.fill(Qt.transparent)
    painter = QPainter(image)
    painter.setRenderHint(QPainter.Antialiasing, True)
    pen = QPen(QColor(color))
    pen.setWidthF(size * 0.13)
    pen.setCapStyle(Qt.RoundCap)
    pen.setJoinStyle(Qt.RoundJoin)
    painter.setPen(pen)
    path = QPainterPath()
    if direction == "down":
        path.moveTo(size * 0.22, size * 0.36)
        path.lineTo(size * 0.50, size * 0.64)
        path.lineTo(size * 0.78, size * 0.36)
    else:
        path.moveTo(size * 0.22, size * 0.64)
        path.lineTo(size * 0.50, size * 0.36)
        path.lineTo(size * 0.78, size * 0.64)
    painter.drawPath(path)
    painter.end()
    return image


def main() -> None:
    save(make_app_icon(256), ASSETS / "zerminal.png")
    write_icns(make_app_icon(1024), ASSETS / "zerminal.icns")
    write_ico(ASSETS / "zerminal.icns", ASSETS / "zerminal.ico")
    write_app_svg(ASSETS / "zerminal.svg")
    save(make_check(48), ICONS / "check.png")
    for theme, color in (("dark", "#a0abc3"), ("light", "#566176")):
        save(make_chevron(48, "down", color), ICONS / f"chevron-down-{theme}.png")
        save(make_chevron(48, "up", color), ICONS / f"chevron-up-{theme}.png")


if __name__ == "__main__":
    main()
