#pragma once

#include <stdint.h>
#include <stddef.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace carlink {
namespace hud6wa {

/**
 * Pure-integer BMW F-Series 6WA (Half-LCD Extended Cluster) MOST HUDTerminal (FB 82/00)
 * Turn-by-Turn Navigation Renderer.
 *
 * Uses the car-verified BMW F20/F30/F35 6WA profile handles:
 *   1 = guidance panel frame (SetVisibility on/off)
 *   2 = street / road name text (UTF-16BE)
 *   3 = distance number text (e.g. "350" or "1.2")
 *   4 = distance unit text ("m" or "km")
 *   5, 6 = double-buffered main vector arrow picture (6 left visible at rest)
 *
 * Hard safety limits:
 *   - Only allows handles {1..6}, only sends StartResultAck (op=6) to FB 82/00 on a ring node
 *     (0x0100..0x0FFF) discovered from MOST kAttrRegistry.
 *   - Immediately yields whenever BMW factory navigation draws on FB 82/00.
 */

static const uint8_t  kHudFBlock = 0x82U;
static const uint8_t  kHudInst   = 0x00U;

enum HudFkt : uint16_t {
    kFktSetVisibility    = 0x204U,
    kFktSwitchVisibility = 0x20EU,
    kFktTextareaSetText  = 0x210U,
    kFktSetLineWidth     = 0x219U,
    kFktSetFillColor     = 0x21BU,
    kFktAddPolygon       = 0x21DU,
    kFktRemoveAllItems   = 0x220U,
    kFktGetSize          = 0xC04U
};

enum HudHandle : uint16_t {
    kHandleFrame    = 1U,
    kHandleStreet   = 2U,
    kHandleDistance = 3U,
    kHandleUnit     = 4U,
    kHandleBufA     = 5U,
    kHandleBufB     = 6U
};

static const uint8_t kHudFillColorFactory = 4U; // White by day / orange by night on F30/F35 6WA
static const uint8_t kHudFillColorOrange  = 5U; // Bright BMW orange in both day & night (verified F30 6WA swatch)
static const uint8_t kHudFillColorWhite   = 7U; // Bright crisp white in both day & night (verified F30 6WA swatch)
static const uint8_t kHudPolyFilled       = 3U;

struct Point {
    int16_t x;
    int16_t y;
};

struct ColoredPoly {
    uint8_t            color;
    std::vector<Point> pts;
};

struct Rect {
    int16_t x0;
    int16_t y0;
    int16_t x1;
    int16_t y1;
};

struct HudCall {
    uint16_t             fkt;
    std::vector<uint8_t> payload;
};

enum TurnKind {
    kTurnStraight   = 0,
    kTurnSlightLeft = 1,
    kTurnSlightRight= 2,
    kTurnLeft       = 3,
    kTurnRight      = 4,
    kTurnSharpLeft  = 5,
    kTurnSharpRight = 6,
    kTurnUTurnLeft  = 7,
    kTurnUTurnRight = 8,
    kTurnRoundabout = 9,
    kTurnArrive     = 10
};

inline bool is_allowed_handle(uint16_t h) {
    return h >= kHandleFrame && h <= kHandleBufB;
}

inline void put_be16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFU));
    v.push_back(static_cast<uint8_t>(x & 0xFFU));
}

inline uint16_t rd_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline std::vector<uint8_t> pl_set_visibility(uint16_t h, bool on) {
    std::vector<uint8_t> p;
    put_be16(p, h);
    p.push_back(on ? 1U : 0U);
    return p;
}

inline std::vector<uint8_t> pl_switch_visibility(uint16_t hide_h, uint16_t show_h) {
    std::vector<uint8_t> p;
    put_be16(p, hide_h);
    put_be16(p, show_h);
    return p;
}

inline std::vector<uint8_t> pl_remove_all(uint16_t h) {
    std::vector<uint8_t> p;
    put_be16(p, h);
    return p;
}

inline std::vector<uint8_t> pl_get_size(uint16_t h) {
    std::vector<uint8_t> p;
    put_be16(p, h);
    return p;
}

inline std::vector<uint8_t> pl_handle_u8(uint16_t h, uint8_t val) {
    std::vector<uint8_t> p;
    put_be16(p, h);
    p.push_back(val);
    return p;
}

inline std::vector<uint8_t> pl_add_polygon(uint16_t h, uint16_t idx, const std::vector<Point>& pts) {
    std::vector<uint8_t> p;
    if (pts.empty() || pts.size() > 99U) return p;
    put_be16(p, h);
    put_be16(p, idx);
    p.push_back(kHudPolyFilled);
    p.push_back(static_cast<uint8_t>(pts.size()));
    for (size_t i = 0; i < pts.size(); ++i) {
        put_be16(p, static_cast<uint16_t>(pts[i].x));
        put_be16(p, static_cast<uint16_t>(pts[i].y));
    }
    return p;
}

// Encode UTF-8 string into BMW HUDTerminal TextareaSetText payload:
// [be16 handle][0x00][UTF-16BE units...][0x00 0x00]
inline std::vector<uint8_t> pl_set_text(uint16_t h, const std::string& utf8, bool allow_unicode, size_t max_chars = 28) {
    std::vector<uint16_t> units;
    size_t i = 0;
    const size_t n = utf8.size();
    while (i < n && units.size() < max_chars) {
        unsigned char c = static_cast<unsigned char>(utf8[i]);
        uint32_t cp = 0;
        size_t k = (c < 0x80U) ? 1U : ((c & 0xE0U) == 0xC0U) ? 2U : ((c & 0xF0U) == 0xE0U) ? 3U : ((c & 0xF8U) == 0xF0U) ? 4U : 1U;
        if (i + k > n) break;
        if (k == 1U) {
            cp = c;
        } else if (k == 2U) {
            cp = ((c & 0x1FU) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3FU);
        } else if (k == 3U) {
            cp = ((c & 0x0FU) << 12) |
                 ((static_cast<unsigned char>(utf8[i + 1]) & 0x3FU) << 6) |
                 (static_cast<unsigned char>(utf8[i + 2]) & 0x3FU);
        } else {
            i += k;
            continue; // skip non-BMP
        }
        i += k;

        if (cp >= 0xFF01U && cp <= 0xFF5EU) cp -= 0xFEE0U; // fullwidth ASCII -> ASCII
        else if (cp == 0x3000U) cp = ' ';

        bool keep = false;
        if ((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
            cp == ' ' || cp == '.' || cp == '-' || cp == '/' || cp == '%') {
            keep = true;
        } else if (allow_unicode && cp >= 0x4E00U && cp <= 0x9FFFU) {
            // Common CJK Unified Ideographs (Chinese road names on CN-spec BMW 6WA)
            keep = true;
        }
        if (keep) {
            if (cp == ' ' && (units.empty() || units.back() == ' ')) continue;
            units.push_back(static_cast<uint16_t>(cp));
        }
    }
    while (!units.empty() && units.back() == ' ') units.pop_back();

    std::vector<uint8_t> p;
    put_be16(p, h);
    p.push_back(0x00U);
    for (size_t u = 0; u < units.size(); ++u) {
        put_be16(p, units[u]);
    }
    p.push_back(0x00U);
    p.push_back(0x00U);
    return p;
}

// Integer trig (sin(deg)*4096)
inline int isin(int deg) {
    static const int16_t kSin[91] = {
           0,   71,  143,  214,  286,  357,  428,  499,  570,  641,  711,  782,  852,  921,  991, 1060,
        1129, 1198, 1266, 1334, 1401, 1468, 1534, 1600, 1666, 1731, 1796, 1860, 1923, 1986, 2048, 2110,
        2171, 2231, 2290, 2349, 2408, 2465, 2522, 2578, 2633, 2687, 2741, 2793, 2845, 2896, 2946, 2996,
        3044, 3091, 3138, 3183, 3228, 3271, 3314, 3355, 3396, 3435, 3474, 3511, 3547, 3582, 3617, 3650,
        3681, 3712, 3742, 3770, 3798, 3824, 3849, 3873, 3896, 3917, 3937, 3956, 3974, 3991, 4006, 4021,
        4034, 4046, 4056, 4065, 4074, 4080, 4086, 4090, 4094, 4095, 4096
    };
    int d = deg % 360;
    if (d < 0) d += 360;
    if (d <= 90) return kSin[d];
    if (d <= 180) return kSin[180 - d];
    if (d <= 270) return -kSin[d - 180];
    return -kSin[360 - d];
}

inline int icos(int deg) { return isin(deg + 90); }

inline int mul_trig(int r, int f) {
    long p = static_cast<long>(r) * static_cast<long>(f);
    return static_cast<int>(p >= 0 ? (p + 2048L) / 4096L : -((-p + 2048L) / 4096L));
}

inline Point along(int x, int y, int deg, int u, int v) {
    Point p;
    p.x = static_cast<int16_t>(x + mul_trig(u, isin(deg)) + mul_trig(v, icos(deg)));
    p.y = static_cast<int16_t>(y - mul_trig(u, icos(deg)) + mul_trig(v, isin(deg)));
    return p;
}

inline std::vector<Point> make_bar(int x, int y, int deg, int len, int w) {
    std::vector<Point> p;
    p.push_back(along(x, y, deg, 0, -w / 2));
    p.push_back(along(x, y, deg, len, -w / 2));
    p.push_back(along(x, y, deg, len, w / 2));
    p.push_back(along(x, y, deg, 0, w / 2));
    return p;
}

inline std::vector<Point> make_arrow(int x, int y, int deg, int len, int shaft = 180, int head_w = 400, int head_l = 240) {
    int b = len - head_l;
    std::vector<Point> p;
    p.push_back(along(x, y, deg, 0, -shaft / 2));
    p.push_back(along(x, y, deg, b, -shaft / 2));
    p.push_back(along(x, y, deg, b, -head_w / 2));
    p.push_back(along(x, y, deg, len, 0));
    p.push_back(along(x, y, deg, b, head_w / 2));
    p.push_back(along(x, y, deg, b, shaft / 2));
    p.push_back(along(x, y, deg, 0, shaft / 2));
    return p;
}

inline std::vector<Point> make_disc(int x, int y, int r, int n) {
    std::vector<Point> p;
    for (int i = 0; i < n; ++i) p.push_back(along(x, y, i * 360 / n, r, 0));
    return p;
}

inline std::vector<Point> make_band(int x, int y, int r0, int r1, int a0, int a1, int steps) {
    std::vector<Point> p;
    for (int i = 0; i <= steps; ++i) p.push_back(along(x, y, a0 + (a1 - a0) * i / steps, r1, 0));
    for (int i = steps; i >= 0; --i) p.push_back(along(x, y, a0 + (a1 - a0) * i / steps, r0, 0));
    return p;
}

inline std::vector<Point> make_rect(int x0, int y0, int x1, int y1) {
    std::vector<Point> p;
    p.push_back({static_cast<int16_t>(x0), static_cast<int16_t>(y0)});
    p.push_back({static_cast<int16_t>(x1), static_cast<int16_t>(y0)});
    p.push_back({static_cast<int16_t>(x1), static_cast<int16_t>(y1)});
    p.push_back({static_cast<int16_t>(x0), static_cast<int16_t>(y1)});
    return p;
}

// Compact pure-integer vector digits (0..9, 100x180 cell, max 2 filled polygons per digit -> zero font files)
inline void append_vector_number(int value, int cx, int y0, int digit_h, uint8_t color,
                                 std::vector<ColoredPoly>& out) {
    struct DigitDef { int n[2]; int16_t xy[2][46]; };
    static const DigitDef kDigits[10] = {
        { { 10, 10 }, { // 0
            { 20,0, 0,20, 0,160, 20,180, 80,180, 64,152, 36,152, 28,144, 28,36, 36,28 },
            { 20,0, 80,0, 100,20, 100,160, 80,180, 64,152, 72,144, 72,36, 64,28, 36,28 }
        } },
        { { 11, 0 }, { // 1
            { 16,28, 44,0, 72,0, 72,154, 96,154, 96,180, 4,180, 4,154, 44,154, 44,40, 16,68 },
            { 0 }
        } },
        { { 19, 0 }, { // 2
            { 0,20, 20,0, 76,0, 100,24, 100,76, 76,100, 28,100, 28,152, 80,152, 100,172,
              100,180, 0,180, 0,96, 24,72, 64,72, 72,64, 72,36, 64,28, 0,28 },
            { 0 }
        } },
        { { 23, 0 }, { // 3
            { 0,20, 20,0, 76,0, 100,24, 100,64, 82,82, 100,100, 100,156, 76,180, 20,180,
              0,160, 0,152, 64,152, 72,144, 72,116, 60,104, 28,104, 28,76, 60,76, 72,64,
              72,36, 64,28, 0,28 },
            { 0 }
        } },
        { { 7, 8 }, { // 4
            { 0,110, 64,0, 94,0, 94,110, 66,110, 66,50, 34,110 },
            { 0,110, 100,110, 100,138, 94,138, 94,180, 66,180, 66,138, 0,138 }
        } },
        { { 18, 0 }, { // 5
            { 0,0, 80,0, 100,20, 100,28, 28,28, 28,76, 76,76, 100,100, 100,156, 76,180,
              0,180, 0,172, 20,152, 64,152, 72,144, 72,112, 64,104, 0,104 },
            { 0 }
        } },
        { { 16, 10 }, { // 6
            { 0,156, 0,24, 24,0, 80,0, 100,20, 100,28, 36,28, 28,36, 28,76, 76,76,
              100,100, 72,112, 64,104, 36,104, 28,112, 28,144 },
            { 0,156, 24,180, 76,180, 100,156, 100,100, 72,112, 72,144, 64,152, 36,152, 28,144 }
        } },
        { { 7, 0 }, { // 7
            { 0,0, 100,0, 100,28, 44,180, 12,180, 68,28, 0,28 },
            { 0 }
        } },
        { { 18, 18 }, { // 8
            { 20,0, 0,20, 0,70, 20,90, 0,110, 0,160, 20,180, 80,180, 64,152, 36,152,
              28,144, 28,112, 36,104, 64,76, 36,76, 28,68, 28,36, 36,28 },
            { 20,0, 80,0, 100,20, 100,70, 80,90, 100,110, 100,160, 80,180, 64,152, 72,144,
              72,112, 64,104, 36,104, 64,76, 72,68, 72,36, 64,28, 36,28 }
        } },
        { { 10, 16 }, { // 9
            { 0,80, 0,24, 24,0, 76,0, 100,24, 72,36, 64,28, 36,28, 28,36, 28,68 },
            { 0,80, 24,104, 72,104, 72,144, 64,152, 0,152, 0,160, 20,180, 76,180, 100,156,
              100,24, 72,36, 72,68, 64,76, 36,76, 28,68 }
        } },
    };
    if (digit_h < 8) return;
    if (value < 0) value = 0;
    if (value > 999) value = 999;
    int ds[3], cnt = 0;
    do { ds[cnt++] = value % 10; value /= 10; } while (value && cnt < 3);
    const int dw = (100 * digit_h + 90) / 180;
    const int gap = (digit_h * 18 + 50) / 100;
    const int total_w = cnt * dw + (cnt - 1) * gap;
    int x = cx - total_w / 2;
    for (int i = cnt - 1; i >= 0; --i, x += dw + gap) {
        const DigitDef& gl = kDigits[ds[i]];
        for (int p = 0; p < 2 && gl.n[p] > 0; ++p) {
            ColoredPoly cp;
            cp.color = color;
            for (int j = 0; j < gl.n[p]; ++j) {
                Point pt;
                pt.x = static_cast<int16_t>(x + (gl.xy[p][2 * j] * digit_h + 90) / 180);
                pt.y = static_cast<int16_t>(y0 + (gl.xy[p][2 * j + 1] * digit_h + 90) / 180);
                if (cp.pts.empty() || pt.x != cp.pts.back().x || pt.y != cp.pts.back().y) {
                    cp.pts.push_back(pt);
                }
            }
            if (cp.pts.size() >= 3) out.push_back(cp);
        }
    }
}

// Draw circular Speed-Limit Sign (bright orange outer ring + crisp bright white vector number e.g. 60 / 80 / 120)
inline void append_speed_limit_sign(int speed_kmh, int cx, int cy, int radius,
                                    std::vector<ColoredPoly>& out) {
    if (radius < 12) return;
    int ring_t = (radius >= 28) ? 5 : ((radius >= 20) ? 4 : 3);
    int r0 = radius - ring_t;
    ColoredPoly top_arc = {kHudFillColorOrange, make_band(cx, cy, r0, radius, -90, 90, 10)};
    ColoredPoly bot_arc = {kHudFillColorOrange, make_band(cx, cy, r0, radius, 90, 270, 10)};
    out.push_back(top_arc);
    out.push_back(bot_arc);
    if (speed_kmh > 0) {
        int dh = (speed_kmh >= 100) ? ((radius * 84) / 100) : ((radius * 108) / 100);
        if (dh < 10) dh = 10;
        append_vector_number(speed_kmh, cx, cy - dh / 2, dh, kHudFillColorWhite, out);
    }
}

// 6-lane guidance descriptor along the lower half of the 6WA canvas
struct LaneStrip {
    int count;          // 0 or 6
    int deg[6];         // -180=U-turn, -90=left, -28=slight-L, 0=straight, 28=slight-R, 90=right
    bool highlight[6];  // true = recommended lane (bright white 7 + bar), false = other lane (bright orange 5)
};

// Derive a clear 6-lane guidance strip for all active navigation maneuvers (except Arrive)
inline LaneStrip derive_lanes_from_turn(int32_t next_turn) {
    LaneStrip ls;
    ls.count = 0;
    for (int i = 0; i < 6; ++i) { ls.deg[i] = 0; ls.highlight[i] = false; }
    if (next_turn == 24) return ls; // Arrive -> full arrival flag, no lane strip

    ls.count = 6;
    switch (next_turn) {
        case 11: // 靠左行驶
        case 13: // 靠左进入主路
        case 18: // 靠左驶入辅路
        case 20: // 走左侧分叉
        case 81: // 左前方分支
        case 8:  // 左前方转弯
            ls.deg[0] = -28; ls.highlight[0] = true;
            ls.deg[1] = -28; ls.highlight[1] = true;
            ls.deg[2] = 0;   ls.highlight[2] = false;
            ls.deg[3] = 0;   ls.highlight[3] = false;
            ls.deg[4] = 0;   ls.highlight[4] = false;
            ls.deg[5] = 0;   ls.highlight[5] = false;
            break;
        case 14: // 左分叉直行
            ls.deg[0] = 0;   ls.highlight[0] = true;
            ls.deg[1] = 0;   ls.highlight[1] = true;
            ls.deg[2] = 0;   ls.highlight[2] = true;
            ls.deg[3] = 28;  ls.highlight[3] = false;
            ls.deg[4] = 28;  ls.highlight[4] = false;
            ls.deg[5] = 28;  ls.highlight[5] = false;
            break;
        case 12: // 靠右行驶
        case 15: // 靠右进入主路
        case 19: // 靠右驶入辅路
        case 21: // 走右侧分叉
        case 80: // 右前方分支
        case 2:  // 右前方转弯
            ls.deg[0] = 0;   ls.highlight[0] = false;
            ls.deg[1] = 0;   ls.highlight[1] = false;
            ls.deg[2] = 0;   ls.highlight[2] = false;
            ls.deg[3] = 0;   ls.highlight[3] = false;
            ls.deg[4] = 28;  ls.highlight[4] = true;
            ls.deg[5] = 28;  ls.highlight[5] = true;
            break;
        case 16: // 右分叉直行
            ls.deg[0] = -28; ls.highlight[0] = false;
            ls.deg[1] = -28; ls.highlight[1] = false;
            ls.deg[2] = -28; ls.highlight[2] = false;
            ls.deg[3] = 0;   ls.highlight[3] = true;
            ls.deg[4] = 0;   ls.highlight[4] = true;
            ls.deg[5] = 0;   ls.highlight[5] = true;
            break;
        case 17: // 分叉路走中间
        case 22: // 走中间分叉
        case 9:  // 进入环岛
        case 10: // 出环岛
            ls.deg[0] = -28; ls.highlight[0] = false;
            ls.deg[1] = -28; ls.highlight[1] = false;
            ls.deg[2] = 0;   ls.highlight[2] = true;
            ls.deg[3] = 0;   ls.highlight[3] = true;
            ls.deg[4] = 28;  ls.highlight[4] = false;
            ls.deg[5] = 28;  ls.highlight[5] = false;
            break;
        case 3:  // 右转
        case 4:  // 右后转
            ls.deg[0] = -90; ls.highlight[0] = false;
            ls.deg[1] = 0;   ls.highlight[1] = false;
            ls.deg[2] = 0;   ls.highlight[2] = false;
            ls.deg[3] = 0;   ls.highlight[3] = false;
            ls.deg[4] = 90;  ls.highlight[4] = true;
            ls.deg[5] = 90;  ls.highlight[5] = true;
            break;
        case 7:  // 左转
        case 6:  // 左后转
            ls.deg[0] = -90; ls.highlight[0] = true;
            ls.deg[1] = -90; ls.highlight[1] = true;
            ls.deg[2] = 0;   ls.highlight[2] = false;
            ls.deg[3] = 0;   ls.highlight[3] = false;
            ls.deg[4] = 0;   ls.highlight[4] = false;
            ls.deg[5] = 90;  ls.highlight[5] = false;
            break;
        case 5:  // 掉头
            ls.deg[0] = -180; ls.highlight[0] = true;
            ls.deg[1] = -90;  ls.highlight[1] = false;
            ls.deg[2] = 0;    ls.highlight[2] = false;
            ls.deg[3] = 0;    ls.highlight[3] = false;
            ls.deg[4] = 0;    ls.highlight[4] = false;
            ls.deg[5] = 90;   ls.highlight[5] = false;
            break;
        default: // 直行: 最左左转(橙), 中间4车道直行(亮白), 最右右转(橙)
            ls.deg[0] = -90; ls.highlight[0] = false;
            ls.deg[1] = 0;   ls.highlight[1] = true;
            ls.deg[2] = 0;   ls.highlight[2] = true;
            ls.deg[3] = 0;   ls.highlight[3] = true;
            ls.deg[4] = 0;   ls.highlight[4] = true;
            ls.deg[5] = 90;  ls.highlight[5] = false;
            break;
    }
    return ls;
}

inline void clamp_poly_to_canvas(std::vector<Point>& poly, int canvas_w, int canvas_h) {
    const int max_x = canvas_w - 2;
    const int max_y = canvas_h - 2;
    for (size_t i = 0; i < poly.size(); ++i) {
        if (poly[i].x < 2) poly[i].x = 2;
        else if (poly[i].x > max_x) poly[i].x = static_cast<int16_t>(max_x);
        if (poly[i].y < 2) poly[i].y = 2;
        else if (poly[i].y > max_y) poly[i].y = static_cast<int16_t>(max_y);
    }
}

// Large, high-contrast 6-lane guidance strip:
//   - Recommended lanes: Bright White (swatch 7), bold arrow + bottom highlight bar
//   - Other lanes:       Bright BMW Orange (swatch 5), clearly visible day & night
inline void append_lane_strip(const LaneStrip& ls, int canvas_w, int canvas_h, int y_top, int strip_h,
                              std::vector<ColoredPoly>& out) {
    if (ls.count <= 0 || strip_h < 18) return;
    const int n = (ls.count > 6) ? 6 : ls.count;
    const bool big = (canvas_w >= 150 && strip_h >= 44);
    const int margin = big ? 15 : 11;
    const int span = canvas_w - 2 * margin;
    const int spacing = (n > 1) ? (span / (n - 1)) : 0;
    const int total_w = (n - 1) * spacing;
    const int start_x = canvas_w / 2 - total_w / 2;

    const int base_y = y_top + strip_h - (big ? 8 : 5);
    const int hi_len = strip_h - (big ? 10 : 7);
    const int lo_len = strip_h - (big ? 14 : 10);

    // Emit orange (non-recommended) pass first, then white (recommended) pass so SetFillColor only switches once!
    for (int pass = 0; pass < 2; ++pass) {
        const bool want_hi = (pass == 1);
        const uint8_t col  = want_hi ? kHudFillColorWhite : kHudFillColorOrange;
        const int len      = want_hi ? hi_len : lo_len;
        const int shaft    = big ? (want_hi ? 7 : 5) : (want_hi ? 5 : 4);
        const int hw       = big ? (want_hi ? 17 : 13) : (want_hi ? 12 : 9);
        const int hl       = big ? (want_hi ? 13 : 10) : (want_hi ? 9 : 7);

        for (int i = 0; i < n; ++i) {
            if (ls.highlight[i] != want_hi) continue;
            const int lx  = start_x + i * spacing;
            const int deg = ls.deg[i];
            std::vector<Point> poly;

            if (deg == 90 || deg == -90) {
                // Tall, bold L-turn arrow centered cleanly inside its lane slot
                const int dir    = (deg > 0) ? 1 : -1;
                const int reach  = big ? (want_hi ? 11 : 9) : (want_hi ? 8 : 7);
                const int stem_x = lx - dir * (reach / 2 - 1);
                const int turn_y = base_y - len + (hw / 2) + 2;
                const int tip_x  = stem_x + dir * (reach + (shaft / 2) + 2);
                const int neck_x = tip_x - dir * (hl - 2);
                poly.push_back({static_cast<int16_t>(stem_x - dir * (shaft / 2)), static_cast<int16_t>(base_y)});
                poly.push_back({static_cast<int16_t>(stem_x - dir * (shaft / 2)), static_cast<int16_t>(turn_y - shaft / 2)});
                poly.push_back({static_cast<int16_t>(neck_x), static_cast<int16_t>(turn_y - shaft / 2)});
                poly.push_back({static_cast<int16_t>(neck_x), static_cast<int16_t>(turn_y - hw / 2)});
                poly.push_back({static_cast<int16_t>(tip_x), static_cast<int16_t>(turn_y)});
                poly.push_back({static_cast<int16_t>(neck_x), static_cast<int16_t>(turn_y + hw / 2)});
                poly.push_back({static_cast<int16_t>(neck_x), static_cast<int16_t>(turn_y + shaft / 2)});
                poly.push_back({static_cast<int16_t>(stem_x + dir * (shaft / 2)), static_cast<int16_t>(turn_y + shaft / 2)});
                poly.push_back({static_cast<int16_t>(stem_x + dir * (shaft / 2)), static_cast<int16_t>(base_y)});
            } else if (deg == -180) {
                // Compact crisp U-turn arrow (single polygon)
                const int half_u = big ? 7 : 5;
                const int top_y  = base_y - len + 2;
                const int tip_y  = top_y + (len * 58) / 100;
                const int rx     = lx + half_u;
                const int ux     = lx - half_u;
                const int s2     = shaft / 2;
                poly.push_back({static_cast<int16_t>(rx + s2), static_cast<int16_t>(base_y)});
                poly.push_back({static_cast<int16_t>(rx + s2), static_cast<int16_t>(top_y)});
                poly.push_back({static_cast<int16_t>(ux - s2), static_cast<int16_t>(top_y)});
                poly.push_back({static_cast<int16_t>(ux - s2), static_cast<int16_t>(tip_y - hl + 2)});
                poly.push_back({static_cast<int16_t>(ux - hw / 2), static_cast<int16_t>(tip_y - hl + 2)});
                poly.push_back({static_cast<int16_t>(ux), static_cast<int16_t>(tip_y)});
                poly.push_back({static_cast<int16_t>(ux + hw / 2), static_cast<int16_t>(tip_y - hl + 2)});
                poly.push_back({static_cast<int16_t>(ux + s2), static_cast<int16_t>(tip_y - hl + 2)});
                poly.push_back({static_cast<int16_t>(ux + s2), static_cast<int16_t>(top_y + shaft)});
                poly.push_back({static_cast<int16_t>(rx - s2), static_cast<int16_t>(top_y + shaft)});
                poly.push_back({static_cast<int16_t>(rx - s2), static_cast<int16_t>(base_y)});
            } else if (deg != 0) {
                // Shift base slightly opposite the slant so diagonal arrow stays centered inside its lane slot
                const int shift = (deg < 0) ? (big ? 5 : 3) : (big ? -5 : -3);
                poly = make_arrow(lx + shift, base_y, deg, len, shaft, hw, hl);
            } else {
                poly = make_arrow(lx, base_y, 0, len, shaft, hw, hl);
            }
            clamp_poly_to_canvas(poly, canvas_w, canvas_h);
            out.push_back({col, poly});

            if (want_hi) {
                int bar_hw = big ? 8 : 6;
                int bar_y0 = base_y + (big ? 3 : 2);
                int bar_y1 = bar_y0 + (big ? 3 : 2);
                std::vector<Point> bar = make_rect(lx - bar_hw, bar_y0, lx + bar_hw, bar_y1);
                clamp_poly_to_canvas(bar, canvas_w, canvas_h);
                out.push_back({kHudFillColorWhite, bar});
            }
        }
    }
}

// Map official Baidu CarLife RouteGuideParams.java `nextTurn` code to BMW 6WA TurnKind:
//   1=直行, 2=右前, 3=右转, 4=右后, 5=掉头, 6=左后, 7=左转, 8=左前,
//   9=进入环岛, 10=出环岛, 11=靠左, 12=靠右, 13..22=分叉/辅路, 24=到达目的地, 80=右分支, 81=左分支
inline TurnKind map_carlife_turn(int32_t next_turn) {
    switch (next_turn) {
        case 2:
        case 12:
        case 15:
        case 16:
        case 19:
        case 21:
        case 80:
            return kTurnSlightRight;
        case 3:
            return kTurnRight;
        case 4:
            return kTurnSharpRight;
        case 5:
            return kTurnUTurnLeft;
        case 6:
            return kTurnSharpLeft;
        case 7:
            return kTurnLeft;
        case 8:
        case 11:
        case 13:
        case 14:
        case 18:
        case 20:
        case 81:
            return kTurnSlightLeft;
        case 9:
        case 10:
            return kTurnRoundabout;
        case 24:
            return kTurnArrive;
        default:
            return kTurnStraight;
    }
}

inline std::vector<std::vector<Point>> build_turn_polygons(TurnKind kind, const Rect& box) {
    std::vector<std::vector<Point>> design;
    const int kShaft = 180;
    const int kBottom = 960;

    auto add_bent = [&](int deg) {
        int m = (deg < 0) ? -deg : deg;
        int side = (deg < 0) ? -1 : 1;
        int shift = (m < 23) ? 0 : (m < 68) ? 100 : 180;
        int jx = 500 - side * shift;
        int jy = (m > 112) ? 420 : 520;
        int len = (m > 150) ? 520 : (m > 112) ? 640 : 420;
        design.push_back(make_bar(jx, kBottom, 0, kBottom - jy, kShaft));
        if (m != 0) design.push_back(make_disc(jx, jy, kShaft / 2, 12));
        design.push_back(make_arrow(jx, jy, deg, len));
    };

    switch (kind) {
        case kTurnSlightLeft:  add_bent(-45); break;
        case kTurnSlightRight: add_bent(45);  break;
        case kTurnLeft:        add_bent(-90); break;
        case kTurnRight:       add_bent(90);  break;
        case kTurnSharpLeft:   add_bent(-135); break;
        case kTurnSharpRight:  add_bent(135); break;
        case kTurnUTurnLeft:
        case kTurnUTurnRight: {
            int side = (kind == kTurnUTurnLeft) ? -1 : 1;
            int r = 200, cy = 420;
            design.push_back(make_bar(500 - side * r, kBottom, 0, kBottom - cy, kShaft));
            design.push_back(make_band(500, cy, r - kShaft / 2, r + kShaft / 2, -90, 90, 10));
            design.push_back(make_arrow(500 + side * r, cy, 180, 420));
            break;
        }
        case kTurnRoundabout: {
            const int cx = 500, cy = 420, r0 = 180, r1 = 270, rm = 225;
            design.push_back(make_bar(cx, kBottom, 0, kBottom - (cy + rm), kShaft));
            design.push_back(make_band(cx, cy, r0, r1, 0, 180, 12));
            design.push_back(make_band(cx, cy, r0, r1, 180, 360, 12));
            break;
        }
        case kTurnArrive: {
            design.push_back(make_bar(400, 900, 0, 740, 60));
            std::vector<Point> f;
            f.push_back({430, 170});
            f.push_back({800, 170});
            f.push_back({700, 305});
            f.push_back({800, 440});
            f.push_back({430, 440});
            design.push_back(f);
            break;
        }
        default: // kTurnStraight
            add_bent(0);
            break;
    }

    // Fit 0..1000 design square cleanly into cluster glyph box
    const int bw = box.x1 - box.x0;
    const int bh = box.y1 - box.y0;
    for (size_t i = 0; i < design.size(); ++i) {
        for (size_t k = 0; k < design[i].size(); ++k) {
            int x = design[i][k].x;
            int y = design[i][k].y;
            if (x < 0) x = 0; else if (x > 1000) x = 1000;
            if (y < 0) y = 0; else if (y > 1000) y = 1000;
            design[i][k].x = static_cast<int16_t>(box.x0 + (x * bw + 500) / 1000);
            design[i][k].y = static_cast<int16_t>(box.y0 + (y * bh + 500) / 1000);
        }
    }
    return design;
}

inline void format_distance(int32_t meters, std::string* out_num, std::string* out_unit) {
    char buf[24];
    if (meters < 0) meters = 0;
    if (meters < 1000) {
        int32_t shown = meters;
        if (shown >= 100) shown = ((shown + 5) / 10) * 10;
        else if (shown >= 20) shown = ((shown + 2) / 5) * 5;
        std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(shown));
        *out_num  = buf;
        *out_unit = "m";
    } else if (meters < 10000) {
        int32_t tenths = (meters + 50) / 100;
        std::snprintf(buf, sizeof(buf), "%d.%d", static_cast<int>(tenths / 10), static_cast<int>(tenths % 10));
        *out_num  = buf;
        *out_unit = "km";
    } else {
        int32_t km = (meters + 500) / 1000;
        std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(km));
        *out_num  = buf;
        *out_unit = "km";
    }
}

inline Rect fit_glyph_box(int canvas_w, int canvas_h) {
    // Exact BMW F30/F35 factory arrow placement (verified on 6WA 176x126 & HUD 126x77):
    //   126x77  -> {37, 23, 82, 68}
    //   176x126 -> {52, 38, 115, 111}
    if (canvas_w < 40 || canvas_h < 40 || canvas_w > 1023 || canvas_h > 1023) {
        return {37, 23, 82, 68};
    }
    Rect r;
    r.x0 = static_cast<int16_t>((canvas_w * 37 + 63) / 126);
    r.x1 = static_cast<int16_t>((canvas_w * 82 + 63) / 126);
    r.y0 = static_cast<int16_t>((canvas_h * 23 + 38) / 77);
    r.y1 = static_cast<int16_t>((canvas_h * 68 + 38) / 77);
    if (r.x1 <= r.x0 + 16) r.x1 = static_cast<int16_t>(r.x0 + 16);
    if (r.y1 <= r.y0 + 16) r.y1 = static_cast<int16_t>(r.y0 + 16);
    if (r.x1 >= canvas_w)  r.x1 = static_cast<int16_t>(canvas_w - 1);
    if (r.y1 >= canvas_h)  r.y1 = static_cast<int16_t>(canvas_h - 1);
    return r;
}

// Draw Real-Time BMW Compass Rose (6 polygons total -> fast MOST draw):
//   - Bright orange outer dial ring + fixed 12-o'clock car-nose index triangle
//   - Rotating Bright White North pointer (longer sharp tip) + Bright Orange South tail + white center pivot
// heading_deg: clockwise degrees from True North (0=N, 90=E, 180=S, 270=W; <0 defaults to North-up)
inline void append_compass(int heading_deg, int cx, int cy, int radius,
                           std::vector<ColoredPoly>& out) {
    if (radius < 16) return;
    const int ring_t = (radius >= 40) ? 4 : 3;
    const int r0     = radius - ring_t;
    const int north_deg = (heading_deg >= 0) ? ((360 - (heading_deg % 360)) % 360) : 0;
    const int south_deg = (north_deg + 180) % 360;
    const int n_len     = r0 - 2;
    const int s_len     = (n_len * 72) / 100;
    const int half_w    = (radius >= 40) ? 10 : ((radius >= 28) ? 8 : 6);
    const int pivot_r   = (radius >= 40) ? 4 : 3;

    // Orange pass first (ring + fixed top car-nose marker + south tail) -> single SetFillColor(5)
    out.push_back({kHudFillColorOrange, make_band(cx, cy, r0, radius, -90, 90, 12)});
    out.push_back({kHudFillColorOrange, make_band(cx, cy, r0, radius, 90, 270, 12)});

    // Fixed 12-o'clock car-nose triangle at outer top of compass dial
    const int tick_h = (radius >= 40) ? 6 : 5;
    const int tick_w = (radius >= 40) ? 5 : 4;
    std::vector<Point> nose;
    nose.push_back({static_cast<int16_t>(cx), static_cast<int16_t>(cy - radius - tick_h + 2)});
    nose.push_back({static_cast<int16_t>(cx - tick_w), static_cast<int16_t>(cy - radius + 2)});
    nose.push_back({static_cast<int16_t>(cx + tick_w), static_cast<int16_t>(cy - radius + 2)});
    out.push_back({kHudFillColorOrange, nose});

    std::vector<Point> south_needle;
    south_needle.push_back(along(cx, cy, south_deg, s_len, 0));
    south_needle.push_back(along(cx, cy, south_deg, 0, -half_w));
    south_needle.push_back(along(cx, cy, south_deg, 0, half_w));
    out.push_back({kHudFillColorOrange, south_needle});

    // Bright White pass (sharp North pointer + center pivot dot) -> single SetFillColor(7)
    std::vector<Point> north_needle;
    north_needle.push_back(along(cx, cy, north_deg, n_len, 0));
    north_needle.push_back(along(cx, cy, north_deg, 0, -half_w));
    north_needle.push_back(along(cx, cy, north_deg, 0, half_w));
    out.push_back({kHudFillColorWhite, north_needle});
    out.push_back({kHudFillColorWhite, make_disc(cx, cy, pivot_r, 8)});
}

inline const char* compass_dir_label(int heading_deg, bool allow_unicode) {
    if (heading_deg < 0) return "";
    int idx = (((heading_deg % 360) + 22) / 45) % 8;
    static const char* const kZh[8] = {"北", "东北", "东", "东南", "南", "西南", "西", "西北"};
    static const char* const kEn[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    return allow_unicode ? kZh[idx] : kEn[idx];
}

// Compose complete 2-mode 6WA scene (NO approach bar, NO fuel bar):
//   Mode 1 (nav_active): Top-center main turn arrow + optional top-left speed-limit sign + large bottom 6-lane arrows
//   Mode 2 (cruise):     Real-time BMW compass rose (+ side-by-side speed-limit sign when active)
inline std::vector<ColoredPoly> build_6wa_scene(bool nav_active, int32_t next_turn,
                                                bool assist_active, int32_t camera_speed,
                                                int compass_deg, int canvas_w, int canvas_h) {
    std::vector<ColoredPoly> out;
    if (canvas_w < 40 || canvas_h < 40) { canvas_w = 126; canvas_h = 77; }

    const bool big_canvas = (canvas_w >= 150 && canvas_h >= 100);
    const int cx = canvas_w / 2;

    if (nav_active) {
        const LaneStrip lanes = derive_lanes_from_turn(next_turn);
        const bool show_lanes = (lanes.count > 0);
        const bool show_badge = (assist_active && camera_speed > 0 && big_canvas);

        Rect arrow_box;
        if (show_lanes) {
            // Strictly top-center main turn arrow so the 6-lane guidance strip below gets maximum height!
            const int aw = big_canvas ? 54 : 36;
            const int ah = big_canvas ? 54 : 34;
            arrow_box.x0 = static_cast<int16_t>(cx - aw / 2);
            arrow_box.x1 = static_cast<int16_t>(cx + aw / 2);
            arrow_box.y0 = 2;
            arrow_box.y1 = static_cast<int16_t>(2 + ah);
        } else {
            arrow_box = fit_glyph_box(canvas_w, canvas_h);
        }

        const auto polys = build_turn_polygons(map_carlife_turn(next_turn), arrow_box);
        for (size_t i = 0; i < polys.size(); ++i) {
            out.push_back({kHudFillColorFactory, polys[i]});
        }
        if (show_badge) {
            // Top-left speed-limit sign (x=2..42) -> zero overlap with top-center arrow (x=61..115)
            append_speed_limit_sign(camera_speed, 22, 24, 20, out);
        }
        if (show_lanes) {
            const int lane_y = big_canvas ? 60 : 39;
            const int lane_h = canvas_h - lane_y - 2;
            append_lane_strip(lanes, canvas_w, canvas_h, lane_y, lane_h, out);
        }
    } else {
        // Mode 2 (Cruise): Real-Time Compass Rose (+ side-by-side speed-limit sign when active)
        if (assist_active && camera_speed > 0) {
            if (big_canvas) {
                append_speed_limit_sign(camera_speed, 40, canvas_h / 2 + 2, 34, out);
                append_compass(compass_deg, canvas_w - 44, canvas_h / 2 + 2, 34, out);
            } else {
                append_speed_limit_sign(camera_speed, 28, canvas_h / 2 + 1, 22, out);
                append_compass(compass_deg, canvas_w - 30, canvas_h / 2 + 1, 22, out);
            }
        } else {
            const int rad = big_canvas ? 48 : 30;
            append_compass(compass_deg, cx, canvas_h / 2 + 3, rad, out);
        }
    }
    return out;
}

} // namespace hud6wa
} // namespace carlink
