# -*- coding: utf-8 -*-
"""把「电费」页的版面画成 PNG，方便不烧板子先看排版。

注意：这是近似预览——真正显示时用的是 GT30L32S4W 字库芯片里的点阵
（ASCII 6x12 / 8x16 / 12x24 / 16x32，汉字 12x12 / 16x16），这里用
Windows 字体按同样的字格宽度摆放，只用来检查坐标和有没有重叠。

用法（项目根目录）：
  python tools/preview_energy_page.py [输出路径]
默认输出 docs/energy_page_preview.png
"""

import os
import sys

from PIL import Image, ImageDraw, ImageFont

W, H = 296, 152
MARGIN = 2
HEADER = (2, 2, W - MARGIN, 22)      # 顶部黑底圆角条
PLOT = (38, 86, 288, 120)            # 曲线区域

FONT_DIR = r"C:\Windows\Fonts"
CJK_CANDIDATES = ["msyh.ttc", "simhei.ttf", "simsun.ttc", "Deng.ttf"]
MONO_CANDIDATES = ["consola.ttf", "cour.ttf", "DejaVuSansMono.ttf"]


def load_font(names, size):
    for name in names:
        path = os.path.join(FONT_DIR, name)
        if os.path.exists(path):
            return ImageFont.truetype(path, size)
    return ImageFont.load_default()


CJK = load_font(CJK_CANDIDATES, 12)
CJK16 = load_font(CJK_CANDIDATES, 16)
MONO6 = load_font(MONO_CANDIDATES, 12)
MONO8 = load_font(MONO_CANDIDATES, 15)
MONO12 = load_font(MONO_CANDIDATES, 22)
MONO16 = load_font(MONO_CANDIDATES, 28)


def draw_cell_text(draw, x, y, text, ascii_w, ascii_font, cjk_w, cjk_font, fill="black", cell_h=12):
    """按「每个 ASCII 固定 ascii_w 宽、每个汉字固定 cjk_w 宽」摆字。"""
    cx = x
    for ch in text:
        if ord(ch) < 0x80:
            w = ascii_w
            font = ascii_font
        else:
            w = cjk_w
            font = cjk_font
        draw.text((cx + w / 2.0, y + cell_h / 2.0), ch, font=font, fill=fill, anchor="mm")
        cx += w
    return cx


def load_points():
    """模拟 24h 采样：缓慢下降 + 一次充值跳变，最后停在 99.31。"""
    pts = []
    value = 10600
    for i in range(28):
        if i == 20:
            value += 1500          # 充了 15 元
        value -= (i * 7 + 11)
        pts.append((i * 50, value))
    pts[-1] = (pts[-1][0], 9931)
    return pts


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join("docs", "energy_page_preview.png")
    os.makedirs(os.path.dirname(out), exist_ok=True)

    img = Image.new("RGB", (W, H), "white")
    d = ImageDraw.Draw(img)

    # 顶部标题栏
    d.rounded_rectangle(HEADER, radius=7, fill="black")
    draw_cell_text(d, HEADER[0] + 7, HEADER[1] + 3, "电费", 8, MONO8, 16, CJK16, "white", 16)
    room = "房间 624"
    room_w = sum(8 if ord(c) < 0x80 else 16 for c in room)
    draw_cell_text(d, HEADER[2] - 7 - room_w, HEADER[1] + 3, room, 8, MONO8, 16, CJK16, "white", 16)

    # 左侧余额
    draw_cell_text(d, 6, 26, "表内剩余", 6, MONO6, 12, CJK)
    draw_cell_text(d, 6, 40, "99.31", 16, MONO16, 16, CJK16, "black", 32)
    draw_cell_text(d, 6 + 16 * 5 + 3, 48, "元", 8, MONO8, 16, CJK16, "black", 16)

    # 右侧信息
    draw_cell_text(d, 120, 27, "电表--在线", 6, MONO6, 12, CJK)
    draw_cell_text(d, 120, 42, "阀门 分闸", 6, MONO6, 12, CJK)
    draw_cell_text(d, 120, 57, "抄表 12-10 10:22", 6, MONO6, 12, CJK)
    draw_cell_text(d, 120, 72, "更新 13:20", 6, MONO6, 12, CJK)

    # 曲线
    x0, y0, x1, y1 = PLOT
    d.line([(x0, y0), (x0, y1)], fill="black")
    d.line([(x0, y1), (x1, y1)], fill="black")
    for k in range(1, 4):
        gy = y1 - (y1 - y0) * k / 4.0
        for gx in range(x0 + 1, x1, 6):
            d.line([(gx, gy), (min(gx + 3, x1), gy)], fill="#999999")

    pts = load_points()
    vmin = min(p[1] for p in pts)
    vmax = max(p[1] for p in pts)
    if vmax - vmin < 100:
        mid = (vmax + vmin) // 2
        vmin, vmax = mid - 50, mid + 50
    span = vmax - vmin
    vmin -= span // 10
    vmax += span // 10
    span = vmax - vmin

    def money(c):
        return "%d.%02d" % (c // 100, c % 100)

    for k, label in ((0, money(vmax)), (1, money(vmin))):
        text = label.split(".")[0] if span >= 1000 else ("%d.%d" % (int(label.split(".")[0]), int(label.split(".")[1][0])))
        w = len(text) * 6
        draw_cell_text(d, x0 - 4 - w, (y0 - 6 if k == 0 else y1 - 6), text, 6, MONO6, 12, CJK)

    coords = []
    for i, (_, v) in enumerate(pts):
        x = x0 + (x1 - x0) * i / (len(pts) - 1)
        y = y1 - (y1 - y0) * (v - vmin) / span
        coords.append((x, y))
    d.line(coords, fill="black", width=2)
    lx, ly = coords[-1]
    d.ellipse([lx - 2, ly - 2, lx + 2, ly + 2], fill="black")

    # 底部
    for x in range(MARGIN + 4, W - MARGIN - 5, 6):
        d.line([(x, 130), (min(x + 3, W - MARGIN - 5), 130)], fill="black")
    draw_cell_text(d, MARGIN + 5, 133, "今日用 1.23 元  采样 28 次", 6, MONO6, 12, CJK)
    for i in range(5):
        cx = W - MARGIN - 4 - (4 - i) * 10
        d.ellipse([cx - 2, 142 - 2, cx + 2, 142 + 2],
                  outline="black", width=1,
                  fill="black" if i == 4 else "white")

    img = img.resize((W * 3, H * 3), Image.NEAREST)
    img.save(out)
    print("saved", out)


if __name__ == "__main__":
    main()
