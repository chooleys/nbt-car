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

// 100% Convex 4-Vertex-Rectangle 7-Segment Vector Digits (0..9):
// Every stroke is a strict 4-vertex convex rectangle so BMW F30/F35 6WA KOMBI hardware rasterizer
// NEVER rejects concave or high-vertex polygons! (1..5 quads per digit -> fast MOST draw)
inline void append_vector_number(int value, int cx, int y0, int digit_h, uint8_t color,
                                 std::vector<ColoredPoly>& out) {
    // Bitmask: 0=A(top), 1=B(top-R), 2=C(bot-R), 3=D(bot), 4=E(bot-L), 5=F(top-L), 6=G(mid)
    static const uint8_t kSegMask[10] = {
        0x3FU, // 0: A B C D E F
        0x06U, // 1: B C
        0x5BU, // 2: A B G E D
        0x4FU, // 3: A B G C D
        0x66U, // 4: F G B C
        0x6DU, // 5: A F G C D
        0x7DU, // 6: A F E D C G
        0x07U, // 7: A B C
        0x7FU, // 8: A B C D E F G
        0x6FU  // 9: A B C D F G
    };
    if (digit_h < 10) return;
    if (value < 0) value = 0;
    if (value > 999) value = 999;

    int ds[3], cnt = 0;
    do { ds[cnt++] = value % 10; value /= 10; } while (value && cnt < 3);

    const int dw  = (digit_h * 56 + 50) / 100;
    int t         = (digit_h * 15 + 50) / 100;
    if (t < 3) t  = 3;
    int gap       = (digit_h * 16 + 50) / 100;
    if (gap < 3) gap = 3;
    const int total_w = cnt * dw + (cnt - 1) * gap;
    int x = cx - total_w / 2;
    const int y1   = y0 + digit_h;
    const int ym0  = y0 + (digit_h - t) / 2;
    const int ym1  = ym0 + t;

    for (int i = cnt - 1; i >= 0; --i, x += dw + gap) {
        const uint8_t m = kSegMask[ds[i]];
        const int x0 = x;
        const int x1 = x + dw;

        // Special centered '1' when it's a single digit or for clean visual spacing
        if (ds[i] == 1) {
            int rx0 = (cnt == 1) ? (cx - t / 2) : (x1 - t);
            out.push_back({color, make_rect(rx0, y0, rx0 + t, y1)});
            continue;
        }
        if (m & 0x01U) out.push_back({color, make_rect(x0, y0, x1, y0 + t)});     // A: top
        if (m & 0x40U) out.push_back({color, make_rect(x0, ym0, x1, ym1)});       // G: mid
        if (m & 0x08U) out.push_back({color, make_rect(x0, y1 - t, x1, y1)});     // D: bot

        // Merge full-height vertical sides (E+F or B+C) into 1 quad to halve MOST calls
        if ((m & 0x30U) == 0x30U) {
            out.push_back({color, make_rect(x0, y0, x0 + t, y1)});                // E+F: full left
        } else {
            if (m & 0x20U) out.push_back({color, make_rect(x0, y0, x0 + t, ym1)}); // F: top-left
            if (m & 0x10U) out.push_back({color, make_rect(x0, ym0, x0 + t, y1)}); // E: bot-left
        }
        if ((m & 0x06U) == 0x06U) {
            out.push_back({color, make_rect(x1 - t, y0, x1, y1)});                // B+C: full right
        } else {
            if (m & 0x02U) out.push_back({color, make_rect(x1 - t, y0, x1, ym1)}); // B: top-right
            if (m & 0x04U) out.push_back({color, make_rect(x1 - t, ym0, x1, y1)}); // C: bot-right
        }
    }
}

// Draw crisp Ambient Temperature (e.g. "22°C", "-3°C") using 100% strict 4-vertex convex quads!
inline void append_vector_temp_c(int temp_c, int cx, int y0, int digit_h, uint8_t color,
                                 std::vector<ColoredPoly>& out) {
    if (digit_h < 12) return;
    if (temp_c < -40) temp_c = -40;
    if (temp_c > 85)  temp_c = 85;
    const bool neg = (temp_c < 0);
    int v = neg ? -temp_c : temp_c;
    int ds[2], cnt = 0;
    do { ds[cnt++] = v % 10; v /= 10; } while (v && cnt < 2);

    const int dw   = (digit_h * 52 + 50) / 100;
    int t          = (digit_h * 16 + 50) / 100;
    if (t < 3) t   = 3;
    int gap        = (digit_h * 14 + 50) / 100;
    if (gap < 2) gap = 2;
    const int neg_w = neg ? (dw * 65 / 100 + gap) : 0;
    const int deg_s = (t + 1 >= 4) ? (t + 1) : 4;
    const int c_w   = (dw * 88 + 50) / 100;
    const int num_w = cnt * dw + (cnt - 1) * gap;
    const int total_w = neg_w + num_w + gap + deg_s + gap + c_w;

    int x = cx - total_w / 2;
    const int y1  = y0 + digit_h;
    const int ym0 = y0 + (digit_h - t) / 2;
    const int ym1 = ym0 + t;

    if (neg) {
        int mw = dw * 65 / 100;
        out.push_back({color, make_rect(x, ym0, x + mw, ym1)});
        x += mw + gap;
    }

    // Draw digits using the same 4-vertex convex 7-segment strokes
    static const uint8_t kSegMask[10] = {
        0x3FU, 0x06U, 0x5BU, 0x4FU, 0x66U, 0x6DU, 0x7DU, 0x07U, 0x7FU, 0x6FU
    };
    for (int i = cnt - 1; i >= 0; --i, x += dw + gap) {
        const uint8_t m = kSegMask[ds[i]];
        const int x0 = x;
        const int x1 = x + dw;
        if (ds[i] == 1) {
            int rx0 = x0 + (dw - t) / 2;
            out.push_back({color, make_rect(rx0, y0, rx0 + t, y1)});
            continue;
        }
        if (m & 0x01U) out.push_back({color, make_rect(x0, y0, x1, y0 + t)});
        if (m & 0x40U) out.push_back({color, make_rect(x0, ym0, x1, ym1)});
        if (m & 0x08U) out.push_back({color, make_rect(x0, y1 - t, x1, y1)});
        if ((m & 0x30U) == 0x30U) {
            out.push_back({color, make_rect(x0, y0, x0 + t, y1)});
        } else {
            if (m & 0x20U) out.push_back({color, make_rect(x0, y0, x0 + t, ym1)});
            if (m & 0x10U) out.push_back({color, make_rect(x0, ym0, x0 + t, y1)});
        }
        if ((m & 0x06U) == 0x06U) {
            out.push_back({color, make_rect(x1 - t, y0, x1, y1)});
        } else {
            if (m & 0x02U) out.push_back({color, make_rect(x1 - t, y0, x1, ym1)});
            if (m & 0x04U) out.push_back({color, make_rect(x1 - t, ym0, x1, y1)});
        }
    }

    // Crisp top-aligned degree square '°' (1 convex quad)
    out.push_back({color, make_rect(x, y0 + 1, x + deg_s, y0 + 1 + deg_s)});
    x += deg_s + gap;

    // Crisp capital 'C' (3 convex quads: top, left, bottom)
    out.push_back({color, make_rect(x, y0, x + c_w, y0 + t)});
    out.push_back({color, make_rect(x, y0, x + t, y1)});
    out.push_back({color, make_rect(x, y1 - t, x + c_w, y1)});
}

// Draw Speed-Limit Sign using 8 strict 4-vertex convex ring quads (orange) + 4-vertex 7-seg digits (white)
inline void append_speed_limit_sign(int speed_kmh, int cx, int cy, int radius,
                                    std::vector<ColoredPoly>& out) {
    if (radius < 12) return;
    int ring_t = (radius >= 28) ? 5 : ((radius >= 20) ? 4 : 3);
    int r0 = radius - ring_t;
    for (int i = 0; i < 8; ++i) {
        int a0 = i * 45 - 22;
        int a1 = a0 + 45;
        std::vector<Point> q;
        q.push_back(along(cx, cy, a0, radius, 0));
        q.push_back(along(cx, cy, a1, radius, 0));
        q.push_back(along(cx, cy, a1, r0, 0));
        q.push_back(along(cx, cy, a0, r0, 0));
        out.push_back({kHudFillColorOrange, q});
    }
    if (speed_kmh > 0) {
        int dh = (speed_kmh >= 100) ? ((radius * 72) / 100) : ((radius * 92) / 100);
        if (dh < 10) dh = 10;
        append_vector_number(speed_kmh, cx, cy - dh / 2, dh, kHudFillColorWhite, out);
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

// Compose clean 2-mode 6WA scene:
//   Mode 1 (nav_active): Large OEM-sized main turn arrow (+ optional top-left speed-limit sign)
//   Mode 2 (cruise):     NO arrow! Large live digital speedometer + ambient temp (°C) directly below speed
//                        (+ left speed-limit sign when active; speed turns orange when exceeding limit)
inline std::vector<ColoredPoly> build_6wa_scene(bool nav_active, int32_t next_turn,
                                                bool assist_active, int32_t camera_speed,
                                                int car_speed_kmh, int ext_temp_c, bool has_temp,
                                                int canvas_w, int canvas_h) {
    std::vector<ColoredPoly> out;
    if (canvas_w < 40 || canvas_h < 40) { canvas_w = 126; canvas_h = 77; }

    const bool big_canvas = (canvas_w >= 150 && canvas_h >= 100);
    const int cx = canvas_w / 2;

    if (nav_active) {
        const bool show_badge = (assist_active && camera_speed > 0 && big_canvas);
        Rect arrow_box = fit_glyph_box(canvas_w, canvas_h);
        if (show_badge) {
            // Shift main turn arrow slightly right so top-left speed-limit sign never overlaps
            arrow_box.x0 = static_cast<int16_t>(arrow_box.x0 + 18);
            arrow_box.x1 = static_cast<int16_t>(arrow_box.x1 + 18);
            if (arrow_box.x1 >= canvas_w - 4) {
                int over = arrow_box.x1 - (canvas_w - 4);
                arrow_box.x0 = static_cast<int16_t>(arrow_box.x0 - over);
                arrow_box.x1 = static_cast<int16_t>(arrow_box.x1 - over);
            }
        }
        const auto polys = build_turn_polygons(map_carlife_turn(next_turn), arrow_box);
        for (size_t i = 0; i < polys.size(); ++i) {
            out.push_back({kHudFillColorFactory, polys[i]});
        }
        if (show_badge) {
            append_speed_limit_sign(camera_speed, 26, 26, 21, out);
        }
    } else {
        // Mode 2 (Cruise): Large crisp 4-vertex convex 7-segment digital speedometer + ambient temp directly below
        const int spd = (car_speed_kmh >= 0) ? car_speed_kmh : 0;
        const bool overspeed = (assist_active && camera_speed > 0 && car_speed_kmh > camera_speed);
        // Factory swatch 4 (white by day / BMW orange by night, car-verified!) -> bright orange 5 on overspeed
        const uint8_t spd_col = overspeed ? kHudFillColorOrange : kHudFillColorFactory;

        if (assist_active && camera_speed > 0) {
            // Side-by-side: Left = Speed-Limit Sign, Right = Live Speed (+ ambient temp underneath)
            if (big_canvas) {
                append_speed_limit_sign(camera_speed, 40, has_temp ? 52 : (canvas_h / 2), 34, out);
                if (has_temp) {
                    const int dh = (spd >= 100) ? 38 : 50;
                    append_vector_number(spd, canvas_w - 44, 16, dh, spd_col, out);
                    append_vector_temp_c(ext_temp_c, canvas_w - 44, 84, 22, kHudFillColorOrange, out);
                } else {
                    const int dh = (spd >= 100) ? 40 : 54;
                    append_vector_number(spd, canvas_w - 44, (canvas_h - dh) / 2, dh, spd_col, out);
                }
            } else {
                append_speed_limit_sign(camera_speed, 28, canvas_h / 2, 22, out);
                if (has_temp) {
                    const int dh = (spd >= 100) ? 24 : 32;
                    append_vector_number(spd, canvas_w - 30, 8, dh, spd_col, out);
                    append_vector_temp_c(ext_temp_c, canvas_w - 30, 48, 16, kHudFillColorOrange, out);
                } else {
                    const int dh = (spd >= 100) ? 26 : 36;
                    append_vector_number(spd, canvas_w - 30, (canvas_h - dh) / 2, dh, spd_col, out);
                }
            }
        } else {
            // Centered HUGE digital speedometer + ambient temp (°C) directly below speed
            if (has_temp) {
                if (big_canvas) {
                    const int dh = (spd >= 100) ? 50 : 62;
                    append_vector_number(spd, cx, 10, dh, spd_col, out);
                    append_vector_temp_c(ext_temp_c, cx, 86, 26, kHudFillColorOrange, out);
                } else {
                    const int dh = (spd >= 100) ? 32 : 40;
                    append_vector_number(spd, cx, 5, dh, spd_col, out);
                    append_vector_temp_c(ext_temp_c, cx, 52, 18, kHudFillColorOrange, out);
                }
            } else {
                const int dh = big_canvas ? ((spd >= 100) ? 58 : 72) : ((spd >= 100) ? 38 : 48);
                append_vector_number(spd, cx, (canvas_h - dh) / 2, dh, spd_col, out);
            }
        }
    }
    return out;
}

} // namespace hud6wa
} // namespace carlink
