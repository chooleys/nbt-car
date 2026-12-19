#pragma once

#include "rtp_ts_demuxer.hpp"

#include <stdint.h>
#include <string>
#include <vector>

namespace carlink {
namespace media {

static const char* kDefaultAnnexbFifo = "/var/opt/carlink/annexb.fifo";

/**
 * Universal BMW NBT EVO (ID5/ID6) Hardware H.264 Video Sink via QNX mm-renderer + annexb.fifo.
 *
 * Directly follows the battle-tested NBT-AAD architecture:
 *  - Creates an isolated named FIFO (/var/opt/carlink/annexb.fifo, separate from NBT-AAD's /var/opt/aa)
 *  - Connects to the stock QNX mm-renderer service (mmr_connect) with retry-on-boot support
 *  - Attaches a QNX Screen video output window and feeds raw Annex-B H.264 NALUs into the FIFO
 *  - Hardware-accelerated on TI OMAP5432 IVA-HD across all ID5/ID6 firmwares with near-zero CPU load
 *  - Caches latest SPS/PPS NALUs so resuming after RVC/PDC preemption recovers immediately
 */
class MmrVideoSink {
public:
    MmrVideoSink();
    ~MmrVideoSink();

    bool init(uint32_t width, uint32_t height, const char* fifo_path = kDefaultAnnexbFifo);
    void shutdown();

    // Non-blocking reconnect attempt if mm-renderer was still booting during startup/appreset
    bool ensure_mmr_connected();

    void set_visible(bool visible);
    bool is_visible() const { return visible_; }

    // Write complete Annex-B H.264 AccessUnit into annexb.fifo
    bool submit_h264_frame(const AccessUnit& au);

    uint64_t submitted_frames() const { return submitted_frames_; }
    bool is_mmr_ready() const { return mmr_ready_; }

    // Standalone read-only diagnostic check for libmmrndclient.so + /pps/services/multimedia/renderer
    static bool probe_mmr(std::string* out_report);

private:
    void cache_sps_pps_if_present(const uint8_t* data, size_t len);
    bool write_fifo_bytes(const uint8_t* data, size_t len);

    bool                 initialized_;
    bool                 mmr_ready_;
    bool                 visible_;
    bool                 wait_for_idr_;
    uint32_t             width_;
    uint32_t             height_;
    uint64_t             submitted_frames_;
    std::string          fifo_path_;
    int                  fifo_fd_;
    std::vector<uint8_t> cached_sps_pps_;

    struct Impl;
    Impl* impl_;
};

} // namespace media
} // namespace carlink
