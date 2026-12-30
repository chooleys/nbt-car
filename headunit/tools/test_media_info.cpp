// Host-side tests for carlife_media_info.hpp (no QNX headers required).
//
// Build: g++ -std=c++11 -Wall -Wextra -Iheadunit/include \
//            headunit/tools/test_media_info.cpp -o /tmp/test_media_info

#include "carlife_media_info.hpp"

#include <cstdio>
#include <string>
#include <vector>

using carlink::protocol::CarlifeMediaInfo;
using carlink::protocol::CarlifeMediaProgress;
using carlink::protocol::parse_carlife_media_info;
using carlink::protocol::parse_carlife_media_progress;

static int g_failures = 0;

static void check(bool ok, const char* what) {
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

static void put_varint(std::vector<uint8_t>& out, uint64_t v) {
    while (true) {
        if ((v & ~0x7fULL) == 0ULL) {
            out.push_back(static_cast<uint8_t>(v));
            return;
        }
        out.push_back(static_cast<uint8_t>((v & 0x7fULL) | 0x80ULL));
        v >>= 7;
    }
}

static void put_u32(std::vector<uint8_t>& out, uint32_t field, uint64_t v) {
    put_varint(out, (static_cast<uint64_t>(field) << 3) | 0ULL);
    put_varint(out, v);
}

static void put_bytes(std::vector<uint8_t>& out, uint32_t field, const std::string& s) {
    put_varint(out, (static_cast<uint64_t>(field) << 3) | 2ULL);
    put_varint(out, s.size());
    out.insert(out.end(), s.begin(), s.end());
}

static void put_raw_bytes(std::vector<uint8_t>& out, uint32_t field, const std::vector<uint8_t>& v) {
    put_varint(out, (static_cast<uint64_t>(field) << 3) | 2ULL);
    put_varint(out, v.size());
    out.insert(out.end(), v.begin(), v.end());
}

static void test_full_info() {
    std::vector<uint8_t> b;
    put_bytes(b, 2, "晴天");
    put_bytes(b, 3, "周杰伦");
    put_bytes(b, 4, "叶惠美");
    put_raw_bytes(b, 5, std::vector<uint8_t>(20000U, 0xab));
    put_u32(b, 6, 269);
    put_bytes(b, 8, "269123");
    CarlifeMediaInfo info;
    check(parse_carlife_media_info(b.data(), b.size(), &info), "full info parses");
    check(info.has_title && info.title == "晴天", "title UTF-8 preserved");
    check(info.has_artist && info.artist == "周杰伦", "artist UTF-8 preserved");
    check(info.has_album && info.album == "叶惠美", "album UTF-8 preserved");
    check(info.has_duration && info.duration_ms == 269123U, "field 8 milliseconds preferred");
    check(info.cover_bytes == 20000U, "cover bytes counted, not stored");
}

static void test_duration_fallback_and_partial_fields() {
    std::vector<uint8_t> b;
    put_bytes(b, 2, "Only Title");
    put_u32(b, 6, 42);
    CarlifeMediaInfo info;
    check(parse_carlife_media_info(b.data(), b.size(), &info), "partial info parses");
    check(info.has_title && info.title == "Only Title", "only title present");
    check(!info.has_artist && !info.has_album, "missing artist/album are absent");
    check(info.has_duration && info.duration_ms == 42000U, "field 6 seconds fallback");

    std::vector<uint8_t> bad_ms;
    put_bytes(bad_ms, 2, "X");
    put_u32(bad_ms, 6, 10);
    put_bytes(bad_ms, 8, "12x");
    CarlifeMediaInfo info2;
    check(parse_carlife_media_info(bad_ms.data(), bad_ms.size(), &info2), "invalid field 8 still parses");
    check(info2.has_duration && info2.duration_ms == 10000U, "invalid field 8 falls back to field 6");
}

static void test_empty_and_absent() {
    std::vector<uint8_t> empty_title;
    put_bytes(empty_title, 2, "");
    put_bytes(empty_title, 3, "Artist Only");
    CarlifeMediaInfo info;
    check(parse_carlife_media_info(empty_title.data(), empty_title.size(), &info), "empty title parses");
    check(info.has_title && info.title.empty(), "empty title presence is explicit");
    check(info.has_artist && info.artist == "Artist Only", "artist still present");
    check(!info.has_duration, "duration absent");

    std::vector<uint8_t> unknown;
    put_u32(unknown, 99, 7);
    CarlifeMediaInfo info2;
    check(!parse_carlife_media_info(unknown.data(), unknown.size(), &info2), "unknown-only is not media info");
}

static void test_wire_skip_and_malformed() {
    std::vector<uint8_t> b;
    put_u32(b, 9, 123);  // unknown varint
    put_varint(b, (10ULL << 3) | 1ULL);  // unknown fixed64
    b.insert(b.end(), 8, 0x11);
    put_varint(b, (11ULL << 3) | 5ULL);  // unknown fixed32
    b.insert(b.end(), 4, 0x22);
    put_bytes(b, 2, "AfterUnknown");
    CarlifeMediaInfo info;
    check(parse_carlife_media_info(b.data(), b.size(), &info), "unknown fields are skipped");
    check(info.has_title && info.title == "AfterUnknown", "known field after unknown fields");

    std::vector<uint8_t> truncated;
    put_varint(truncated, (2ULL << 3) | 2ULL);
    put_varint(truncated, 20);
    truncated.push_back('a');
    CarlifeMediaInfo info2;
    check(!parse_carlife_media_info(truncated.data(), truncated.size(), &info2), "truncated string rejected");

    CarlifeMediaInfo info3;
    check(!parse_carlife_media_info(nullptr, 0, &info3), "null pointer rejected");
    check(!parse_carlife_media_info(b.data(), b.size(), nullptr), "null output rejected");
}

static void test_text_cleaning() {
    std::vector<uint8_t> b;
    put_bytes(b, 2, std::string("A\nB\rC\tD") + std::string(300, 'x'));
    CarlifeMediaInfo info;
    check(parse_carlife_media_info(b.data(), b.size(), &info), "long/control text parses");
    check(info.title.find('\n') == std::string::npos && info.title.find('\r') == std::string::npos,
          "newlines removed");
    check(info.title.find('\t') == std::string::npos, "tabs removed");
    check(info.title.size() <= 192U, "text truncated to max bytes");
}

static void test_progress() {
    std::vector<uint8_t> b;
    put_u32(b, 1, 12345);
    put_u32(b, 2, 999);  // unknown/harmless extra field
    CarlifeMediaProgress p;
    check(parse_carlife_media_progress(b.data(), b.size(), &p), "progress parses");
    check(p.has_position && p.position_ms == 12345U, "progress position");

    std::vector<uint8_t> unknown;
    put_u32(unknown, 7, 1);
    CarlifeMediaProgress p2;
    check(!parse_carlife_media_progress(unknown.data(), unknown.size(), &p2), "unknown-only progress rejected");

    std::vector<uint8_t> huge;
    put_varint(huge, (1ULL << 3) | 0ULL);
    put_varint(huge, 0x100000001ULL);
    CarlifeMediaProgress p3;
    check(parse_carlife_media_progress(huge.data(), huge.size(), &p3), "huge progress parses");
    check(p3.position_ms == 0xffffffffU, "huge progress clamps");
}

int main() {
    test_full_info();
    test_duration_fallback_and_partial_fields();
    test_empty_and_absent();
    test_wire_skip_and_malformed();
    test_text_cleaning();
    test_progress();
    if (g_failures != 0) {
        std::printf("FAILED: %d check(s)\n", g_failures);
        return 1;
    }
    std::printf("PASS: media info parser tests\n");
    return 0;
}
