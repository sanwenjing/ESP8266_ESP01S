#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""生成 GB2312 一级汉字（3755 字）+ 源码中文字的点阵，输出 src/cnfont.h + src/cnfont.cpp。

用法（在工程根目录）：
    python tools/gen_cnfont.py            # 全量（默认）
    python tools/gen_cnfont.py --slim     # 只收源码里的字（省 Flash，缺字会画空白）

为什么默认全量：早期只收源码字面量 + 白名单，用户远程喊话时只要出现表外的字，
屏上就是一块空白——"三""好"这种常用字都能缺，看着像乱码。补一次字要重烧一次，
不划算。3755 字点阵约 110KB，Flash 从 677KB 涨到 790KB（分区 1.3MB），完全放得下。

依赖：pillow、Windows 自带 simhei.ttf。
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


def gb2312_level1():
    """GB2312 一级汉字：区 16–55（0xB0A1–0xD7F9），3755 字，按拼音排。"""
    out = []
    for hi in range(0xB0, 0xD8):
        for lo in range(0xA1, 0xFF):
            try:
                out.append(bytes([hi, lo]).decode("gb2312"))
            except UnicodeDecodeError:
                continue
    return out


def collect_chars(slim=False):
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
    if not slim:
        chars.update(gb2312_level1())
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
    slim = "--slim" in sys.argv
    chars = collect_chars(slim)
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

    if len(blob) > 262144:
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
                "  uint32_t off;  // 在 CN_BLOB 里的偏移（全量字库超 64KB，必须 32 位）\n"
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
