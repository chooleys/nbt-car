#pragma once

#include "rtp_ts_demuxer.hpp"

#include <stdint.h>
#include <functional>
#include <string>
#include <vector>

namespace carlink {
namespace media {

static const char* kDefaultAnnexbFifo = "/var/opt/carlink/annexb.fifo";
static const char* kShmemOverlayFile  = "/dev/shmem/nbt-carlink-overlay";

/**
 * Universal BMW NBT EVO (ID5/ID6) Hardware H.264 Video Sink via QNX Screen Window Group
 * + QNX mm-renderer + mdevpush:/dev/name/local/mdev (TI OMAP5432 IVA-HD) + LayerManager surface "1283".
 *
 * Eliminates the TI OMAP5432 IVA-HD VIDDEC3 NV12 edge-padding (PADX=32, PADY=24) white border by:
 *  1. Creating a full-panel (e.g. 1280x480) RGBA8888 QNX Screen parent window "1283" filled with
 *     opaque black in window group "clvideogrp<pid>" and attaching mm-renderer output into that group.
 *  2. Inspecting LayerManager surface 1283's original buffer dimensions and automatically applying
 *     (32, 24) IVA-HD active-region source cropping whenever LayerManager binds directly to a padded
 *     1344x528 NV12 decoder surface.
 *  3. Compositing optional translucent OSD overlay surface (e.g. 1285 volume pill) on top of 1283.
 */
class MmrVideoSink {
public:
    MmrVideoSink();
    ~MmrVideoSink();

    bool init(uint32_t panel_width, uint32_t panel_height, uint32_t fps = 30);
    void shutdown();

    // Update actual H.264 stream dimensions (from 0x10008 or SPS) while keeping output full-panel!
    void set_stream_dimensions(uint32_t stream_w, uint32_t stream_h);
    void set_sps_size_callback(std::function<void(uint32_t, uint32_t)> cb) { on_sps_size_changed_ = cb; }

    // Optional LayerManager surface ID placed above surface 1283 in layer 0x80000000 (e.g. 1285 volume pill)
    void set_overlay_surface(uint32_t surface_id);
    uint32_t overlay_surface() const { return overlay_surface_; }

    uint32_t panel_width() const { return width_; }
    uint32_t panel_height() const { return height_; }
    uint32_t stream_width() const { return stream_width_; }
    uint32_t stream_height() const { return stream_height_; }

    // Lazily create QNX Screen window + clvideoctx + mdevpush pipeline when a phone session starts streaming
    bool ensure_mmr_connected();
    // Tear down decoder context & hide surface 1283 when phone disconnects (leaves CarPlay intact)
    void release_session();

    void set_visible(bool visible);
    bool is_visible() const { return visible_; }

    // Periodic 1s check while visible: verifies LayerManager surface 1283 geometry & eliminates IVA-HD padding
    void on_timer_tick();

    // Push complete Annex-B H.264 AccessUnit into TI IVA-HD via /dev/name/local/mdev
    bool submit_h264_frame(const AccessUnit& au);

    uint64_t submitted_frames() const { return submitted_frames_; }
    bool is_mmr_ready() const { return mmr_ready_; }

    // Standalone read-only diagnostic check for libmmrndclient.so + mmr_connect()
    static bool probe_mmr(std::string* out_report);

    // Full live self-test: attach mdevpush + mmr_play + name_open(/dev/name/local/mdev) + Sync + cleanup
    static bool probe_mdev(uint32_t width, uint32_t height, uint32_t fps, std::string* out_report);

    // Parse real cropped width x height out of an H.264 SPS NAL unit (starts with 0x67 / nal_type==7)
    static bool parse_h264_sps_dimensions(const uint8_t* nal, size_t nal_len, uint32_t* out_w, uint32_t* out_h);

private:
    bool cache_sps_pps_if_present(const uint8_t* data, size_t len, uint32_t* new_sps_w, uint32_t* new_sps_h);
    void apply_layer_visibility(bool visible);

    bool                 initialized_;
    bool                 mmr_ready_;
    bool                 mdev_handshake_done_;
    bool                 visible_;
    bool                 surface_verified_;
    bool                 frames_skipped_while_hidden_;
    bool                 wait_for_idr_;
    uint32_t             width_;
    uint32_t             height_;
    uint32_t             stream_width_;
    uint32_t             stream_height_;
    uint32_t             fps_;
    uint32_t             overlay_surface_;
    int                  src_crop_x_;
    int                  src_crop_y_;
    uint32_t             src_crop_w_;
    uint32_t             src_crop_h_;
    uint64_t             submitted_frames_;
    std::vector<uint8_t> cached_sps_pps_;
    std::function<void(uint32_t, uint32_t)> on_sps_size_changed_;

    struct Impl;
    Impl* impl_;
};

} // namespace media
} // namespace carlink
