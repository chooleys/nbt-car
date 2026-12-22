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
    kFktSetFillColor     = 0x21BU,
    kFktSetFillMode      = 0x21CU,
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
static const uint8_t kHudPolyFilled       = 3U;

struct Point {
    int16_t x;
    int16_t y;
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
            cp == ' ' || cp == '.' || cp == '-' || cp == '/') {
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

// Map Baidu CarLife / Amap / OPPO Car+ CarlifeNaviNextTurnInfo `action` code to TurnKind
inline TurnKind map_carlife_action(int32_t action) {
    // Standard Baidu CarLife & AutoNavi/OPPO Car+ turn icon IDs:
    //   1=straight, 2=slight-right / front-right, 3=turn-right, 4=sharp-right,
    //   5=u-turn-left, 6=sharp-left, 7=turn-left, 8=slight-left / front-left,
    //   9=u-turn, 10/17/18/21/22=roundabout, 15/16/20/23=destination/arrive
    switch (action) {
        case 2:
        case 12:
        case 24:
            return kTurnSlightRight;
        case 3:
            return kTurnRight;
        case 4:
        case 13:
            return kTurnSharpRight;
        case 5:
        case 19:
            return kTurnUTurnLeft;
        case 9:
            return kTurnUTurnRight;
        case 6:
        case 14:
            return kTurnSharpLeft;
        case 7:
            return kTurnLeft;
        case 8:
        case 11:
        case 25:
            return kTurnSlightLeft;
        case 10:
        case 17:
        case 18:
        case 21:
        case 22:
            return kTurnRoundabout;
        case 15:
        case 16:
        case 20:
        case 23:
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
    // Default BMW F30/F35 6WA cluster buffer is 176x126 (HUD is 126x77).
    // Center a crisp square glyph box inside the measured buffer with safe padding.
    if (canvas_w < 40 || canvas_h < 40 || canvas_w > 400 || canvas_h > 300) {
        return {55, 18, 155, 118};
    }
    int side = (canvas_h * 78) / 100;
    if (side > (canvas_w * 78) / 100) side = (canvas_w * 78) / 100;
    if (side < 36) side = 36;
    int x0 = (canvas_w - side) / 2;
    int y0 = (canvas_h - side) / 2;
    Rect r;
    r.x0 = static_cast<int16_t>(x0);
    r.y0 = static_cast<int16_t>(y0);
    r.x1 = static_cast<int16_t>(x0 + side);
    r.y1 = static_cast<int16_t>(y0 + side);
    return r;
}

} // namespace hud6wa
} // namespace carlink
