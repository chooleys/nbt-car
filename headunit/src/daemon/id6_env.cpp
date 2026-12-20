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

bool parse_lm_resolution_line(const char* line, uint32_t* out_w, uint32_t* out_h) {
    if (!line) return false;
    const char* r = std::strstr(line, "resolution:");
    if (!r) return false;
    const char* x = std::strstr(r, "x=");
    const char* y = x ? std::strstr(x, "y=") : nullptr;
    if (!x || !y) return false;
    int w = std::atoi(x + 2);
    int h = std::atoi(y + 2);
    if (w >= 640 && w <= 4096 && h >= 360 && h <= 2160) {
        *out_w = static_cast<uint32_t>(w);
        *out_h = static_cast<uint32_t>(h);
        return true;
    }
    return false;
}

bool probe_layermanager_screen0(uint32_t* out_w, uint32_t* out_h) {
#ifdef __QNX_NBT_EVO__
    FILE* p = ::popen("/opt/sys/bin/LayerManagerControl get screen 0 2>/dev/null", "r");
    if (!p) return false;
    char line[256];
    bool found = false;
    while (std::fgets(line, sizeof(line), p)) {
        uint32_t w = 0, h = 0;
        if (!found && parse_lm_resolution_line(line, &w, &h)) {
            *out_w = w;
            *out_h = h;
            found = true;
        }
    }
    ::pclose(p);
    return found;
#else
    (void)out_w;
    (void)out_h;
    return false;
#endif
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

    uint32_t ini_w = 0, ini_h = 0;

    // 1. Parse factory NBT EVO CarPlay config (/var/opt/conn/carplay/carplay.ini)
    if (carplay_ini_path) {
        FILE* fp = std::fopen(carplay_ini_path, "r");
        if (fp) {
            prof.has_carplay_ini = true;
            char line[256];
            while (std::fgets(line, sizeof(line), fp)) {
                std::string low = to_lower_copy(line);
                if (low.empty()) continue;

                // "#Coded is: def,800_480,touch_screen" carries the real touch_screen coding flag!
                if (low[0] == '#' || low[0] == ';') {
                    if (low.find("coded is:") != std::string::npos && low.find("touch") != std::string::npos) {
                        prof.has_touchscreen = true;
                    }
                    continue;
                }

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
                            v.find("high") != std::string::npos || v.find("yes") != std::string::npos) {
                            prof.has_touchscreen = true;
                        }
                    }
                } else {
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
            if (ini_w == 1180 && ini_h == 480) {
                // MINI 1180_480 CarPlay window lives on a 1280x480 physical panel
                prof.width  = 1280;
                prof.height = 480;
                prof.source = "carplay.ini(1180->1280)";
            } else if (ini_w > 0 && ini_h > 0) {
                prof.width  = ini_w;
                prof.height = ini_h;
                prof.source = "carplay.ini";
            }
        }
    }

    // 2. Always probe the TRUE physical central display via LayerManagerControl get screen 0!
    //    On F30/F35 8.8" widescreens without fullscreen CarPlay coding, carplay.ini reports 800_480
    //    (the 2/3 left split-screen CarPlay box) while the real panel is 1280x480!
    uint32_t lm_w = 0, lm_h = 0;
    if (probe_layermanager_screen0(&lm_w, &lm_h)) {
        if (ini_w == 0 || ini_h == 0 || (lm_w >= prof.width && lm_h >= prof.height)) {
            prof.width  = lm_w;
            prof.height = lm_h;
            prof.source = (ini_w > 0 && (lm_w != ini_w || lm_h != ini_h))
                              ? "LayerManager(screen0>carplay.ini)"
                              : "LayerManager(screen0)";
        }
    } else if (prof.source == "default") {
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
