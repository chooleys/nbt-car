#include "rtp_ts_demuxer.hpp"

#include <cstdio>
#include <cstring>

namespace carlink {
namespace media {

RtpTsDemuxer::RtpTsDemuxer(const DemuxCallbacks& cbs)
    : cbs_(cbs), has_last_rtp_seq_(false), last_rtp_seq_(0) {
    reset();
}

void RtpTsDemuxer::reset() {
    std::memset(&stats_, 0, sizeof(stats_));
    stats_.pmt_pid   = 0xFFFF;
    stats_.video_pid = 0xFFFF;
    stats_.audio_pid = 0xFFFF;
    has_last_rtp_seq_ = false;
    last_rtp_seq_     = 0;
    ts_rem_.clear();
    video_pes_buf_.clear();
    audio_pes_buf_.clear();
}

void RtpTsDemuxer::feed_rtp_packet(const uint8_t* data, size_t len) {
    if (!data || len < 12) return;

    uint8_t version = (data[0] >> 6) & 0x03U;
    if (version != 2) return;

    bool padding   = (data[0] & 0x20U) != 0;
    bool extension = (data[0] & 0x10U) != 0;
    uint8_t csrc_n = data[0] & 0x0FU;

    uint16_t seq = static_cast<uint16_t>((static_cast<uint16_t>(data[2]) << 8) | data[3]);
    if (has_last_rtp_seq_) {
        uint16_t expected = static_cast<uint16_t>(last_rtp_seq_ + 1);
        if (seq != expected) {
            stats_.rtp_seq_drops += static_cast<uint16_t>(seq - expected);
        }
    }
    has_last_rtp_seq_ = true;
    last_rtp_seq_ = seq;
    stats_.rtp_packets++;

    size_t offset = 12 + static_cast<size_t>(csrc_n) * 4;
    if (offset > len) return;

    if (extension) {
        if (offset + 4 > len) return;
        uint16_t ext_words = static_cast<uint16_t>((static_cast<uint16_t>(data[offset + 2]) << 8) |
                                                   data[offset + 3]);
        offset += 4 + static_cast<size_t>(ext_words) * 4;
        if (offset > len) return;
    }

    size_t payload_end = len;
    if (padding) {
        uint8_t pad_len = data[len - 1];
        if (pad_len > payload_end - offset) return;
        payload_end -= pad_len;
    }

    if (payload_end > offset) {
        feed_ts_bytes(data + offset, payload_end - offset);
    }
}

void RtpTsDemuxer::feed_ts_bytes(const uint8_t* data, size_t len) {
    if (!data || len == 0) return;

    // Fast path when no leftover bytes and input is aligned to 188-byte TS packets
    if (ts_rem_.empty() && (len % kTsPacketSize == 0) && data[0] == kTsSyncByte) {
        for (size_t off = 0; off < len; off += kTsPacketSize) {
            if (data[off] == kTsSyncByte) {
                process_ts_packet(data + off);
            } else {
                stats_.ts_sync_errors++;
            }
        }
        return;
    }

    ts_rem_.insert(ts_rem_.end(), data, data + len);
    while (ts_rem_.size() >= kTsPacketSize) {
        if (ts_rem_[0] != kTsSyncByte) {
            stats_.ts_sync_errors++;
            ts_rem_.erase(ts_rem_.begin());
            continue;
        }
        process_ts_packet(ts_rem_.data());
        ts_rem_.erase(ts_rem_.begin(), ts_rem_.begin() + kTsPacketSize);
    }
}

void RtpTsDemuxer::process_ts_packet(const uint8_t pkt[kTsPacketSize]) {
    stats_.ts_packets++;

    bool tei  = (pkt[1] & 0x80U) != 0;
    if (tei) return; // Transport error indicator set

    bool pusi = (pkt[1] & 0x40U) != 0;
    uint16_t pid = static_cast<uint16_t>(((pkt[1] & 0x1FU) << 8) | pkt[2]);
    uint8_t afc  = (pkt[3] >> 4) & 0x03U;

    if ((afc & 0x01U) == 0) return; // No payload

    size_t pos = 4;
    if (afc & 0x02U) {
        // Adaptation field present
        uint8_t af_len = pkt[4];
        pos += 1 + static_cast<size_t>(af_len);
        if (pos >= kTsPacketSize) return;
    }

    const uint8_t* payload = pkt + pos;
    size_t payload_len = kTsPacketSize - pos;

    if (pid == 0x0000) {
        parse_pat(payload, payload_len, pusi);
    } else if (pid == stats_.pmt_pid) {
        parse_pmt(payload, payload_len, pusi);
    } else if (pid == stats_.video_pid) {
        feed_pes_chunk(true, payload, payload_len, pusi);
    } else if (pid == stats_.audio_pid) {
        feed_pes_chunk(false, payload, payload_len, pusi);
    }
}

void RtpTsDemuxer::parse_pat(const uint8_t* payload, size_t len, bool pusi) {
    size_t pos = 0;
    if (pusi) {
        if (len < 1) return;
        pos += 1 + payload[0]; // Pointer field
    }
    if (pos + 8 > len || payload[pos] != 0x00) return; // Table ID 0x00 = PAT

    uint16_t section_len = static_cast<uint16_t>(((payload[pos + 1] & 0x0FU) << 8) | payload[pos + 2]);
    size_t sec_end = pos + 3 + section_len;
    if (sec_end > len || section_len < 9) return;

    size_t entries_start = pos + 8;
    size_t entries_end   = sec_end - 4; // Exclude 4-byte CRC32
    for (size_t p = entries_start; p + 4 <= entries_end; p += 4) {
        uint16_t prog_num = static_cast<uint16_t>((payload[p] << 8) | payload[p + 1]);
        uint16_t pid      = static_cast<uint16_t>(((payload[p + 2] & 0x1FU) << 8) | payload[p + 3]);
        if (prog_num != 0) {
            if (stats_.pmt_pid != pid) {
                stats_.pmt_pid = pid;
                std::printf("[DEMUX] PAT discovered PMT PID=0x%04x\n", pid);
            }
            break;
        }
    }
}

void RtpTsDemuxer::parse_pmt(const uint8_t* payload, size_t len, bool pusi) {
    size_t pos = 0;
    if (pusi) {
        if (len < 1) return;
        pos += 1 + payload[0];
    }
    if (pos + 12 > len || payload[pos] != 0x02) return; // Table ID 0x02 = PMT

    uint16_t section_len   = static_cast<uint16_t>(((payload[pos + 1] & 0x0FU) << 8) | payload[pos + 2]);
    uint16_t prog_info_len = static_cast<uint16_t>(((payload[pos + 10] & 0x0FU) << 8) | payload[pos + 11]);
    size_t sec_end = pos + 3 + section_len;
    if (sec_end > len || section_len < 13) return;

    size_t p = pos + 12 + prog_info_len;
    size_t entries_end = sec_end - 4;

    while (p + 5 <= entries_end) {
        uint8_t  stream_type = payload[p];
        uint16_t elem_pid    = static_cast<uint16_t>(((payload[p + 1] & 0x1FU) << 8) | payload[p + 2]);
        uint16_t es_info_len = static_cast<uint16_t>(((payload[p + 3] & 0x0FU) << 8) | payload[p + 4]);
        p += 5 + es_info_len;

        if (stream_type == kStreamTypeH264 && stats_.video_pid != elem_pid) {
            stats_.video_pid = elem_pid;
            std::printf("[DEMUX] PMT discovered H.264 Video PID=0x%04x\n", elem_pid);
        } else if ((stream_type == kStreamTypeAacAdts || stream_type == kStreamTypeWfdLpcm) &&
                   stats_.audio_pid != elem_pid) {
            stats_.audio_pid = elem_pid;
            stats_.audio_stream_type = stream_type;
            std::printf("[DEMUX] PMT discovered Audio PID=0x%04x (type=0x%02x)\n",
                        elem_pid, stream_type);
        }
    }
}

void RtpTsDemuxer::feed_pes_chunk(bool is_video, const uint8_t* payload, size_t len, bool pusi) {
    std::vector<uint8_t>& buf = is_video ? video_pes_buf_ : audio_pes_buf_;
    if (pusi && !buf.empty()) {
        flush_pes(is_video);
    }
    // Guard against runaway memory on corrupt streams (max 2MB single PES)
    if (buf.size() + len > 2 * 1024 * 1024) {
        buf.clear();
        return;
    }
    buf.insert(buf.end(), payload, payload + len);
}

bool RtpTsDemuxer::extract_pts(const uint8_t* pes, size_t len, uint64_t* out_pts, size_t* out_hdr_len) {
    if (len < 9) return false;
    if (pes[0] != 0x00 || pes[1] != 0x00 || pes[2] != 0x01) return false;

    uint8_t flags       = pes[7];
    uint8_t pes_hdr_len = pes[8];
    size_t  total_hdr   = 9 + static_cast<size_t>(pes_hdr_len);
    if (total_hdr > len) return false;

    *out_hdr_len = total_hdr;
    *out_pts     = 0;

    if ((flags & 0x80U) && pes_hdr_len >= 5) {
        const uint8_t* p = pes + 9;
        uint64_t pts = (static_cast<uint64_t>(p[0] & 0x0EU) << 29) |
                       (static_cast<uint64_t>(p[1]) << 22) |
                       (static_cast<uint64_t>(p[2] & 0xFEU) << 14) |
                       (static_cast<uint64_t>(p[3]) << 7) |
                       (static_cast<uint64_t>(p[4] >> 1));
        *out_pts = pts;
    }
    return true;
}

bool RtpTsDemuxer::contains_h264_idr_or_sps(const uint8_t* data, size_t len) {
    for (size_t i = 0; i + 4 < len; ++i) {
        if (data[i] == 0x00 && data[i + 1] == 0x00) {
            size_t nal_off = 0;
            if (data[i + 2] == 0x01) {
                nal_off = i + 3;
            } else if (data[i + 2] == 0x00 && i + 4 < len && data[i + 3] == 0x01) {
                nal_off = i + 4;
            }
            if (nal_off > 0 && nal_off < len) {
                uint8_t nal_type = data[nal_off] & 0x1FU;
                if (nal_type == 5 || nal_type == 7) { // 5=IDR, 7=SPS
                    return true;
                }
            }
        }
    }
    return false;
}

void RtpTsDemuxer::flush_pes(bool is_video) {
    std::vector<uint8_t>& buf = is_video ? video_pes_buf_ : audio_pes_buf_;
    if (buf.empty()) return;

    uint64_t pts = 0;
    size_t hdr_len = 0;
    if (extract_pts(buf.data(), buf.size(), &pts, &hdr_len) && hdr_len < buf.size()) {
        AccessUnit au;
        au.pts_90khz = pts;
        au.data.assign(buf.begin() + hdr_len, buf.end());
        if (is_video) {
            au.is_keyframe = contains_h264_idr_or_sps(au.data.data(), au.data.size());
            stats_.video_frames++;
            if (cbs_.on_video_frame) cbs_.on_video_frame(au);
        } else {
            au.is_keyframe = true;
            stats_.audio_frames++;
            if (cbs_.on_audio_frame) cbs_.on_audio_frame(au, stats_.audio_stream_type);
        }
    }
    buf.clear();
}

} // namespace media
} // namespace carlink
