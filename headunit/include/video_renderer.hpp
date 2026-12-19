#pragma once

#include "rtp_ts_demuxer.hpp"

#include <stdint.h>

namespace carlink {
namespace media {

struct DisplayGeometry {
    uint32_t width;
    uint32_t height;
};

/**
 * QNX Screen Hardware Overlay + Pluggable H.264 Decoder Backend for BMW NBT EVO (hu-omap).
 *
 * - Queries native CID physical resolution via QNX Screen API (1280x480 on F30 8.8",
 *   1440x540 on 10.25", etc.) so ALL OPPO Car+ phones receive exact widescreen geometry.
 * - Uses NV12 hardware overlay buffer when CARLINK_USE_QNX_SCREEN=1.
 * - Supports instant visibility yield (set_visible(false)) on RVC/PDC preemption,
 *   then waits for the next IDR keyframe on resume to prevent visual artifacts.
 */
class VideoRenderer {
public:
    VideoRenderer();
    ~VideoRenderer();

    // Probe physical screen dimensions from QNX Screen (falls back to 1280x480 if unavailable)
    static DisplayGeometry probe_display_geometry(uint32_t fallback_w = 1280,
                                                  uint32_t fallback_h = 480);

    bool init(uint32_t width, uint32_t height, int z_order = 10);
    void shutdown();

    // Immediately show/hide QNX Screen overlay window (called on HMI foreground / RVC preempt)
    void set_visible(bool visible);
    bool is_visible() const { return visible_; }

    // Submit one complete Annex-B H.264 AccessUnit from RtpTsDemuxer
    bool submit_h264_frame(const AccessUnit& au);

    uint64_t decoded_frames() const { return decoded_frames_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }

private:
    bool present_nv12_planes(const uint8_t* y_plane, int y_stride,
                             const uint8_t* u_plane, int u_stride,
                             const uint8_t* v_plane, int v_stride,
                             uint32_t frame_w, uint32_t frame_h);

    bool     initialized_;
    bool     visible_;
    bool     wait_for_idr_;
    uint32_t width_;
    uint32_t height_;
    uint64_t decoded_frames_;

    struct Impl;
    Impl* impl_;
};

} // namespace media
} // namespace carlink
