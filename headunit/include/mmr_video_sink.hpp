#pragma once

#include "rtp_ts_demuxer.hpp"

#include <stdint.h>
#include <string>
#include <vector>

namespace carlink {
namespace media {

static const char* kDefaultAnnexbFifo = "/var/opt/carlink/annexb.fifo";

/**
 * Universal BMW NBT EVO (ID5/ID6) Hardware H.264 Video Sink via QNX mm-renderer
 * + mdevpush:/dev/name/local/mdev (TI OMAP5432 IVA-HD) + LayerManager surface "1283".
 *
 * Uses the exact car-verified BMW CarPlay / NBT-AAD hardware decoder path:
 *  - Preloads /opt/conn/lib/carplay/libstrm.so.1 (RTLD_GLOBAL) + libmmrndclient.so.1
 *  - Attaches output screen:/any?winid=1283&nodstviewport=0&dstx=0&dsty=0&dstw=W&dsth=H
 *  - Attaches input  mdevpush:/dev/name/local/mdev?fourcc=H264&queue_capacity=60&...
 *  - Opens /dev/name/local/mdev via QNX name_open() and pushes Annex-B H.264 frames via
 *    MsgSendvs_r (Message 5 Sync, Message 2 Format, Message 4 SPS/PPS, Message 3 Data+PTS)
 *  - Controls visibility cleanly via /opt/sys/bin/LayerManagerControl on isolated surface 1283
 *    (1280 = factory CarPlay, 1282 = NBT-AAD, 1283 = NBT-CarLink)
 */
class MmrVideoSink {
public:
    MmrVideoSink();
    ~MmrVideoSink();

    bool init(uint32_t width, uint32_t height, uint32_t fps = 30);
    void shutdown();

    // Lazily create clvideoctx + mdevpush pipeline when a phone session starts streaming
    bool ensure_mmr_connected();
    // Tear down decoder context & hide surface 1283 when phone disconnects (leaves CarPlay intact)
    void release_session();

    void set_visible(bool visible);
    bool is_visible() const { return visible_; }

    // Push complete Annex-B H.264 AccessUnit into TI IVA-HD via /dev/name/local/mdev
    bool submit_h264_frame(const AccessUnit& au);

    uint64_t submitted_frames() const { return submitted_frames_; }
    bool is_mmr_ready() const { return mmr_ready_; }

    // Standalone read-only diagnostic check for libmmrndclient.so + mmr_connect()
    static bool probe_mmr(std::string* out_report);

    // Full live self-test: attach mdevpush + mmr_play + name_open(/dev/name/local/mdev) + Sync + cleanup
    static bool probe_mdev(uint32_t width, uint32_t height, uint32_t fps, std::string* out_report);

private:
    void cache_sps_pps_if_present(const uint8_t* data, size_t len);
    void apply_layer_visibility(bool visible);

    bool                 initialized_;
    bool                 mmr_ready_;
    bool                 mdev_handshake_done_;
    bool                 visible_;
    bool                 wait_for_idr_;
    uint32_t             width_;
    uint32_t             height_;
    uint32_t             fps_;
    uint64_t             submitted_frames_;
    std::vector<uint8_t> cached_sps_pps_;

    struct Impl;
    Impl* impl_;
};

} // namespace media
} // namespace carlink
