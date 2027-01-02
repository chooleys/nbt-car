#!/usr/bin/env python3
"""
Generates authentic BMW NBT EVO (ID5/ID6) OEM-style HmiMain3D resource archives:
  - headunit/hmi_assets/NbtCarlink_ALL_Texts.zip  (UTF-8 id=string locale files, branded CarLife+)
  - headunit/hmi_assets/NbtCarlink_ALL_Images.zip (OEM BMW ID6 63x54 & 549x484 transparent RGBA PNGs)

Iconography & dimensions matched directly to native BMW ID6 / NBT-AAD archives:
  - 56001.png (63x54 RGBA, transparent bg): Monochrome crisp white rounded CID display + CarPlay/CarLife+
    navigation play emblem with soft BMW ID6 drop shadow.
  - 56002.png (549x484 RGBA, feathered vignette): BMW ID6 right-hand split-preview dark feathered card
    with brushed-silver metallic gradient CarLife+ connected display emblem.
"""

import math
import os
import struct
import zipfile
import zlib

OUT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "hmi_assets"))

ZH_CN = """100000=中文 (简体)
1=CarLife+
2=CarLife+: 正在连接...
10=启动 CarLife+
11=强制停止
12=重启服务
13=等待手机自动连接...
14=打开 CarLife+
15=开机自动启动
16=关于
17=NBT-CarLink v1.3.5 (GPL-3.0 免费开源): 接入原车 CDS 鲨鱼鳍+惯导融合 GPS 与轮速，补全 CarLife+ 全部24个必填 GPS 字段并修正 WGS-84 格式，地库/隧道导航反哺真正生效\\n严禁倒卖或付费刷机，如付费购买即被骗！官方源：github.com/chooleys/nbt-car
23=设置
24=开机自动启动并全屏
25=虚拟光标模式 (无触屏备用)
26=使用 Wi-Fi Direct (wfd0)
29=安装防火墙规则 (PF)
30=检查防火墙规则 (PF)
31=卸载防火墙规则 (PF)
32=6WA 仪表盘导航显示
33=倒车自动切换倒车影像
34=原车车速+GPS反哺导航
35=自动切换日/夜模式
36=Wi-Fi SSH 开关 (172.16.222.1:22)
"""

EN_US = """100000=English (US)
1=CarLife+
2=CarLife+: Connecting...
10=Start CarLife+
11=Force Stop
12=Restart
13=Waiting for phone...
14=Open CarLife+
15=Start automatically
16=About
17=NBT-CarLink v1.3.5 (GPL-3.0 Free/Open-Source): Fuse BMW CDS shark-fin+DR GPS & wheel speed, complete all 24 required CarlifeCarGps fields with WGS-84 format=1 for tunnel/garage nav\\nNOT FOR SALE - if you paid for this software, you were scammed! github.com/chooleys/nbt-car
23=Settings
24=Auto start & fullscreen
25=Virtual Cursor Mode
26=Use Wi-Fi Direct (wfd0)
29=Install PF Rules
30=Check PF Rules
31=Uninstall PF Rules
32=6WA Cluster Navigation
33=Auto Reverse Camera Yield
34=Car Speed + GPS Nav Feed
35=Auto Day/Night Mode
36=Wi-Fi SSH (172.16.222.1:22)
"""

LOCALES = {
    "zh-CN.txt": ZH_CN,
    "zh-TW.txt": ZH_CN,
    "en-US.txt": EN_US,
    "en-UK.txt": EN_US,
    "de.txt": EN_US,
    "fr-FR.txt": EN_US,
    "es-ES.txt": EN_US,
    "it.txt": EN_US,
    "pt.txt": EN_US,
    "ru.txt": EN_US,
    "ja-JP.txt": EN_US,
    "ko-KR.txt": EN_US,
}


def clamp01(v: float) -> float:
    if v <= 0.0:
        return 0.0
    if v >= 1.0:
        return 1.0
    return v


def smoothstep(edge0: float, edge1: float, x: float) -> float:
    t = clamp01((x - edge0) / (edge1 - edge0)) if edge1 != edge0 else 0.0
    return t * t * (3.0 - 2.0 * t)


def sd_segment(px: float, py: float, ax: float, ay: float, bx: float, by: float) -> float:
    vx, vy = bx - ax, by - ay
    wx, wy = px - ax, py - ay
    l2 = vx * vx + vy * vy
    t = 0.0 if l2 <= 1e-9 else clamp01((wx * vx + wy * vy) / l2)
    dx = px - (ax + t * vx)
    dy = py - (ay + t * vy)
    return math.hypot(dx, dy)


def sd_rounded_box_outline(px: float, py: float, cx: float, cy: float,
                           hx: float, hy: float, r: float, half_stroke: float) -> float:
    """Signed distance to the stroked outline of a rounded rectangle centered at (cx, cy)."""
    qx = abs(px - cx) - (hx - r)
    qy = abs(py - cy) - (hy - r)
    outside = math.hypot(max(qx, 0.0), max(qy, 0.0))
    inside = min(max(qx, qy), 0.0)
    sd_box = outside + inside - r
    return abs(sd_box) - half_stroke


def sd_triangle_filled(px: float, py: float,
                       x0: float, y0: float,
                       x1: float, y1: float,
                       x2: float, y2: float,
                       corner_r: float) -> float:
    """Signed distance to a rounded filled triangle (CCW or CW)."""
    e0x, e0y = x1 - x0, y1 - y0
    e1x, e1y = x2 - x1, y2 - y1
    e2x, e2y = x0 - x2, y0 - y2

    v0x, v0y = px - x0, py - y0
    v1x, v1y = px - x1, py - y1
    v2x, v2y = px - x2, py - y2

    pq0 = sd_segment(px, py, x0, y0, x1, y1)
    pq1 = sd_segment(px, py, x1, y1, x2, y2)
    pq2 = sd_segment(px, py, x2, y2, x0, y0)
    d = min(pq0, pq1, pq2)

    s = math.copysign(1.0, e0x * e2y - e0y * e2x)
    c0 = s * (v0x * e0y - v0y * e0x)
    c1 = s * (v1x * e1y - v1y * e1x)
    c2 = s * (v2x * e2y - v2y * e2x)
    sign = -1.0 if (c0 <= 0.0 and c1 <= 0.0 and c2 <= 0.0) else 1.0
    return sign * d - corner_r


def sd_carlife_emblem(nx: float, ny: float) -> float:
    """
    Normalized [-1, 1] x [-1, 1] OEM BMW ID6 'Connected Display + Wireless Play' emblem:
      1. Sleek automotive widescreen CID display bezel (open bottom-left corner with wireless signal arc,
         identical in design language to BMW ID6 native CarPlay / Screen Mirroring glyphs).
      2. Crisp rounded Play / Navigation arrow centered inside the display.
      3. Subtle dashboard base bar underneath the display.
    Returns signed distance in normalized units (< 0 means inside glyph stroke/fill).
    """
    stroke = 0.068

    # 1. Rounded widescreen CID frame (center y=-0.04, half-size 0.76 x 0.54, corner radius 0.17)
    d_frame = sd_rounded_box_outline(nx, ny, 0.0, -0.05, 0.76, 0.53, 0.17, stroke)
    # Cut a clean gap at bottom-left for the wireless projection waves so they don't collide
    d_cut_hole = math.hypot(nx - (-0.50), ny - 0.30) - 0.37
    d_frame = max(d_frame, -d_cut_hole)

    # 2. Two concentric wireless projection arcs radiating from bottom-left (-0.64, 0.44) into the screen
    wx, wy = -0.64, 0.44
    dx, dy = nx - wx, ny - wy
    rad = math.hypot(dx, dy)
    ang = math.atan2(dy, dx)  # Needs upper-right quadrant: dy < 0, dx > 0 -> ang in [-pi/2, 0]
    in_sector = (-1.48 <= ang <= -0.09)

    def sd_arc(r_target: float, half_w: float) -> float:
        if in_sector:
            return abs(rad - r_target) - half_w
        # Distance to the two rounded endpoints of the arc
        p1x, p1y = wx + r_target * math.cos(-1.48), wy + r_target * math.sin(-1.48)
        p2x, p2y = wx + r_target * math.cos(-0.09), wy + r_target * math.sin(-0.09)
        return min(math.hypot(nx - p1x, ny - p1y), math.hypot(nx - p2x, ny - p2y)) - half_w

    d_dot = rad - 0.072
    d_arc1 = sd_arc(0.24, 0.052)
    d_arc2 = sd_arc(0.42, 0.052)
    d_waves = min(d_dot, d_arc1, d_arc2)

    # 3. Crisp rounded Play / Navigation triangle slightly right-of-center inside the CID display
    d_play = sd_triangle_filled(
        nx, ny,
        -0.06, -0.28,
        -0.06,  0.18,
         0.34, -0.05,
        0.048
    )

    # 4. Subtle CID stand / dashboard horizon bar below screen
    d_stand = sd_segment(nx, ny, -0.18, 0.65, 0.36, 0.65) - 0.052

    return min(d_frame, d_waves, d_play, d_stand)


def encode_rgba_png(width: int, height: int, raw_rows: bytearray) -> bytes:
    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), 9)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", idat)
        + chunk(b"IEND", b"")
    )


def generate_oem_menu_icon_63x54() -> bytes:
    """
    56001.png: Native BMW ID6 menu list icon (63x54 RGBA, 100% transparent background).
    Crisp monochrome white/silver glyph with soft OEM drop shadow.
    """
    w, h = 63, 54
    scale = 23.5
    cx, cy = w * 0.5, h * 0.49
    aa = 1.0 / scale  # 1 pixel anti-alias ramp in normalized coords

    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            # 2x2 subpixel supersampling for crisp curved edges
            fg_cov = 0.0
            sh_cov = 0.0
            for sy in (-0.25, 0.25):
                for sx in (-0.25, 0.25):
                    nx = (x + 0.5 + sx - cx) / scale
                    ny = (y + 0.5 + sy - cy) / scale
                    d = sd_carlife_emblem(nx, ny)
                    fg_cov += 1.0 - smoothstep(-aa * 0.65, aa * 0.65, d)

                    # Soft drop shadow shifted +1.6px down, +0.5px right
                    snx = (x + 0.5 + sx - (cx + 0.5)) / scale
                    sny = (y + 0.5 + sy - (cy + 1.7)) / scale
                    ds = sd_carlife_emblem(snx, sny)
                    sh_cov += (1.0 - smoothstep(-aa * 0.4, aa * 2.4, ds)) * 0.46

            fg_a = fg_cov * 0.25
            sh_a = sh_cov * 0.25

            # Subtle BMW ID6 top-to-bottom pearl-white metallic sheen (252 -> 232)
            t_vert = y / float(h - 1)
            fg_lum = int(round(253.0 - 18.0 * t_vert))

            # Porter-Duff source-over: foreground white over soft black shadow on transparent bg
            out_a = fg_a + sh_a * (1.0 - fg_a)
            if out_a <= 1e-4:
                raw.extend((0, 0, 0, 0))
            else:
                r = int(round(clamp01((fg_lum * fg_a) / (255.0 * out_a)) * 255.0))
                g = int(round(clamp01(((fg_lum + 1) * fg_a) / (255.0 * out_a)) * 255.0))
                b = int(round(clamp01((min(255, fg_lum + 2) * fg_a) / (255.0 * out_a)) * 255.0))
                a = int(round(clamp01(out_a) * 255.0))
                raw.extend((r, g, b, a))

    return encode_rgba_png(w, h, raw)


def generate_oem_preview_card_549x484() -> bytes:
    """
    56002.png: Native BMW ID6 split-preview panel (549x484 RGBA).
    Matches NBT-AAD / BMW ID6 right-hand preview vignette:
      - Smooth-feathered dark rounded vignette fading to 0 alpha on all 4 sides
      - Centered brushed-silver metallic gradient OEM CarLife+ emblem
    """
    w, h = 549, 484
    cx, cy = w * 0.5, h * 0.49
    emblem_scale = 108.0
    aa = 1.0 / emblem_scale

    # Vignette rounded box parameters (matching 55002.png)
    vhx, vhy, vr = 195.0, 170.0, 58.0
    feather = 62.0

    raw = bytearray()
    for y in range(h):
        raw.append(0)
        py = y + 0.5
        t_emblem = clamp01((py - (cy - emblem_scale)) / (2.0 * emblem_scale))
        # Brushed BMW silver-grey metallic gradient (#BFC4CC top -> #6E747E bottom)
        em_r = 190.0 - 78.0 * t_emblem
        em_g = 195.0 - 79.0 * t_emblem
        em_b = 203.0 - 77.0 * t_emblem

        qy = abs(py - cy) - (vhy - vr)
        qy_pos = max(qy, 0.0)

        for x in range(w):
            px = x + 0.5
            qx = abs(px - cx) - (vhx - vr)
            sd_vig = math.hypot(max(qx, 0.0), qy_pos) + min(max(qx, qy), 0.0) - vr
            bg_a = (1.0 - smoothstep(-10.0, feather, sd_vig)) * 0.92

            nx = (px - cx) / emblem_scale
            ny = (py - cy) / emblem_scale
            if -1.15 <= nx <= 1.15 and -1.15 <= ny <= 1.15:
                d = sd_carlife_emblem(nx, ny)
                fg_a = 1.0 - smoothstep(-aa * 0.85, aa * 0.85, d)
            else:
                fg_a = 0.0

            out_a = fg_a + bg_a * (1.0 - fg_a)
            if out_a <= 1e-4:
                raw.extend((0, 0, 0, 0))
            else:
                # Subtle dark charcoal-blue ambient tint in vignette center (8, 10, 14)
                bg_r, bg_g, bg_b = 7.0, 9.0, 13.0
                r = (em_r * fg_a + bg_r * bg_a * (1.0 - fg_a)) / out_a
                g = (em_g * fg_a + bg_g * bg_a * (1.0 - fg_a)) / out_a
                b = (em_b * fg_a + bg_b * bg_a * (1.0 - fg_a)) / out_a
                raw.extend((
                    int(round(clamp01(r / 255.0) * 255.0)),
                    int(round(clamp01(g / 255.0) * 255.0)),
                    int(round(clamp01(b / 255.0) * 255.0)),
                    int(round(clamp01(out_a) * 255.0)),
                ))

    return encode_rgba_png(w, h, raw)


def main():
    os.makedirs(OUT_DIR, exist_ok=True)

    texts_zip = os.path.join(OUT_DIR, "NbtCarlink_ALL_Texts.zip")
    with zipfile.ZipFile(texts_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for fname, content in LOCALES.items():
            zf.writestr(fname, content.encode("utf-8"))

    print("[GEN] Rendering OEM BMW ID6 menu icon 56001.png (63x54 RGBA)...")
    icon_png = generate_oem_menu_icon_63x54()
    print("[GEN] Rendering OEM BMW ID6 preview panel 56002.png (549x484 RGBA)...")
    card_png = generate_oem_preview_card_549x484()

    images_zip = os.path.join(OUT_DIR, "NbtCarlink_ALL_Images.zip")
    with zipfile.ZipFile(images_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("56001.png", icon_png)
        zf.writestr("56002.png", card_png)

    print(f"[OK] Generated {texts_zip} ({os.path.getsize(texts_zip)} bytes)")
    print(f"[OK] Generated {images_zip} ({os.path.getsize(images_zip)} bytes)")


if __name__ == "__main__":
    main()
