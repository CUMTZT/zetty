#!/usr/bin/env python3
"""Generate bundled raster icons for zerminal.

The icons used by Qt style sheets (check marks, combo arrows) and the
application icon are rendered here with PyQt5 so the repository has no build
time image-generation dependency. Run from the repository root:

    python3 scripts/generate-icons.py
"""

import struct
from pathlib import Path

from PyQt5.QtCore import QBuffer, QByteArray, QIODevice, QPointF, QRectF, Qt
from PyQt5.QtGui import (
    QColor,
    QImage,
    QLinearGradient,
    QPainter,
    QPainterPath,
    QPen,
)

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / "assets"
ICONS = ASSETS / "icons"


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


def make_app_icon(size: int = 256) -> QImage:
    image = QImage(size, size, QImage.Format_ARGB32)
    image.fill(Qt.transparent)
    painter = QPainter(image)
    painter.setRenderHint(QPainter.Antialiasing, True)

    inset = size * 0.055
    rect = QRectF(inset, inset, size - 2 * inset, size - 2 * inset)
    radius = size * 0.23
    gradient = QLinearGradient(rect.topLeft(), rect.bottomRight())
    gradient.setColorAt(0.0, QColor("#4f8cff"))
    gradient.setColorAt(0.52, QColor("#7a6cff"))
    gradient.setColorAt(1.0, QColor("#b678ff"))
    path = QPainterPath()
    path.addRoundedRect(rect, radius, radius)
    painter.fillPath(path, gradient)

    # Subtle highlight at the top.
    painter.save()
    painter.setClipPath(path)
    highlight = QLinearGradient(rect.topLeft(), QPointF(rect.left(), rect.top() + size * 0.45))
    highlight.setColorAt(0.0, QColor(255, 255, 255, 55))
    highlight.setColorAt(1.0, QColor(255, 255, 255, 0))
    painter.fillRect(rect, highlight)
    painter.restore()

    # Stylised prompt: a chevron and an underscore, forming a terminal glyph.
    pen = QPen(QColor("#ffffff"))
    pen.setWidthF(size * 0.085)
    pen.setCapStyle(Qt.RoundCap)
    pen.setJoinStyle(Qt.RoundJoin)
    painter.setPen(pen)
    left = rect.left() + size * 0.24
    top = rect.top() + size * 0.30
    mid = rect.top() + size * 0.50
    bottom = rect.top() + size * 0.70
    chevron = QPainterPath()
    chevron.moveTo(left, top)
    chevron.lineTo(left + size * 0.20, mid)
    chevron.lineTo(left, bottom)
    painter.drawPath(chevron)
    cursor_y = top + size * 0.98
    painter.drawLine(QPointF(rect.left() + size * 0.42, cursor_y),
                     QPointF(rect.left() + size * 0.70, cursor_y))
    painter.end()
    return image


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
    save(make_check(48), ICONS / "check.png")
    for theme, color in (("dark", "#a0abc3"), ("light", "#566176")):
        save(make_chevron(48, "down", color), ICONS / f"chevron-down-{theme}.png")
        save(make_chevron(48, "up", color), ICONS / f"chevron-up-{theme}.png")


if __name__ == "__main__":
    main()
