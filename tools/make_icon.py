# -*- coding: utf-8 -*-
"""从 src/stemdeck/gui/assets/app.svg 渲染多尺寸图标，打包成 app.ico 与 app.png。

    python tools/make_icon.py

- 渲染：PySide6 的 QSvgRenderer（无外部依赖）
- 打包：手写 ICO 容器；≤64 用 BMP 条目（兼容性最好），≥128 用 PNG 条目（体积小）
- 改图标只改 app.svg，改完重跑本脚本；app.ico / app.png 是生成物，随仓提交
"""
import os
import struct
import sys

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

from PySide6 import QtCore, QtGui, QtSvg  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.normpath(os.path.join(HERE, "..", "src", "stemdeck", "gui", "assets"))
SVG = os.path.join(ASSETS, "app.svg")
ICO = os.path.join(ASSETS, "app.ico")
PNG = os.path.join(ASSETS, "app.png")
SIZES = [16, 24, 32, 48, 64, 128, 256]
BMP_MAX = 64          # 这个尺寸及以下写 BMP 条目，以上写 PNG 条目


def render(size):
    renderer = QtSvg.QSvgRenderer(SVG)
    if not renderer.isValid():
        raise SystemExit("SVG 解析失败：%s" % SVG)
    img = QtGui.QImage(size, size, QtGui.QImage.Format_ARGB32)
    img.fill(QtCore.Qt.transparent)
    painter = QtGui.QPainter(img)
    painter.setRenderHint(QtGui.QPainter.Antialiasing, True)
    renderer.render(painter)
    painter.end()
    return img


def png_bytes(img):
    buf = QtCore.QBuffer()
    buf.open(QtCore.QIODevice.WriteOnly)
    img.save(buf, "PNG")
    return bytes(buf.data())


def bmp_bytes(img):
    """32 位 BGRA、底向上、带 AND 掩码的 ICO 内嵌 BMP。"""
    img = img.convertToFormat(QtGui.QImage.Format_ARGB32)
    w, h = img.width(), img.height()
    bpl = img.bytesPerLine()
    ptr = img.constBits()
    raw = bytes(ptr)                                      # PySide6 直接给 memoryview
    rows = [raw[y * bpl:y * bpl + w * 4] for y in range(h - 1, -1, -1)]
    xor = b"".join(rows)                                  # Qt 的 ARGB32 在内存里就是 BGRA
    mask_row = ((w + 31) // 32) * 4
    and_mask = b"\x00" * (mask_row * h)                   # 全不透明
    header = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0,
                         len(xor) + len(and_mask), 0, 0, 0, 0)
    return header + xor + and_mask


def build_ico(images):
    entries = []
    for size, img in images:
        data = bmp_bytes(img) if size <= BMP_MAX else png_bytes(img)
        entries.append((size, data))

    header = struct.pack("<HHH", 0, 1, len(entries))
    offset = 6 + 16 * len(entries)
    dirs, blobs = b"", b""
    for size, data in entries:
        dim = 0 if size >= 256 else size                  # 0 表示 256
        dirs += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(data), offset)
        blobs += data
        offset += len(data)
    return header + dirs + blobs


def main():
    if not os.path.isfile(SVG):
        raise SystemExit("找不到 %s" % SVG)
    app = QtGui.QGuiApplication.instance() or QtGui.QGuiApplication(sys.argv)
    images = [(s, render(s)) for s in SIZES]

    with open(ICO, "wb") as f:
        f.write(build_ico(images))
    images[-1][1].save(PNG, "PNG")                        # 256 预览图

    print("写出 %s（%d 字节，%d 个尺寸）" % (ICO, os.path.getsize(ICO), len(SIZES)))
    print("写出 %s（%d 字节）" % (PNG, os.path.getsize(PNG)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
