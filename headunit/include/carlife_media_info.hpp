#pragma once

// CarLife media metadata messages (0x10035/65589 and 0x10036/65590).
//
// These messages are protobuf-encoded on the CMD channel and are optional: some
// phones never send them (for example CarWith on its PCM route). The parser is
// header-only and free of QNX dependencies so it can be unit-tested on a host.
//
// 65589 (CarlifeMediaInfo):
//   field 2  title (UTF-8)
//   field 3  artist (UTF-8)
//   field 4  album (UTF-8)
//   field 5  cover art bytes (often 6-29 KB; intentionally not copied/logged)
//   field 6  duration in seconds (varint)
//   field 8  duration in milliseconds (ASCII string; preferred when valid)
// 65590 (CarlifeMediaProgress):
//   field 1  playback position in milliseconds (varint)

#include <stddef.h>
#include <stdint.h>

#include <string>

namespace carlink {
namespace protocol {

enum CarlifeMediaPlayState {
    CARLIFE_MEDIA_STOPPED = 0,
    CARLIFE_MEDIA_PLAYING = 1,
    CARLIFE_MEDIA_PAUSED  = 2
};

struct CarlifeMediaInfo {
    bool        has_title;
    bool        has_artist;
    bool        has_album;
    bool        has_duration;
    std::string title;
    std::string artist;
    std::string album;
    uint32_t    duration_ms;
    uint32_t    cover_bytes;

    CarlifeMediaInfo()
        : has_title(false),
          has_artist(false),
          has_album(false),
          has_duration(false),
          duration_ms(0),
          cover_bytes(0) {}
};

struct CarlifeMediaProgress {
    bool     has_position;
    uint32_t position_ms;

    CarlifeMediaProgress() : has_position(false), position_ms(0) {}
};

namespace mediainfo_detail {

static const size_t kMaxTextBytes = 192U;

inline bool read_varint(const uint8_t* b, size_t len, size_t& pos, uint64_t& val) {
    val = 0;
    unsigned shift = 0;
    while (pos < len && shift < 64U) {
        const uint8_t x = b[pos++];
        val |= static_cast<uint64_t>(x & 0x7fU) << shift;
        if ((x & 0x80U) == 0U) return true;
        shift += 7U;
    }
    return false;
}

inline bool utf8_sequence_length(uint8_t c, size_t& n) {
    if (c < 0x80U) { n = 1; return true; }
    if (c >= 0xc2U && c <= 0xdfU) { n = 2; return true; }
    if (c >= 0xe0U && c <= 0xefU) { n = 3; return true; }
    if (c >= 0xf0U && c <= 0xf4U) { n = 4; return true; }
    n = 0;
    return false;
}

inline bool valid_utf8_sequence(const uint8_t* p, size_t n) {
    if (n == 1) return p[0] < 0x80U;
    for (size_t i = 1; i < n; ++i) {
        if ((p[i] & 0xc0U) != 0x80U) return false;
    }
    if (n == 3) {
        if (p[0] == 0xe0U && p[1] < 0xa0U) return false;
        if (p[0] == 0xedU && p[1] >= 0xa0U) return false;
    } else if (n == 4) {
        if (p[0] == 0xf0U && p[1] < 0x90U) return false;
        if (p[0] == 0xf4U && p[1] >= 0x90U) return false;
    }
    return true;
}

inline std::string clean_text(const uint8_t* p, size_t n) {
    std::string out;
    if (!p || n == 0U) return out;
    out.reserve(n < kMaxTextBytes ? n : kMaxTextBytes);
    size_t i = 0;
    while (i < n) {
        const uint8_t c = p[i];
        size_t seq = 0;
        if (c >= 0x20U && c != 0x7fU &&
            utf8_sequence_length(c, seq) && i + seq <= n && valid_utf8_sequence(p + i, seq)) {
            if (out.size() + seq > kMaxTextBytes) break;
            out.append(reinterpret_cast<const char*>(p + i), seq);
            i += seq;
            continue;
        }
        if (out.size() + 1U > kMaxTextBytes) break;
        // Keep the RAM state file line-oriented and printable.
        if (c < 0x20U || c == 0x7fU) {
            out.push_back(' ');
        } else if (c < 0x80U) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('?');
        }
        ++i;
    }
    while (!out.empty() && out[out.size() - 1U] == ' ') out.erase(out.size() - 1U);
    return out;
}

inline bool parse_ascii_u32(const uint8_t* p, size_t n, uint32_t& out) {
    if (!p || n == 0U || n > 10U) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i) {
        if (p[i] < '0' || p[i] > '9') return false;
        v = v * 10ULL + static_cast<uint64_t>(p[i] - '0');
        if (v > 0xffffffffULL) return false;
    }
    out = static_cast<uint32_t>(v);
    return true;
}

inline bool parse_media_info(const uint8_t* data, size_t len, CarlifeMediaInfo* out) {
    if (!data || !out) return false;
    bool known = false;
    bool has_sec = false;
    bool has_ms = false;
    uint64_t sec = 0;
    uint32_t ms = 0;
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!read_varint(data, len, pos, tag)) break;
        const uint32_t field = static_cast<uint32_t>(tag >> 3);
        const uint32_t wire = static_cast<uint32_t>(tag & 7U);
        if (wire == 0U) {
            uint64_t val = 0;
            if (!read_varint(data, len, pos, val)) break;
            if (field == 6U) {
                has_sec = true;
                sec = val;
                known = true;
            }
        } else if (wire == 2U) {
            uint64_t slen = 0;
            if (!read_varint(data, len, pos, slen) || slen > len - pos) break;
            const size_t n = static_cast<size_t>(slen);
            const uint8_t* p = data + pos;
            if (field == 2U) {
                out->has_title = true;
                out->title = clean_text(p, n);
                known = true;
            } else if (field == 3U) {
                out->has_artist = true;
                out->artist = clean_text(p, n);
                known = true;
            } else if (field == 4U) {
                out->has_album = true;
                out->album = clean_text(p, n);
                known = true;
            } else if (field == 5U) {
                out->cover_bytes = n > 0xffffffffU ? 0xffffffffU : static_cast<uint32_t>(n);
                known = true;
            } else if (field == 8U) {
                uint32_t parsed = 0;
                if (parse_ascii_u32(p, n, parsed)) {
                    has_ms = true;
                    ms = parsed;
                    known = true;
                } else {
                    // Field 8 is optional; a malformed value falls back to field 6.
                    known = true;
                }
            }
            pos += n;
        } else if (wire == 1U) {
            if (len - pos < 8U) break;
            pos += 8U;
        } else if (wire == 5U) {
            if (len - pos < 4U) break;
            pos += 4U;
        } else {
            break;
        }
    }
    if (!known) return false;
    if (has_ms) {
        out->has_duration = true;
        out->duration_ms = ms;
    } else if (has_sec) {
        out->has_duration = true;
        const uint64_t v = sec > 4294967ULL ? 0xffffffffULL : sec * 1000ULL;
        out->duration_ms = static_cast<uint32_t>(v > 0xffffffffULL ? 0xffffffffULL : v);
    }
    return true;
}

inline bool parse_media_progress(const uint8_t* data, size_t len, CarlifeMediaProgress* out) {
    if (!data || !out) return false;
    bool known = false;
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!read_varint(data, len, pos, tag)) break;
        const uint32_t field = static_cast<uint32_t>(tag >> 3);
        const uint32_t wire = static_cast<uint32_t>(tag & 7U);
        if (wire == 0U) {
            uint64_t val = 0;
            if (!read_varint(data, len, pos, val)) break;
            if (field == 1U) {
                out->has_position = true;
                out->position_ms = val > 0xffffffffULL ? 0xffffffffU : static_cast<uint32_t>(val);
                known = true;
            }
        } else if (wire == 2U) {
            uint64_t slen = 0;
            if (!read_varint(data, len, pos, slen) || slen > len - pos) break;
            pos += static_cast<size_t>(slen);
        } else if (wire == 1U) {
            if (len - pos < 8U) break;
            pos += 8U;
        } else if (wire == 5U) {
            if (len - pos < 4U) break;
            pos += 4U;
        } else {
            break;
        }
    }
    return known;
}

}  // namespace mediainfo_detail

inline bool parse_carlife_media_info(const uint8_t* data, size_t len, CarlifeMediaInfo* out) {
    return mediainfo_detail::parse_media_info(data, len, out);
}

inline bool parse_carlife_media_progress(const uint8_t* data, size_t len, CarlifeMediaProgress* out) {
    return mediainfo_detail::parse_media_progress(data, len, out);
}

}  // namespace protocol
}  // namespace carlink
