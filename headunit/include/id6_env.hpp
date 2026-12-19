#pragma once

#include <stdint.h>
#include <string>

namespace carlink {

/**
 * Universal BMW / MINI / Supra NBT EVO (ID5/ID6) runtime environment auto-detector.
 *
 * Modeled directly on NBT-AAD's cross-model ID6 discovery strategy:
 *  1. Parses /var/opt/conn/carplay/carplay.ini (present on NBT EVO ID5/ID6 units)
 *     for physical CID resolution (e.g. 1280x480, 1440x540, 1180x480, 800x480)
 *     and native touchscreen availability.
 *  2. Falls back to QNX Screen display probing (SCREEN_PROPERTY_SIZE).
 *  3. Supports NBT_SCREEN (e.g. "1440x540" or "1280_480") and NBT_VID_DPI env overrides
 *     for retrofitted screens or units without a factory CarPlay FSC/config.
 */
struct Id6HeadUnitProfile {
    uint32_t    width;
    uint32_t    height;
    uint32_t    dpi;
    bool        has_touchscreen;
    bool        has_carplay_ini;
    std::string source; // e.g. "env:NBT_SCREEN", "carplay.ini", "qnx-screen", "default"
};

Id6HeadUnitProfile detect_id6_headunit_profile(
    const char* carplay_ini_path = "/var/opt/conn/carplay/carplay.ini");

} // namespace carlink
