"""生成登录界面 / 开屏动画 / 版本选择 三张设计稿。

只用于方案评审，不参与构建。配色与 shared/qt/style/Theme.h 对齐：
accent #D5B56B · accent-hi #E9CD8A · accent-lo #B9954C
page #101012 · card #19191C · border #35332D · text #F0EDE6 · dim #A49E90 · faint #6D685F

用法：python login-screen.py   → 同目录输出 *.png
"""

from __future__ import annotations

import math
import os

from PIL import Image, ImageDraw, ImageFilter, ImageFont

OUT = os.path.dirname(os.path.abspath(__file__))

PAGE = (16, 16, 18)
PAGE_LO = (12, 12, 14)
CARD = (25, 25, 28)
BORDER = (53, 51, 45)
TEXT = (240, 237, 230)
DIM = (164, 158, 144)
FAINT = (109, 104, 95)
ACCENT = (213, 181, 107)
ACCENT_HI = (233, 205, 138)
ACCENT_LO = (185, 149, 76)
DANGER = (229, 72, 77)
OK = (83, 197, 131)

CN = "C:/Windows/Fonts/msyh.ttc"
CN_BOLD = "C:/Windows/Fonts/msyhbd.ttc"
LATIN = "C:/Windows/Fonts/bahnschrift.ttf"
LATIN_ALT = "C:/Windows/Fonts/segoeuib.ttf"


def font(path: str, size: int) -> ImageFont.FreeTypeFont:
    try:
        return ImageFont.truetype(path, size)
    except OSError:
        return ImageFont.truetype(CN, size)


def vgrad(size, top, bottom):
    w, h = size
    img = Image.new("RGB", (1, h))
    px = img.load()
    for y in range(h):
        t = y / max(1, h - 1)
        px[0, y] = tuple(round(top[i] + (bottom[i] - top[i]) * t) for i in range(3))
    return img.resize((w, h), Image.BILINEAR)


def glow(size, center, radius, color, alpha=70, falloff=2.2):
    """径向柔光，叠在 layer 上。"""
    w, h = size
    small = 128
    layer = Image.new("L", (small, small), 0)
    d = ImageDraw.Draw(layer)
    cx = center[0] / w * small
    cy = center[1] / h * small
    r = radius / w * small
    steps = 26
    for i in range(steps, 0, -1):
        t = i / steps
        a = int(alpha * (1 - t) ** falloff)
        rr = r * t
        d.ellipse([cx - rr, cy - rr * (w / h), cx + rr, cy + rr * (w / h)], fill=a)
    layer = layer.resize((w, h), Image.BICUBIC).filter(ImageFilter.GaussianBlur(radius / 6))
    color_layer = Image.new("RGB", (w, h), color)
    out = Image.new("RGB", (w, h), (0, 0, 0))
    out.paste(color_layer, (0, 0), layer)
    return out, layer


def over(base: Image.Image, color_img: Image.Image, mask: Image.Image):
    return Image.composite(color_img, base, mask)


def tracked(draw, xy, text, fnt, fill, tracking=0):
    x, y = xy
    for ch in text:
        draw.text((x, y), ch, font=fnt, fill=fill)
        x += draw.textlength(ch, font=fnt) + tracking
    return x


def text_w(draw, text, fnt, tracking=0):
    return sum(draw.textlength(c, font=fnt) + tracking for c in text) - (tracking if text else 0)


def rounded(draw, box, r, fill=None, outline=None, width=1):
    draw.rounded_rectangle(box, radius=r, fill=fill, outline=outline, width=width)


def hairlines(img, box, color=ACCENT, alpha=38):
    layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    x0, y0, x1, y1 = box
    d.line([(x0, y0), (x1, y0)], fill=color + (alpha,), width=1)
    d.line([(x0, y1), (x1, y1)], fill=color + (alpha,), width=1)
    return Image.alpha_composite(img.convert("RGBA"), layer).convert("RGB")


# ---------------------------------------------------------------- login ----


def login(w=1440, h=900):
    img = vgrad((w, h), (18, 18, 21), (10, 10, 12))
    draw = ImageDraw.Draw(img)

    split = 872

    # 左侧：品牌场
    g, mask = glow((w, h), (430, 400), 760, ACCENT_LO, alpha=52, falloff=2.6)
    img = over(img, g, mask)
    draw = ImageDraw.Draw(img)

    # 同心弧
    arc = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ad = ImageDraw.Draw(arc)
    for i, r in enumerate((190, 250, 320, 400, 490)):
        a = max(10, 34 - i * 5)
        ad.arc([430 - r, 400 - r, 430 + r, 400 + r], start=-58, end=238,
               fill=ACCENT + (a,), width=1)
    ad.arc([430 - 150, 400 - 150, 430 + 150, 400 + 150], start=118, end=300,
           fill=ACCENT_HI + (60,), width=2)
    img = Image.alpha_composite(img.convert("RGBA"), arc).convert("RGB")
    draw = ImageDraw.Draw(img)

    # 标志：菱形 + 内切
    cx, cy = 430, 400
    dia = [(cx, cy - 78), (cx + 78, cy), (cx, cy + 78), (cx - 78, cy)]
    draw.polygon(dia, outline=ACCENT + (0,) if False else None)
    draw.line(dia + [dia[0]], fill=ACCENT_HI, width=2)
    draw.line([(cx, cy - 44), (cx + 44, cy), (cx, cy + 44), (cx - 44, cy), (cx, cy - 44)],
              fill=ACCENT + (150,) if False else ACCENT, width=1)
    draw.ellipse([cx - 5, cy - 5, cx + 5, cy + 5], fill=ACCENT_HI)

    # 字标
    f_mark = font(LATIN, 46)
    word = "APOTHEOSIS"
    tw = text_w(draw, word, f_mark, tracking=10)
    tracked(draw, ((430 - tw / 2), 528), word, f_mark, TEXT, tracking=10)
    f_sub = font(CN, 15)
    sub = "本地视觉控制平台"
    sw = text_w(draw, sub, f_sub, tracking=6)
    tracked(draw, ((430 - sw / 2), 596), sub, f_sub, FAINT, tracking=6)
    draw.line([(430 - 28, 640), (430 + 28, 640)], fill=ACCENT + (0,) if False else (90, 78, 52), width=1)

    # 底部：中性信息，不含任何功能/模块
    f_tiny = font(CN, 12)
    draw.text((64, h - 58), "© 2026  Janopsis", font=f_tiny, fill=(70, 68, 63))
    draw.text((64, h - 38), "build [BUILD_ID] · 未登录", font=font(LATIN_ALT, 11), fill=(62, 60, 56))

    # 分隔
    shade = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sd = ImageDraw.Draw(shade)
    sd.rectangle([split - 1, 0, split, h], fill=(53, 51, 45, 190))
    for i in range(120):
        a = int(46 * (1 - i / 120))
        sd.rectangle([split - 1, h / 2 - 220 + i * 3.6, split, h / 2 - 220 + i * 3.6 + 4],
                     fill=ACCENT + (a,))
    img = Image.alpha_composite(img.convert("RGBA"), shade).convert("RGB")
    draw = ImageDraw.Draw(img)

    # 右侧：登录卡
    card_w, card_h = 432, 486
    x0 = split + (w - split - card_w) // 2
    y0 = (h - card_h) // 2 - 8
    shadow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ImageDraw.Draw(shadow).rounded_rectangle(
        [x0 + 2, y0 + 14, x0 + card_w - 2, y0 + card_h + 16], radius=20, fill=(0, 0, 0, 150))
    img = Image.alpha_composite(img.convert("RGBA"), shadow.filter(ImageFilter.GaussianBlur(22))).convert("RGB")
    draw = ImageDraw.Draw(img)

    rounded(draw, [x0, y0, x0 + card_w, y0 + card_h], 18, fill=CARD, outline=(44, 42, 38), width=1)
    # 顶部金线
    draw.line([(x0 + 24, y0), (x0 + card_w - 24, y0)], fill=ACCENT_LO, width=2)

    px = x0 + 40
    draw.text((px, y0 + 44), "登录", font=font(CN_BOLD, 26), fill=TEXT)
    draw.text((px, y0 + 86), "请使用管理员分配的账号", font=font(CN, 13), fill=FAINT)

    # 输入框
    def field(top, label, value, secret=False, focused=False):
        draw.text((px, top), label, font=font(CN, 12), fill=DIM)
        box = [px, top + 22, x0 + card_w - 40, top + 74]
        rounded(draw, box, 10, fill=(20, 20, 23),
                outline=ACCENT if focused else (58, 56, 50), width=2 if focused else 1)
        if focused:
            draw.line([(box[0] + 12, box[3] - 1), (box[0] + 74, box[3] - 1)], fill=ACCENT, width=2)
        if secret:
            dots = "•" * len(value)
            draw.text((box[0] + 16, box[1] + 15), dots, font=font(CN, 18), fill=TEXT)
        else:
            draw.text((box[0] + 16, box[1] + 15), value, font=font(CN, 16), fill=TEXT)
        return box

    field(y0 + 128, "账号", "yg_operator")
    fbox = field(y0 + 208, "密码", "············", secret=True, focused=True)
    # 光标
    draw.line([(fbox[0] + 130, fbox[1] + 18), (fbox[0] + 130, fbox[3] - 18)], fill=ACCENT_HI, width=2)

    # 记住账号 + 忘记密码
    ry = y0 + 296
    rounded(draw, [px, ry, px + 15, ry + 15], 4, fill=(38, 36, 31), outline=ACCENT_LO, width=1)
    draw.line([(px + 3, ry + 8), (px + 7, ry + 12), (px + 13, ry + 3)], fill=ACCENT_HI, width=2)
    draw.text((px + 24, ry - 1), "记住账号", font=font(CN, 12), fill=DIM)
    tip = "忘记密码请联系管理员"
    draw.text((x0 + card_w - 40 - text_w(draw, tip, font(CN, 12)), ry - 1), tip, font=font(CN, 12), fill=FAINT)

    # 主按钮
    by = y0 + 332
    btn = [px, by, x0 + card_w - 40, by + 50]
    grad = vgrad((btn[2] - btn[0], btn[3] - btn[1]), ACCENT_HI, ACCENT_LO)
    mask = Image.new("L", grad.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, grad.size[0] - 1, grad.size[1] - 1], radius=10, fill=255)
    img.paste(grad, (btn[0], btn[1]), mask)
    draw = ImageDraw.Draw(img)
    f_btn = font(CN_BOLD, 16)
    label = "登  录"
    lw = text_w(draw, label, f_btn, tracking=2)
    draw.text((btn[0] + (btn[2] - btn[0] - lw) / 2, by + 14), label, font=f_btn, fill=(25, 25, 28),
              spacing=4)
    # 箭头
    ax = btn[2] - 30
    draw.line([(ax - 10, by + 25), (ax, by + 25)], fill=(25, 25, 28), width=2)
    draw.line([(ax - 4, by + 20), (ax, by + 25)], fill=(25, 25, 28), width=2)
    draw.line([(ax - 4, by + 30), (ax, by + 25)], fill=(25, 25, 28), width=2)

    # 状态行
    sy = y0 + 402
    draw.ellipse([px, sy + 4, px + 7, sy + 11], fill=OK)
    draw.text((px + 15, sy), "已建立安全连接 · 证书指纹已固定", font=font(CN, 11), fill=FAINT)
    sy2 = sy + 26
    draw.text((px, sy2), "账号或密码错误（示例错误态）", font=font(CN, 11), fill=DANGER)

    # 卡片底部
    draw.line([(px, y0 + card_h - 46), (x0 + card_w - 40, y0 + card_h - 46)],
              fill=(38, 36, 33), width=1)
    draw.text((px, y0 + card_h - 34), "v[CLIENT_VERSION]",
              font=font(LATIN_ALT, 11), fill=(84, 80, 73))
    draw.text((x0 + card_w - 40 - text_w(draw, "无自助注册", font(CN, 11)), y0 + card_h - 34),
              "无自助注册", font=font(CN, 11), fill=(84, 80, 73))

    return img


# ---------------------------------------------------------------- splash ---


def splash(w=1280, h=720):
    img = vgrad((w, h), (13, 13, 15), (7, 7, 8))
    g, mask = glow((w, h), (w / 2, h / 2 - 30), 900, ACCENT_LO, alpha=46, falloff=2.9)
    img = over(img, g, mask)

    # 星点
    star = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sd = ImageDraw.Draw(star)
    seed = 20261028
    for i in range(170):
        seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
        x = seed % w
        seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
        y = seed % h
        seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
        a = 12 + seed % 46
        sd.point((x, y), fill=(240, 237, 230, a))
    img = Image.alpha_composite(img.convert("RGBA"), star).convert("RGB")

    layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    cx, cy = w / 2, h / 2 - 40

    # 旋转外环（用弧段模拟扫光）
    for i, r in enumerate((150, 172, 205)):
        d.arc([cx - r, cy - r, cx + r, cy + r], 0, 360, fill=(213, 181, 107, 26), width=1)
    d.arc([cx - 150, cy - 150, cx + 150, cy + 150], -84, 24, fill=(233, 205, 138, 210), width=2)
    d.arc([cx - 172, cy - 172, cx + 172, cy + 172], 150, 214, fill=(233, 205, 138, 120), width=1)

    # 标志
    dia = [(cx, cy - 62), (cx + 62, cy), (cx, cy + 62), (cx - 62, cy)]
    d.line(dia + [dia[0]], fill=(233, 205, 138, 255), width=2)
    d.line([(cx, cy - 34), (cx + 34, cy), (cx, cy + 34), (cx - 34, cy), (cx, cy - 34)],
           fill=(213, 181, 107, 170), width=1)
    d.ellipse([cx - 6, cy - 6, cx + 6, cy + 6], fill=(240, 237, 230, 255))

    # 字标
    img = Image.alpha_composite(img.convert("RGBA"), layer).convert("RGB")
    draw = ImageDraw.Draw(img)
    f_mark = font(LATIN, 54)
    word = "APOTHEOSIS"
    tw = text_w(draw, word, f_mark, tracking=14)
    tracked(draw, (cx - tw / 2, cy + 96), word, f_mark, TEXT, tracking=14)
    f_sub = font(CN, 14)
    sub = "正在加载 v[CLIENT_VERSION]"
    sw = text_w(draw, sub, f_sub, tracking=4)
    tracked(draw, (cx - sw / 2, cy + 176), sub, f_sub, FAINT, tracking=4)

    # 进度条
    bar_w, bar_h = 320, 3
    bx, by = cx - bar_w / 2, cy + 232
    draw.rounded_rectangle([bx, by, bx + bar_w, by + bar_h], radius=2, fill=(38, 36, 33))
    done = int(bar_w * 0.62)
    draw.rounded_rectangle([bx, by, bx + done, by + bar_h], radius=2, fill=ACCENT_HI)
    # 进度头光点
    head = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ImageDraw.Draw(head).ellipse([bx + done - 26, by - 26, bx + done + 26, by + 26],
                                 fill=(233, 205, 138, 90))
    img = Image.alpha_composite(img.convert("RGBA"), head.filter(ImageFilter.GaussianBlur(12))).convert("RGB")
    draw = ImageDraw.Draw(img)
    draw.ellipse([bx + done - 3, by - 2, bx + done + 3, by + 5], fill=(255, 246, 222))

    draw.text((cx - text_w(draw, "校验 · 解压 · 启动", font(CN, 11)) / 2, by + 20),
              "校验 · 解压 · 启动", font=font(CN, 11), fill=(84, 80, 73))
    draw.text((w - 46 - text_w(draw, "ESC 跳过动画", font(CN, 11)), h - 44),
              "ESC 跳过动画", font=font(CN, 11), fill=(70, 68, 63))
    return img


# ---------------------------------------------------------------- versions --


def versions(w=620, h=470):
    img = vgrad((w, h), (24, 24, 27), (18, 18, 21))
    shadow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    img = Image.alpha_composite(img.convert("RGBA"), shadow).convert("RGB")
    draw = ImageDraw.Draw(img)
    draw.rectangle([0, 0, w - 1, h - 1], outline=(48, 46, 41))

    draw.text((28, 26), "版本通道", font=font(CN_BOLD, 18), fill=TEXT)
    draw.text((28, 56), "切换后需要重启，会话保留", font=font(CN, 12), fill=FAINT)
    draw.line([(28, 84), (w - 28, 84)], fill=(44, 42, 38), width=1)

    rows = [
        ("v2.0.4", "稳定", "最新", "48.2 MB", "2026-10-24", True, True),
        ("v2.0.3", "稳定", "", "47.9 MB", "2026-10-05", True, False),
        ("v2.0.2", "归档", "已下架", "47.1 MB", "2026-09-18", False, False),
    ]
    y = 100
    for ver, ch, badge, size, date, allowed, current in rows:
        box = [20, y, w - 20, y + 92]
        rounded(draw, box, 12, fill=(28, 28, 31) if allowed else (22, 22, 25),
                outline=ACCENT_LO if current else (44, 42, 38), width=2 if current else 1)
        fv = font(LATIN, 17)
        draw.text((40, y + 18), ver, font=fv, fill=TEXT if allowed else (109, 104, 95))

        # 通道 chip
        cw = 46
        rounded(draw, [40 + 62, y + 20, 40 + 62 + cw, y + 42], 5,
                fill=(38, 36, 31) if allowed else (30, 30, 33))
        draw.text((40 + 62 + 8, y + 22), ch, font=font(CN, 11),
                  fill=ACCENT_HI if allowed else FAINT)
        if badge:
            bw = 34 if badge != "已下架" else 46
            rounded(draw, [40 + 62 + cw + 8, y + 20, 40 + 62 + cw + 8 + bw, y + 42], 5,
                    fill=(48, 42, 30) if allowed else (34, 34, 37))
            draw.text((40 + 62 + cw + 14, y + 22), badge, font=font(CN, 11),
                      fill=ACCENT_HI if allowed else FAINT)

        draw.text((40, y + 54), f"{size} · {date}", font=font(CN, 11), fill=(109, 104, 95))
        if current:
            draw.text((40, y + 72), "当前运行", font=font(CN, 11), fill=OK)

        # 右侧动作
        if current:
            draw.text((w - 44 - text_w(draw, "运行中", font(CN, 12)), y + 32), "运行中",
                      font=font(CN, 12), fill=(109, 104, 95))
        elif allowed:
            btn = [w - 116, y + 28, w - 40, y + 64]
            rounded(draw, btn, 8, fill=(38, 36, 31), outline=ACCENT_LO, width=1)
            draw.text((btn[0] + 22, btn[1] + 8), "切换", font=font(CN, 13), fill=ACCENT_HI)
        else:
            draw.text((w - 44 - text_w(draw, "不可选", font(CN, 12)), y + 32), "不可选",
                      font=font(CN, 12), fill=(74, 70, 64))
        y += 104

    draw.line([(28, h - 62), (w - 28, h - 62)], fill=(44, 42, 38), width=1)
    draw.text((28, h - 46), "版本由服务端策略下发 · 客户端不缓存判断结果",
              font=font(CN, 11), fill=(84, 80, 73))
    return img


def main():
    for name, image in (("login", login()), ("splash", splash()), ("version-switch", versions())):
        path = os.path.join(OUT, f"{name}.png")
        image.save(path)
        print("wrote", path, image.size)


if __name__ == "__main__":
    main()
