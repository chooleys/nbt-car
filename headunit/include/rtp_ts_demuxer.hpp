#pragma once

#include <cstddef>
#include <stdint.h>
#include <functional>
#include <vector>

namespace carlink {
namespace media {

static const size_t  kTsPacketSize      = 188;
static const uint8_t kTsSyncByte        = 0x47;
static const uint8_t kStreamTypeH264    = 0x1B; // ITU-T H.264 / AVC
static const uint8_t kStreamTypeAacAdts = 0x0F; // ISO/IEC 13818-7 AAC ADTS
static const uint8_t kStreamTypeWfdLpcm = 0x83; // Wi-Fi Display LPCM private stream

struct AccessUnit {
    std::vector<uint8_t> data;       // Complete Annex-B H.264 frame or AAC/LPCM audio frame
    uint64_t             pts_90khz;  // 90kHz MPEG-TS PTS
    bool                 is_keyframe;// True if IDR NALU (type 5) or SPS/PPS present
};

struct DemuxStats {
    uint64_t rtp_packets;
    uint64_t rtp_seq_drops;
    uint64_t ts_packets;
    uint64_t ts_sync_errors;
    uint64_t video_frames;
    uint64_t audio_frames;
    uint16_t pmt_pid;
    uint16_t video_pid;
    uint16_t audio_pid;
    uint8_t  audio_stream_type;
};

struct DemuxCallbacks {
    std::function<void(const AccessUnit&)> on_video_frame;
    std::function<void(const AccessUnit&, uint8_t stream_type)> on_audio_frame;
};

/**
 * Lightweight, zero-dependency RTP + MPEG-TS Demuxer tailored for ICCOA CarLink /
 * OPPO Car+ Wi-Fi Display (Miracast) streams on QNX 6.5.0 ARMv7.
 *
 * Handles:
 *  - Standard 12-byte RTP header (+ CSRC / Extension / Padding stripping)
 *  - 188-byte MPEG-TS packet alignment & PAT/PMT dynamic PID discovery
 *  - PES packet reassembly with 90kHz PTS extraction for H.264 (0x1B) and AAC/LPCM
 *  - Automatic keyframe (IDR / SPS / PPS) detection for clean decoder recovery after RVC
 */
class RtpTsDemuxer {
public:
    explicit RtpTsDemuxer(const DemuxCallbacks& cbs);

    // Feed one UDP RTP datagram (or TCP interleaved RTP payload)
    void feed_rtp_packet(const uint8_t* data, size_t len);

    // Feed raw MPEG-TS bytes directly (useful for testing or non-RTP transport)
    void feed_ts_bytes(const uint8_t* data, size_t len);

    void reset();
    const DemuxStats& stats() const { return stats_; }

private:
    void process_ts_packet(const uint8_t pkt[kTsPacketSize]);
    void parse_pat(const uint8_t* payload, size_t len, bool pusi);
    void parse_pmt(const uint8_t* payload, size_t len, bool pusi);
    void feed_pes_chunk(bool is_video, const uint8_t* payload, size_t len, bool pusi);
    void flush_pes(bool is_video);

    static bool extract_pts(const uint8_t* pes, size_t len, uint64_t* out_pts, size_t* out_hdr_len);
    static bool contains_h264_idr_or_sps(const uint8_t* data, size_t len);

    DemuxCallbacks       cbs_;
    DemuxStats           stats_;
    bool                 has_last_rtp_seq_;
    uint16_t             last_rtp_seq_;

    std::vector<uint8_t> ts_rem_;
    std::vector<uint8_t> video_pes_buf_;
    std::vector<uint8_t> audio_pes_buf_;
};

} // namespace media
} // namespace carlink
