#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""从 ui.cpp / main.cpp 里提取所有中文字，渲染成 14px 1bpp 点阵，生成 src/cnfont.h + src/cnfont.cpp。

用法（在工程根目录）：
    python tools/gen_cnfont.py

依赖：pillow、Windows 自带 simhei.ttf。改了界面文字后重跑一次即可。
"""
import os
import re
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = [os.path.join(ROOT, "src", "ui.cpp"), os.path.join(ROOT, "src", "main.cpp")]

FONT_PATH = "C:/Windows/Fonts/simhei.ttf"
PX = 15            # 字身高度（也是行高基准）
BASELINE = 12      # 在 15 行里的基线位置
THRESHOLD = 128

CJK = re.compile(r"[\u3000-\u303f\u4e00-\u9fff\uff00-\uffef]")


def collect_chars():
    chars = set()
    for path in SRC:
        with open(path, encoding="utf-8") as f:
            for line in f:
                # 跳过注释行，注释里的中文不需要点阵
                s = line.strip()
                if s.startswith("//") or s.startswith("*") or s.startswith("/*"):
                    continue
                for ch in CJK.findall(line):
                    chars.add(ch)
    return sorted(chars)


def render(ch, font):
    adv = int(round(font.getlength(ch)))
    if adv <= 0:
        adv = PX
    w = adv
    img = Image.new("L", (w, PX), 255)
    d = ImageDraw.Draw(img)
    d.text((0, BASELINE), ch, font=font, fill=0, anchor="ls")
    px = img.load()
    rows = []
    nbytes = (w + 7) // 8
    for y in range(PX):
        row = bytearray(nbytes)
        for x in range(w):
            if px[x, y] < THRESHOLD:
                row[x >> 3] |= 0x80 >> (x & 7)
        rows.append(bytes(row))
    return adv, w, b"".join(rows)


def main():
    chars = collect_chars()
    if not chars:
        print("没找到中文，检查 src/ui.cpp 是否已改")
        return 1
    font = ImageFont.truetype(FONT_PATH, PX)

    entries = []
    blob = bytearray()
    for ch in chars:
        adv, w, data = render(ch, font)
        entries.append((ord(ch), w, adv, len(blob)))
        blob += data

    if len(blob) > 65535:
        print("点阵太大：%d 字节" % len(blob))
        return 1

    h_path = os.path.join(ROOT, "src", "cnfont.h")
    with open(h_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("// 自动生成，勿手改：python tools/gen_cnfont.py\n")
        f.write("#pragma once\n#include <stdint.h>\n\n")
        f.write("#define CN_FONT_H %d\n\n" % PX)
        f.write("typedef struct {\n"
                "  uint32_t cp;   // Unicode\n"
                "  uint8_t w;     // 位图宽（像素）\n"
                "  uint8_t adv;   // 步进宽（像素）\n"
                "  uint16_t off;  // 在 CN_BLOB 里的偏移\n"
                "} CnGlyph;\n\n")
        f.write("extern const CnGlyph CN_GLYPHS[];\n")
        f.write("extern const uint16_t CN_GLYPHS_COUNT;\n")
        f.write("extern const uint8_t CN_BLOB[];\n")

    c_path = os.path.join(ROOT, "src", "cnfont.cpp")
    with open(c_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("// 自动生成，勿手改：python tools/gen_cnfont.py\n")
        f.write("#include \"cnfont.h\"\n\n")
        f.write("const uint8_t CN_BLOB[] = {\n")
        for i in range(0, len(blob), 16):
            f.write("  " + ", ".join("0x%02X" % b for b in blob[i:i + 16]) + ",\n")
        f.write("};\n\n")
        f.write("const CnGlyph CN_GLYPHS[] = {\n")
        for cp, w, adv, off in entries:
            f.write("  {0x%04X, %d, %d, %d},\n" % (cp, w, adv, off))
        f.write("};\n\n")
        f.write("const uint16_t CN_GLYPHS_COUNT = %d;\n" % len(entries))

    print("字数 %d，点阵 %d 字节（%.1f KB）" % (len(entries), len(blob), len(blob) / 1024))
    print("写入 src/cnfont.h / src/cnfont.cpp")
    print("字符：" + "".join(chars))
    return 0


if __name__ == "__main__":
    sys.exit(main())
