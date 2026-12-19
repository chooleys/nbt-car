#include "id6_env.hpp"
#include "video_renderer.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace carlink {

namespace {

bool parse_WxH(const char* str, uint32_t* out_w, uint32_t* out_h) {
    if (!str) return false;
    unsigned w = 0, h = 0;
    if (std::sscanf(str, "%u%*[xX_]%u", &w, &h) == 2 && w >= 640 && h >= 360 && w <= 3840 && h <= 2160) {
        *out_w = w;
        *out_h = h;
        return true;
    }
    return false;
}

std::string to_lower_copy(const char* s) {
    std::string out;
    if (!s) return out;
    for (; *s; ++s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*s))));
    }
    return out;
}

} // namespace

Id6HeadUnitProfile detect_id6_headunit_profile(const char* carplay_ini_path) {
    Id6HeadUnitProfile prof;
    prof.width           = 1280;
    prof.height          = 480;
    prof.dpi             = 160;
    prof.has_touchscreen = false;
    prof.has_carplay_ini = false;
    prof.source          = "default";

    // 1. Try parsing factory NBT EVO CarPlay config (/var/opt/conn/carplay/carplay.ini)
    //    Common across F-series, G-series, MINI, and J29 Supra ID5/ID6 units.
    if (carplay_ini_path) {
        FILE* fp = std::fopen(carplay_ini_path, "r");
        if (fp) {
            prof.has_carplay_ini = true;
            char line[256];
            uint32_t ini_w = 0, ini_h = 0;
            while (std::fgets(line, sizeof(line), fp)) {
                std::string low = to_lower_copy(line);
                if (low.empty() || low[0] == '#' || low[0] == ';') continue;

                // Match patterns like "1280_480", "1440x540", "1180x480", "width=1440", "height=540"
                size_t eq = low.find('=');
                if (eq != std::string::npos) {
                    std::string k = low.substr(0, eq);
                    std::string v = low.substr(eq + 1);
                    uint32_t tw = 0, th = 0;
                    if (parse_WxH(v.c_str(), &tw, &th)) {
                        ini_w = tw;
                        ini_h = th;
                    } else if (k.find("width") != std::string::npos) {
                        unsigned val = static_cast<unsigned>(std::atoi(v.c_str()));
                        if (val >= 640 && val <= 3840) ini_w = val;
                    } else if (k.find("height") != std::string::npos) {
                        unsigned val = static_cast<unsigned>(std::atoi(v.c_str()));
                        if (val >= 360 && val <= 2160) ini_h = val;
                    } else if (k.find("touch") != std::string::npos) {
                        if (v.find("1") != std::string::npos || v.find("true") != std::string::npos ||
                            v.find("high") != std::string::npos) {
                            prof.has_touchscreen = true;
                        }
                    }
                } else {
                    // Check section or bare token e.g. [1440_540]
                    const char* p = low.c_str();
                    while (*p) {
                        if (std::isdigit(static_cast<unsigned char>(*p))) {
                            uint32_t tw = 0, th = 0;
                            if (parse_WxH(p, &tw, &th)) {
                                ini_w = tw;
                                ini_h = th;
                                break;
                            }
                        }
                        ++p;
                    }
                }
            }
            std::fclose(fp);
            if (ini_w > 0 && ini_h > 0) {
                prof.width  = ini_w;
                prof.height = ini_h;
                prof.source = "carplay.ini";
            }
        }
    }

    // 2. If carplay.ini did not provide dimensions, probe QNX Screen directly
    if (prof.source == "default") {
        media::DisplayGeometry g = media::VideoRenderer::probe_display_geometry(0, 0);
        if (g.width > 0 && g.height > 0) {
            prof.width  = g.width;
            prof.height = g.height;
            prof.source = "qnx-screen";
        }
    }

    // 3. Respect NBT-AAD compatible environment overrides (NBT_SCREEN / NBT_VID_DPI)
    const char* env_screen = std::getenv("NBT_SCREEN");
    if (env_screen) {
        uint32_t ew = 0, eh = 0;
        if (parse_WxH(env_screen, &ew, &eh)) {
            prof.width  = ew;
            prof.height = eh;
            prof.source = "env:NBT_SCREEN";
        }
    }

    const char* env_dpi = std::getenv("NBT_VID_DPI");
    if (env_dpi) {
        int d = std::atoi(env_dpi);
        if (d >= 100 && d <= 480) {
            prof.dpi = static_cast<uint32_t>(d);
        }
    } else if (prof.width >= 1440) {
        // 10.25" ID6 screens (1440x540) look sharper at DPI ~180
        prof.dpi = 180;
    }

    std::printf("[ID6-ENV] Detected CID: %ux%u dpi=%u touch=%d (source=%s, carplay.ini=%d)\n",
                prof.width, prof.height, prof.dpi,
                prof.has_touchscreen ? 1 : 0,
                prof.source.c_str(),
                prof.has_carplay_ini ? 1 : 0);
    return prof;
}

} // namespace carlink
