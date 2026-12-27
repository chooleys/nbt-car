#include "carlink_ipc.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace carlink {

static void set_defaults(DaemonConfig* cfg) {
    std::memset(cfg, 0, sizeof(*cfg));
    std::strncpy(cfg->device_name, "BMW-CarLink", sizeof(cfg->device_name) - 1);
    std::strncpy(cfg->wifi_iface, "uap0", sizeof(cfg->wifi_iface) - 1);
    std::strncpy(cfg->wifi_ssid, "BMW_CARLINK_5G", sizeof(cfg->wifi_ssid) - 1);
    std::strncpy(cfg->wifi_psk, "12345678", sizeof(cfg->wifi_psk) - 1);
    cfg->control_port  = 57219;
    cfg->rtsp_port     = 7236;
    cfg->width         = 0;   // auto-detect via carplay.ini / QNX Screen / NBT_SCREEN
    cfg->height        = 0;
    cfg->fps           = 30;
    cfg->dpi           = 0;   // auto-detect (160 for 8.8", 180 for 10.25", or NBT_VID_DPI)
    cfg->knob_mode             = 0;   // focus navigation first for non-touch F30
    cfg->audio_backend         = 0;   // BT A2DP passthrough in Phase 1
    cfg->log_level             = 2;
    cfg->hud_6wa_enable        = 1;   // 6WA cluster display ON by default
    cfg->rvc_auto_yield        = 1;   // Reverse gear RVC/PDC auto-yield ON by default
    cfg->car_gps_speed_feed    = 1;   // BMW speed + shark-fin GPS feedback ON by default
    cfg->auto_start_fullscreen = 1;   // Auto-start & auto-fullscreen ON by default
    cfg->auto_day_night        = 1;   // Headlight auto day/night ON by default
    cfg->fuel_tank_liters      = 60;  // BMW F30/F35 3-Series 60L tank capacity
    cfg->wifi_ssh_enable       = 0;   // Wi-Fi SSH OFF by default for security
}

static void trim_crlf(char* s) {
    size_t len = std::strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' || s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
}

bool load_config(const char* path, DaemonConfig* out_cfg) {
    set_defaults(out_cfg);
    if (!path) return false;

    FILE* fp = std::fopen(path, "r");
    if (!fp) {
        return false;
    }

    char line[256];
    while (std::fgets(line, sizeof(line), fp)) {
        trim_crlf(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';' || line[0] == '[') {
            continue;
        }
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char* key = line;
        char* val = eq + 1;
        while (*val == ' ' || *val == '\t') ++val;
        trim_crlf(key);

        if (std::strcmp(key, "device_name") == 0) {
            std::strncpy(out_cfg->device_name, val, sizeof(out_cfg->device_name) - 1);
        } else if (std::strcmp(key, "wifi_iface") == 0) {
            std::strncpy(out_cfg->wifi_iface, val, sizeof(out_cfg->wifi_iface) - 1);
        } else if (std::strcmp(key, "wifi_ssid") == 0) {
            std::strncpy(out_cfg->wifi_ssid, val, sizeof(out_cfg->wifi_ssid) - 1);
        } else if (std::strcmp(key, "wifi_psk") == 0) {
            std::strncpy(out_cfg->wifi_psk, val, sizeof(out_cfg->wifi_psk) - 1);
        } else if (std::strcmp(key, "control_port") == 0) {
            out_cfg->control_port = static_cast<uint16_t>(std::atoi(val));
        } else if (std::strcmp(key, "rtsp_port") == 0) {
            out_cfg->rtsp_port = static_cast<uint16_t>(std::atoi(val));
        } else if (std::strcmp(key, "width") == 0) {
            out_cfg->width = static_cast<uint32_t>(std::atoi(val));
        } else if (std::strcmp(key, "height") == 0) {
            out_cfg->height = static_cast<uint32_t>(std::atoi(val));
        } else if (std::strcmp(key, "fps") == 0) {
            out_cfg->fps = static_cast<uint32_t>(std::atoi(val));
        } else if (std::strcmp(key, "dpi") == 0) {
            out_cfg->dpi = static_cast<uint32_t>(std::atoi(val));
        } else if (std::strcmp(key, "knob_mode") == 0) {
            out_cfg->knob_mode = std::atoi(val);
        } else if (std::strcmp(key, "audio_backend") == 0) {
            out_cfg->audio_backend = std::atoi(val);
        } else if (std::strcmp(key, "log_level") == 0) {
            out_cfg->log_level = std::atoi(val);
        } else if (std::strcmp(key, "hud_6wa_enable") == 0) {
            out_cfg->hud_6wa_enable = (std::atoi(val) != 0) ? 1 : 0;
        } else if (std::strcmp(key, "rvc_auto_yield") == 0) {
            out_cfg->rvc_auto_yield = (std::atoi(val) != 0) ? 1 : 0;
        } else if (std::strcmp(key, "car_gps_speed_feed") == 0) {
            out_cfg->car_gps_speed_feed = (std::atoi(val) != 0) ? 1 : 0;
        } else if (std::strcmp(key, "auto_start_fullscreen") == 0) {
            out_cfg->auto_start_fullscreen = (std::atoi(val) != 0) ? 1 : 0;
        } else if (std::strcmp(key, "auto_day_night") == 0) {
            out_cfg->auto_day_night = (std::atoi(val) != 0) ? 1 : 0;
        } else if (std::strcmp(key, "fuel_tank_liters") == 0) {
            int l = std::atoi(val);
            if (l >= 20 && l <= 120) out_cfg->fuel_tank_liters = l;
        } else if (std::strcmp(key, "wifi_ssh_enable") == 0) {
            out_cfg->wifi_ssh_enable = (std::atoi(val) != 0) ? 1 : 0;
        }
    }

    std::fclose(fp);
    return true;
}

} // namespace carlink
