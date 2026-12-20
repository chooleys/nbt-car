#pragma once

#include <stdint.h>
#include <functional>

namespace carlink {
namespace media {

/**
 * Translucent BMW ID6 Volume Pill Overlay on dedicated LayerManager surface 1285.
 *
 * - Completely isolated from CarPlay (1280), NBT-AAD (1281/1282/1284), and CarLife+ video (1283).
 * - Uses runtime dlopen("libscreen.so.1") to create a full-panel double-buffered RGBA8888 window "1285"
 *   with transparent background (0x00000000).
 * - Mirrors real BMW AudioMaster amplifier volume (MOST FBlock 0x20 fkt 0x0C08) while CarLife+ is shown,
 *   and auto-clears to transparent after 1.4s without running any LayerManagerControl calls per step.
 */
class VolumeOsd {
public:
    static const uint32_t kSurfaceId = 1285U;

    VolumeOsd();
    ~VolumeOsd();

    bool start(uint32_t panel_width, uint32_t panel_height,
               std::function<void(uint32_t surface_id)> on_surface_ready);
    void stop();

    void set_overlay_shown(bool shown);
    void set_volume_percent(int pct);
    bool is_surface_ready() const;

private:
    struct Impl;
    Impl* impl_;
};

} // namespace media
} // namespace carlink
