#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
生成 docs/接线图.svg —— 改线就改这里的数据，然后重跑本脚本。
用法： python tools/draw_wiring.py
"""

import os

W, H = 1120, 700


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def rect(x, y, w, h, fill, stroke, rx=8, sw=1.5, dash=None):
    d = f' stroke-dasharray="{dash}"' if dash else ""
    return (f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" '
            f'fill="{fill}" stroke="{stroke}" stroke-width="{sw}"{d}/>')


def text(x, y, s, size=14, color="#222", anchor="start", weight="normal", family="sans-serif"):
    return (f'<text x="{x}" y="{y}" font-family="{family}" font-size="{size}" '
            f'fill="{color}" text-anchor="{anchor}" font-weight="{weight}">{esc(s)}</text>')


def line(x1, y1, x2, y2, color="#333", sw=2, dash=None):
    d = f' stroke-dasharray="{dash}"' if dash else ""
    return (f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{color}" '
            f'stroke-width="{sw}"{d}/>')


def dot(x, y, color="#333", r=4):
    return f'<circle cx="{x}" cy="{y}" r="{r}" fill="{color}"/>'


parts = []
parts.append(f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" '
             f'viewBox="0 0 {W} {H}">')
parts.append(rect(0, 0, W, H, "#ffffff", "#ffffff", rx=0, sw=0))
parts.append(text(40, 48, "uart_bridge 接线图（ESP-01S）", 24, "#111", weight="bold"))
parts.append(text(40, 74, "主机可以是任意带 UART 的设备；下面以 ESP32-C3 的脚号举例。"
                          "换主机只换 TX/RX 两根线，规则不变。", 13, "#666"))

# ---------- 主机 ----------
HX, HY, HW, HH = 60, 120, 240, 300
parts.append(rect(HX, HY, HW, HH, "#f7f8fa", "#9aa4b2"))
parts.append(text(HX + 16, HY + 30, "主机（任意 UART）", 16, "#222", weight="bold"))
parts.append(text(HX + 16, HY + 52, "示例：ESP32-C3", 12, "#888"))
host_pins = [("RX", HY + 92, "GPIO20"), ("TX", HY + 140, "GPIO21"), ("GND", HY + 188, "GND")]
for name, y, alias in host_pins:
    parts.append(text(HX + HW - 74, y + 5, name, 15, "#111", weight="bold"))
    parts.append(text(HX + 16, y + 5, alias, 13, "#666"))
    parts.append(dot(HX + HW, y))

# ---------- 模块 ----------
MX, MY, MW, MH = 470, 100, 210, 340
parts.append(rect(MX, MY, MW, MH, "#eef4fd", "#2b7de9"))
parts.append(text(MX + MW / 2, MY + 30, "ESP-01S", 17, "#1a4f9c", anchor="middle", weight="bold"))
parts.append(text(MX + MW / 2, MY + 50, "3.3V / 8 脚", 12, "#5f7ea6", anchor="middle"))

left_pins = [("TX  (GPIO1)", MY + 92), ("RX  (GPIO3)", MY + 140), ("GND", MY + 188)]
for name, y in left_pins:
    parts.append(text(MX + 12, y + 5, name, 14, "#111"))
    parts.append(dot(MX, y))

right_pins = [
    ("VCC", MY + 92),
    ("CH_PD (EN)", MY + 132),
    ("GPIO2", MY + 232),
    ("GPIO0", MY + 272),
    ("RST", MY + 312),
]
for name, y in right_pins:
    parts.append(text(MX + MW - 12, y + 5, name, 14, "#111", anchor="end"))
    parts.append(dot(MX + MW, y))

# ---------- 数据线（交叉） ----------
for i, y in enumerate([HY + 92, HY + 140, HY + 188]):
    mid = [MY + 92, MY + 140, MY + 188][i]
    parts.append(line(HX + HW + 4, y, MX - 4, mid))

parts.append(text((HX + HW + MX) / 2, HY + 80, "主机 RX ← 模块 TX", 12, "#0a7d3b", anchor="middle"))
parts.append(text((HX + HW + MX) / 2, HY + 128, "主机 TX → 模块 RX", 12, "#0a7d3b", anchor="middle"))
parts.append(text((HX + HW + MX) / 2, HY + 176, "GND 必须共地", 12, "#c0392b", anchor="middle"))

# ---------- 电源 ----------
PX, PY, PW, PH = 810, 90, 250, 120
parts.append(rect(PX, PY, PW, PH, "#eefaf0", "#2e9e57"))
parts.append(text(PX + 16, PY + 28, "独立 3.3V 电源（LDO）", 15, "#1b6b3a", weight="bold"))
parts.append(text(PX + 16, PY + 52, "持续 150mA / 峰值 300mA", 12, "#4a7d5f"))
parts.append(text(PX + 16, PY + 74, "100~470uF + 0.1uF", 12, "#4a7d5f"))
parts.append(text(PX + 16, PY + 96, "不要从主机 3V3 取电", 12, "#c0392b"))
parts.append(dot(PX, PY + PH - 16))
parts.append(text(PX + 14, PY + PH - 12, "3V3", 13, "#1b6b3a", weight="bold"))

parts.append(line(MX + MW + 4, MY + 92, PX - 4, PY + PH - 16))
parts.append(line(MX + MW + 4, MY + 132, PX + 30, PY + PH - 16))
parts.append(text(PX - 6, MY + 78, "VCC / CH_PD 都接 3V3", 12, "#1b6b3a", anchor="end"))

# ---------- 重置键 ----------
KX, KY, KW = 810, 270, 250
parts.append(rect(KX, KY, KW, 96, "#fff6ea", "#d08b2c"))
parts.append(text(KX + 16, KY + 28, "重置键（轻触开关）", 15, "#8a5410", weight="bold"))
parts.append(text(KX + 16, KY + 52, "一端 GPIO2，一端 GND", 12, "#8a6a3c"))
parts.append(text(KX + 16, KY + 74, "按住 10 秒清凭据 / 30 秒出厂", 12, "#8a6a3c"))

parts.append(line(MX + MW + 4, MY + 232, KX - 4, KY + 48))
parts.append(dot(KX + 40, KY + 48))
parts.append(line(KX + 40, KY + 48, KX + 100, KY + 48))
parts.append(dot(KX + 100, KY + 48))
parts.append(text(700, MY + 210, "GPIO2", 12, "#8a5410"))

# 键的另一端下地
gx = KX + 100
parts.append(line(gx, KY + 48, gx, KY + 128))
parts.append(line(gx - 16, KY + 128, gx + 16, KY + 128))
parts.append(line(gx - 10, KY + 132, gx + 10, KY + 132))
parts.append(line(gx - 5,  KY + 136, gx + 5,  KY + 136))
parts.append(text(gx, KY + 158, "GND（与主机共地）", 12, "#c0392b", anchor="middle"))

# ---------- 烧录提示 ----------
BX, BY, BW, BH = 60, 470, 1000, 190
parts.append(rect(BX, BY, BW, BH, "#fdf7f7", "#d98a8a", dash="6,5"))
parts.append(text(BX + 18, BY + 30, "第一次烧录（唯一 UART 被数据口占用，必须拔线）", 16, "#a33", weight="bold"))
bl = [
    "1. USB-TTL（3.3V 电平版）TX→模块 RX、RX→模块 TX、GND 共地、3V3 接 VCC+CH_PD",
    "2. GPIO0 接 GND 进下载模式；烧完断开 GPIO0、复位一次",
    "3. 烧录期间必须把主机的 TX/RX 从模块上断开，否则主机的串口输出会干扰握手",
    "4. 主机是 5V TTL（UNO 之类）时，主机 TX → 模块 RX 这一路必须先分压（1k/2k）或电平转换，否则烧 RX",
    "5. 通电时不要按住重置键：GPIO2 上电为低会进不了启动",
]
for i, s in enumerate(bl):
    parts.append(text(BX + 18, BY + 62 + i * 24, s, 13, "#555"))

parts.append(text(BX + 18, BY + BH - 14,
                  "改线就改 tools/draw_wiring.py 里的数据后重跑，不要手绘截图。", 12, "#999"))

parts.append("</svg>")

here = os.path.dirname(os.path.abspath(__file__))
out = os.path.join(here, "..", "docs", "接线图.svg")
with open(out, "w", encoding="utf-8") as f:
    f.write("\n".join(parts))
print("written:", os.path.abspath(out))
