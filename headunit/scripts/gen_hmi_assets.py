#!/usr/bin/env python3
"""
Generates authentic BMW NBT EVO (ID5/ID6) HmiMain3D resource archives:
  - headunit/hmi_assets/NbtCarlink_ALL_Texts.zip  (UTF-8 id=string locale files)
  - headunit/hmi_assets/NbtCarlink_ALL_Images.zip (PNG icons 56001.png & 56002.png)

Format verified directly against NBT-AAD Releases.zip on BMW ID6.
"""

import os
import struct
import zipfile
import zlib

OUT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "hmi_assets"))

ZH_CN = """100000=中文 (简体)
1=OPPO Car+
2=OPPO Car+: 正在连接...
10=启动 OPPO Car+
11=强制停止
12=重启服务
13=等待手机连接...
14=打开 OPPO Car+
15=开机自动启动
16=关于
17=NBT-CarLink: 宝马 ID6 原生 ICCOA CarLink / OPPO Car+ 车机端\\n支持全系 OPPO / 一加 / 真我 Car+ 无线全屏互联\\n独立共存于 NBT-AAD，自动适配倒车影像与旋钮操作
23=设置
24=开机自动启动
25=虚拟光标模式 (无触屏备用)
26=使用 Wi-Fi Direct (wfd0)
29=安装防火墙规则 (PF)
30=检查防火墙规则 (PF)
31=卸载防火墙规则 (PF)
"""

EN_US = """100000=English (US)
1=OPPO Car+
2=OPPO Car+: Connecting...
10=Start OPPO Car+
11=Force Stop
12=Restart
13=Waiting for phone...
14=Open OPPO Car+
15=Start automatically
16=About
17=NBT-CarLink: Native ICCOA CarLink / OPPO Car+ for BMW ID5/ID6\\nSupports all OPPO / OnePlus / realme Car+ devices\\nCoexists cleanly with NBT-AAD
23=Settings
24=Start automatically
25=Virtual Cursor Mode
26=Use Wi-Fi Direct (wfd0)
29=Install PF Rules
30=Check PF Rules
31=Uninstall PF Rules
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


def make_png(width: int, height: int, bg_rgba, fg_rgba) -> bytes:
    """Pure-Python RGBA PNG generator (zero Pillow dependency) drawing a clean rounded carlink badge."""
    raw = bytearray()
    cx, cy = width / 2.0, height / 2.0
    r_outer = min(width, height) * 0.42
    r_inner = min(width, height) * 0.24

    for y in range(height):
        raw.append(0)  # Filter type 0 (None)
        for x in range(width):
            dx, dy = x - cx, y - cy
            d2 = dx * dx + dy * dy
            if r_inner * r_inner <= d2 <= r_outer * r_outer:
                raw.extend(fg_rgba)
            else:
                raw.extend(bg_rgba)

    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw), 9)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", idat)
        + chunk(b"IEND", b"")
    )


def main():
    os.makedirs(OUT_DIR, exist_ok=True)

    texts_zip = os.path.join(OUT_DIR, "NbtCarlink_ALL_Texts.zip")
    with zipfile.ZipFile(texts_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for fname, content in LOCALES.items():
            zf.writestr(fname, content.encode("utf-8"))

    images_zip = os.path.join(OUT_DIR, "NbtCarlink_ALL_Images.zip")
    # 56001.png: menu icon (96x96), 56002.png: preview/splash card (549x484 matching ID6 state 11/13)
    icon_png = make_png(96, 96, (15, 23, 42, 255), (16, 185, 129, 255))
    card_png = make_png(549, 484, (15, 23, 42, 255), (16, 185, 129, 255))
    with zipfile.ZipFile(images_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("56001.png", icon_png)
        zf.writestr("56002.png", card_png)

    print(f"[OK] Generated {texts_zip} ({os.path.getsize(texts_zip)} bytes)")
    print(f"[OK] Generated {images_zip} ({os.path.getsize(images_zip)} bytes)")


if __name__ == "__main__":
    main()
