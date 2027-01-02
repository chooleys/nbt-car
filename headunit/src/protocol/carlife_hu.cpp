#include "carlife_hu.hpp"

#include <arpa/inet.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#ifdef __QNX_NBT_EVO__
#include <sys/sockio.h>
#endif
#include <unistd.h>

#ifdef CARLINK_USE_MBEDTLS
#include <mbedtls/aes.h>
#include <mbedtls/base64.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#endif

namespace carlink {
namespace protocol {

namespace {

// CarLife+ CMD message IDs (verified against OPPO ColorOS com.oplus.ocar / CarOne)
static const uint32_t kMsgHello            = 0x18001U;
static const uint32_t kMsgReceiverInfo     = 0x18003U;
static const uint32_t kMsgVideoEncoderInit = 0x18007U;
static const uint32_t kMsgVideoAck         = 0x18009U;
static const uint32_t kMsgCarVelocity      = 0x1800fU; // 98319: CarlifeCarSpeed (CL_CH_DATA)
static const uint32_t kMsgCarGps           = 0x18010U; // 98320: CarlifeCarGps (CL_CH_DATA)
static const uint32_t kMsgChannelInfo      = 0x18027U;
static const uint32_t kMsgModuleControl    = 0x18028U;
static const uint32_t kMsgCarGear          = 0x18029U; // 98345: CarlifeGearInfo (CL_CH_DATA)
static const uint32_t kMsgCarDataSubDone   = 0x18032U; // 98354: MSG_CMD_CAR_DATA_SUBSCRIBE_DONE
static const uint32_t kMsgDataSubscribe    = 0x18043U; // CarlifeSubscribeMobileCarLifeInfoList (HUD Nav + Media)
static const uint32_t kMsgDataSubStart     = 0x18045U; // Start pushing subscribed HUD Nav + Media updates
static const uint32_t kMsgDataSubStop      = 0x18046U;
static const uint32_t kMsgMdInfoAck        = 0x18048U;
static const uint32_t kMsgProofResult      = 0x1804aU;
static const uint32_t kMsgCapability       = 0x18052U;
static const uint32_t kMsgRsaKey           = 0x1806bU;
static const uint32_t kMsgSeedAck          = 0x1806dU;
static const uint32_t kMsgThemeChange      = 0x18078U; // 98424: CarlifeThemeChange {1: themeModes (0=Day, 1=Night)}

static const uint32_t kRxVersion           = 0x10002U;
static const uint32_t kRxMdInfo            = 0x10004U;
static const uint32_t kRxVideoInitDone     = 0x10008U;
static const uint32_t kRxMdModuleStatus    = 0x10026U;
static const uint32_t kRxNaviNextTurn      = 0x10030U; // 65584: Official MSG_CMD_NAVI_NEXT_TURN_INFO (HUD TBT!)
static const uint32_t kRxCarDataSub        = 0x10031U; // 65585: MSG_CMD_CAR_DATA_SUBSCRIBE (phone asks HU sensors)
static const uint32_t kRxCarDataSubStart   = 0x10033U; // 65587: MSG_CMD_CAR_DATA_SUBSCRIBE_START
static const uint32_t kRxCarDataSubStop    = 0x10034U; // 65588: MSG_CMD_CAR_DATA_SUBSCRIBE_STOP
static const uint32_t kRxNaviInfo          = 0x1003bU; // 65595: MSG_CMD_NAVI_INFO
static const uint32_t kRxDataSubDone       = 0x10044U; // 65604: MSG_CMD_CARLIFE_DATA_SUBSCRIBE_DONE
static const uint32_t kRxNaviAssistant     = 0x10047U; // 65607: MSG_CMD_NAVI_ASSITANTGUIDE_INFO
static const uint32_t kRxProof             = 0x10049U;
static const uint32_t kRxEligibility       = 0x1004bU;
static const uint32_t kRxFeatureConfigReq  = 0x10051U; // 65617: MSG_CMD_MD_FEATURE_CONFIG_REQUEST
static const uint32_t kRxRsaRequest        = 0x1006aU;
static const uint32_t kRxEncryptedSeed     = 0x1006cU;
static const uint32_t kRxMdEncryptReady    = 0x1006eU;

static const uint32_t kMsgVideoChunk       = 0x20001U;
static const uint32_t kMsgVideoHeartbeat   = 0x20002U; // Official CarLife VIDEO heartbeat (forces TCP ACK check!)
static const uint32_t kMsgMediaInit        = 0x30001U;
static const uint32_t kMsgMediaStop        = 0x30002U;
static const uint32_t kMsgMediaPause       = 0x30003U;
static const uint32_t kMsgMediaResume      = 0x30004U;
static const uint32_t kMsgMediaPcm         = 0x30006U;
static const uint32_t kMsgTtsInit          = 0x40001U;
static const uint32_t kMsgTtsStop          = 0x40002U;
static const uint32_t kMsgTtsPcm           = 0x40003U;
static const uint32_t kMsgVrAudioInit      = 0x50001U;
static const uint32_t kMsgVrAudioData      = 0x50002U;
static const uint32_t kMsgVrAudioStop      = 0x50003U;
static const uint32_t kMsgVrAudioInterrupt = 0x50004U;
static const uint32_t kMsgVrMicData        = 0x58001U;
static const uint32_t kMsgTouchAction      = 0x68001U;
static const uint32_t kMsgTouchDown        = 0x68002U;
static const uint32_t kMsgTouchUp          = 0x68003U;
static const uint32_t kMsgTouchMove        = 0x68004U;
static const uint32_t kMsgHardKey          = 0x68008U;

static const uint32_t kRxNaviStartLegacy   = 0x1001eU;
static const uint32_t kRxNaviStopLegacy    = 0x1001fU;
static const uint32_t kRxNaviTurnLegacy    = 0x10020U;
static const uint32_t kRxMicRecordEnd      = 0x10023U;
static const uint32_t kRxMicRecordRecog    = 0x10024U;

static const size_t kMaxSmallBody = 0x7fffU;
static const size_t kMaxMediaBody = 0x200000U; // 2 MB

bool is_eight_byte_channel(int ch) {
    return (ch == CL_CH_CMD || ch == CL_CH_TOUCH || ch == CL_CH_DATA);
}

const char* ch_name(int ch) {
    static const char* kNames[CL_CH_COUNT] = {"CMD", "VIDEO", "MEDIA", "TTS", "VR", "TOUCH", "DATA"};
    return (ch >= 0 && ch < CL_CH_COUNT) ? kNames[ch] : "?";
}

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

void write_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xffU);
    p[1] = static_cast<uint8_t>(v & 0xffU);
}

void write_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xffU);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xffU);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xffU);
    p[3] = static_cast<uint8_t>(v & 0xffU);
}

// Minimal Protobuf wire writer
void pb_varint(std::vector<uint8_t>& out, uint64_t v) {
    while (true) {
        if ((v & ~0x7fULL) == 0ULL) {
            out.push_back(static_cast<uint8_t>(v));
            return;
        }
        out.push_back(static_cast<uint8_t>((v & 0x7fULL) | 0x80ULL));
        v >>= 7;
    }
}

void pb_u32(std::vector<uint8_t>& out, uint32_t field, uint64_t val) {
    pb_varint(out, (static_cast<uint64_t>(field) << 3) | 0ULL);
    pb_varint(out, val);
}

void pb_i32(std::vector<uint8_t>& out, uint32_t field, int32_t val) {
    pb_varint(out, (static_cast<uint64_t>(field) << 3) | 0ULL);
    pb_varint(out, static_cast<uint64_t>(static_cast<int64_t>(val)));
}

void pb_bytes(std::vector<uint8_t>& out, uint32_t field, const void* data, size_t len) {
    pb_varint(out, (static_cast<uint64_t>(field) << 3) | 2ULL);
    pb_varint(out, static_cast<uint64_t>(len));
    if (len > 0 && data) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        out.insert(out.end(), p, p + len);
    }
}

void pb_str(std::vector<uint8_t>& out, uint32_t field, const std::string& s) {
    pb_bytes(out, field, s.data(), s.size());
}

bool pb_read_varint(const uint8_t* b, size_t len, size_t& pos, uint64_t& val) {
    val = 0;
    unsigned shift = 0;
    while (pos < len && shift < 64) {
        uint8_t x = b[pos++];
        val |= static_cast<uint64_t>(x & 0x7fU) << shift;
        if ((x & 0x80U) == 0) return true;
        shift += 7;
    }
    return false;
}

bool pb_extract_field1_bytes(const uint8_t* b, size_t len, std::vector<uint8_t>& out) {
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!pb_read_varint(b, len, pos, tag)) return false;
        uint32_t field = static_cast<uint32_t>(tag >> 3);
        uint32_t wire  = static_cast<uint32_t>(tag & 7ULL);
        if (wire == 0) {
            uint64_t dummy = 0;
            if (!pb_read_varint(b, len, pos, dummy)) return false;
        } else if (wire == 2) {
            uint64_t flen = 0;
            if (!pb_read_varint(b, len, pos, flen) || pos + flen > len) return false;
            if (field == 1) {
                out.assign(b + pos, b + pos + static_cast<size_t>(flen));
                return true;
            }
            pos += static_cast<size_t>(flen);
        } else if (wire == 5) {
            if (pos + 4 > len) return false;
            pos += 4;
        } else if (wire == 1) {
            if (pos + 8 > len) return false;
            pos += 8;
        } else {
            return false;
        }
    }
    return false;
}

// Parse CarLife Audio Init protobuf {1: sample_rate, 2: channels, 3: bits}
bool parse_audio_config_pb(const uint8_t* b, size_t len, uint32_t* out_rate, uint32_t* out_ch, uint32_t* out_bits) {
    if (!b || len == 0 || len > 64) return false;
    uint32_t rate = 0, ch = 0, bits = 0;
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!pb_read_varint(b, len, pos, tag)) return false;
        uint32_t field = static_cast<uint32_t>(tag >> 3);
        uint32_t wire  = static_cast<uint32_t>(tag & 7ULL);
        if (wire == 0) {
            uint64_t v = 0;
            if (!pb_read_varint(b, len, pos, v)) return false;
            if (field == 1) rate = static_cast<uint32_t>(v);
            else if (field == 2) ch = static_cast<uint32_t>(v);
            else if (field == 3) bits = static_cast<uint32_t>(v);
        } else if (wire == 2) {
            uint64_t flen = 0;
            if (!pb_read_varint(b, len, pos, flen) || pos + flen > len) return false;
            pos += static_cast<size_t>(flen);
        } else if (wire == 5) {
            if (pos + 4 > len) return false;
            pos += 4;
        } else if (wire == 1) {
            if (pos + 8 > len) return false;
            pos += 8;
        } else {
            return false;
        }
    }
    if (rate < 8000 || rate > 96000) return false;
    if (ch == 0 || ch > 2) ch = 2;
    if (bits == 0) bits = 16;
    if (out_rate) *out_rate = rate;
    if (out_ch)   *out_ch   = ch;
    if (out_bits) *out_bits = bits;
    return true;
}

void analyze_pcm_s16le(const uint8_t* data, size_t len, double* out_rms, bool* out_noise_like) {
    if (out_rms) *out_rms = 0.0;
    if (out_noise_like) *out_noise_like = false;
    if (!data || len < 8) return;
    size_t n = len / 2;
    if (n > 2048) n = 2048;
    double sum_sq   = 0.0;
    double sum_diff = 0.0;
    int16_t prev    = 0;
    for (size_t i = 0; i < n; ++i) {
        int16_t s = static_cast<int16_t>(static_cast<uint16_t>(data[i * 2]) |
                                         (static_cast<uint16_t>(data[i * 2 + 1]) << 8));
        double ds = static_cast<double>(s);
        sum_sq += ds * ds;
        if (i > 0) {
            double df = ds - static_cast<double>(prev);
            sum_diff += (df >= 0.0 ? df : -df);
        }
        prev = s;
    }
    double rms = std::sqrt(sum_sq / static_cast<double>(n));
    double avg_diff = (n > 1) ? (sum_diff / static_cast<double>(n - 1)) : 0.0;
    if (out_rms) *out_rms = rms;
    // Uncorrelated AES ciphertext has rms ~18900 and avg_diff/rms > 0.90; speech/music is < 0.70
    if (out_noise_like) *out_noise_like = (rms >= 12000.0 && rms > 1.0 && (avg_diff / rms) > 0.85);
}

bool is_annexb_start(const uint8_t* b, size_t len) {
    if (!b || len < 3) return false;
    if (b[0] == 0x00 && b[1] == 0x00 && b[2] == 0x01) return true;
    return (len >= 4 && b[0] == 0x00 && b[1] == 0x00 && b[2] == 0x00 && b[3] == 0x01);
}

bool has_h264_idr_nal(const uint8_t* b, size_t len) {
    for (size_t i = 0; i + 4 < len; ++i) {
        if (b[i] == 0x00 && b[i + 1] == 0x00) {
            size_t nal_off = 0;
            if (b[i + 2] == 0x01) nal_off = i + 3;
            else if (b[i + 2] == 0x00 && b[i + 3] == 0x01) nal_off = i + 4;
            if (nal_off > 0 && nal_off < len) {
                uint8_t nt = b[nal_off] & 0x1fU;
                if (nt == 5) return true;
            }
        }
    }
    return false;
}

std::string hex_preview(const uint8_t* b, size_t len, size_t max_bytes = 24) {
    static const char kHex[] = "0123456789abcdef";
    size_t n = len < max_bytes ? len : max_bytes;
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s.push_back(kHex[(b[i] >> 4) & 0xf]);
        s.push_back(kHex[b[i] & 0xf]);
    }
    return s;
}

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool send_all_fd(int fd, const uint8_t* data, size_t len) {
    if (fd < 0) return false;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, data + sent, len - sent, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recv_exact_fd(int fd, uint8_t* dst, size_t len, volatile bool* running_flag) {
    size_t got = 0;
    while (got < len) {
        if (running_flag && !(*running_flag)) return false;
        ssize_t n = ::recv(fd, dst + got, len - got, 0);
        if (n == 0) return false; // EOF
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return true;
}

int create_listen_socket(uint16_t port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int reuse = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(port);
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0 ||
        ::listen(fd, 2) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

uint64_t carlife_mono_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL + static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

int query_socket_unacked_bytes(int fd) {
    if (fd < 0) return -1;
#ifdef FIONWRITE
    int outq = 0;
    if (::ioctl(fd, FIONWRITE, &outq) == 0) return outq;
#elif defined(TIOCOUTQ)
    int outq = 0;
    if (::ioctl(fd, TIOCOUTQ, &outq) == 0) return outq;
#endif
    return -1;
}

void tune_stream_socket(int fd, int ch) {
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
#ifdef TCP_KEEPALIVE
    int keep_sec = 3; // QNX io-pkt: 3s keepalive instead of default 2 hours!
    ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPALIVE, &keep_sec, sizeof(keep_sec));
#endif
#ifdef TCP_KEEPIDLE
    int idle_s = 3;
    ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle_s, sizeof(idle_s));
#endif
#ifdef TCP_KEEPINTVL
    int intvl_s = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl_s, sizeof(intvl_s));
#endif
#ifdef TCP_KEEPCNT
    int cnt = 3;
    ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
#endif
    int rcvbuf = (ch == CL_CH_VIDEO) ? (2 * 1024 * 1024) : (256 * 1024);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    struct timeval tv;
    tv.tv_sec  = 2;
    tv.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

int connect_with_timeout(const std::string& ip, uint16_t port, int timeout_ms) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(port);
    if (::inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
        ::close(fd);
        return -1;
    }

    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        ::close(fd);
        return -1;
    }

    if (rc < 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval tv;
        tv.tv_sec  = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int sr = ::select(fd + 1, nullptr, &wfds, nullptr, &tv);
        if (sr <= 0) {
            ::close(fd);
            return -1;
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) < 0 || so_err != 0) {
            ::close(fd);
            return -1;
        }
    }

    ::fcntl(fd, F_SETFL, flags);
    return fd;
}

// Parse active phone IP addresses across both BMW uap0 (dnsmasq) and wfd0 (dhcpd) hotspots
static const uint16_t kCarlifeBeaconPort = 17239U;

void add_unique_ip(std::vector<std::string>& ips, const char* raw) {
    if (!raw || !raw[0]) return;
    if (std::strncmp(raw, "172.16.224.", 11) != 0 && std::strncmp(raw, "172.16.222.", 11) != 0) return;
    std::string ip(raw);
    if (ip == "172.16.224.1" || ip == "172.16.222.1") return;
    for (size_t i = 0; i < ips.size(); ++i) {
        if (ips[i] == ip) return;
    }
    ips.push_back(ip);
}

std::vector<std::string> collect_wfd_lease_ips() {
    std::vector<std::string> ips;
    static const char* const kDhcpdFiles[] = {
        "/var/opt/conn/dhcpd.wfd0.leases",
        "/var/opt/conn/dhcpd.uap0.leases"
    };
    for (size_t f = 0; f < sizeof(kDhcpdFiles) / sizeof(kDhcpdFiles[0]); ++f) {
        FILE* fp = std::fopen(kDhcpdFiles[f], "r");
        if (!fp) continue;
        char line[256];
        while (std::fgets(line, sizeof(line), fp)) {
            if (std::strncmp(line, "lease ", 6) == 0) {
                char ip_buf[64];
                if (std::sscanf(line + 6, "%63s", ip_buf) == 1) {
                    add_unique_ip(ips, ip_buf);
                }
            }
        }
        std::fclose(fp);
    }

    static const char* const kDnsmasqFiles[] = {
        "/var/opt/conn/dnsmasq.leases",
        "/dev/shmem/dnsmasq.leases",
        "/tmp/dnsmasq.leases"
    };
    for (size_t f = 0; f < sizeof(kDnsmasqFiles) / sizeof(kDnsmasqFiles[0]); ++f) {
        FILE* fp = std::fopen(kDnsmasqFiles[f], "r");
        if (!fp) continue;
        char line[256];
        while (std::fgets(line, sizeof(line), fp)) {
            char exp_buf[32], mac_buf[32], ip_buf[64];
            if (std::sscanf(line, "%31s %31s %63s", exp_buf, mac_buf, ip_buf) == 3) {
                add_unique_ip(ips, ip_buf);
            }
        }
        std::fclose(fp);
    }
    return ips;
}

int create_beacon_udp_socket(uint16_t port) {
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(port);
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

void broadcast_carlife_beacon(int udp_fd) {
    if (udp_fd < 0) return;
    static const char kMsg[] = "NBTCARLIFE_BEACON:17240\n";
    static const char* const kBcasts[] = {"172.16.224.255", "172.16.222.255"};
    for (size_t i = 0; i < 2; ++i) {
        struct sockaddr_in dst;
        std::memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port   = htons(kCarlifeBeaconPort);
        if (::inet_pton(AF_INET, kBcasts[i], &dst.sin_addr) == 1) {
            ::sendto(udp_fd, kMsg, sizeof(kMsg) - 1, 0,
                     reinterpret_cast<const struct sockaddr*>(&dst), sizeof(dst));
        }
    }
}

#ifdef CARLINK_USE_MBEDTLS
bool aes_ecb_pkcs5_encrypt(const std::vector<uint8_t>& key,
                           const uint8_t* plain, size_t len,
                           std::vector<uint8_t>& out) {
    if (key.size() != 16 && key.size() != 24 && key.size() != 32) return false;
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    if (mbedtls_aes_setkey_enc(&ctx, key.data(), static_cast<unsigned int>(key.size() * 8)) != 0) {
        mbedtls_aes_free(&ctx);
        return false;
    }
    size_t pad = 16 - (len % 16);
    std::vector<uint8_t> padded(len + pad, static_cast<uint8_t>(pad));
    if (len > 0 && plain) {
        std::memcpy(padded.data(), plain, len);
    }
    out.resize(padded.size());
    for (size_t off = 0; off < padded.size(); off += 16) {
        mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, padded.data() + off, out.data() + off);
    }
    mbedtls_aes_free(&ctx);
    return true;
}

bool aes_ecb_decrypt_raw(const std::vector<uint8_t>& key,
                         const uint8_t* cipher, size_t len,
                         std::vector<uint8_t>& out) {
    if ((key.size() != 16 && key.size() != 24 && key.size() != 32) ||
        !cipher || len == 0 || (len % 16) != 0) {
        return false;
    }
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    if (mbedtls_aes_setkey_dec(&ctx, key.data(), static_cast<unsigned int>(key.size() * 8)) != 0) {
        mbedtls_aes_free(&ctx);
        return false;
    }
    out.resize(len);
    for (size_t off = 0; off < len; off += 16) {
        mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_DECRYPT, cipher + off, out.data() + off);
    }
    mbedtls_aes_free(&ctx);
    return true;
}

bool aes_ecb_pkcs5_decrypt(const std::vector<uint8_t>& key,
                           const uint8_t* cipher, size_t len,
                           std::vector<uint8_t>& out) {
    if (!aes_ecb_decrypt_raw(key, cipher, len, out)) return false;
    uint8_t pad = out.back();
    if (pad == 0 || pad > 16 || pad > out.size()) return false;
    for (size_t i = out.size() - pad; i < out.size(); ++i) {
        if (out[i] != pad) return false;
    }
    out.resize(out.size() - pad);
    return true;
}

bool normalize_aes_key(const uint8_t* raw, size_t len, std::vector<uint8_t>& key_out) {
    if (!raw || len == 0) return false;
    if (len == 16 || len == 24 || len == 32) {
        key_out.assign(raw, raw + len);
        return true;
    }
    // Trim whitespace for ASCII hex or Base64
    std::string s(reinterpret_cast<const char*>(raw), len);
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.erase(s.begin());
    }
    if (s.size() == 32 || s.size() == 48 || s.size() == 64) {
        std::vector<uint8_t> hex_bytes;
        hex_bytes.reserve(s.size() / 2);
        bool all_hex = true;
        for (size_t i = 0; i < s.size(); i += 2) {
            int hi = hex_nibble(s[i]);
            int lo = hex_nibble(s[i + 1]);
            if (hi < 0 || lo < 0) { all_hex = false; break; }
            hex_bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
        }
        if (all_hex) {
            key_out.swap(hex_bytes);
            return true;
        }
    }
    std::vector<uint8_t> b64(s.size() + 16);
    size_t olen = 0;
    if (mbedtls_base64_decode(b64.data(), b64.size(), &olen,
                              reinterpret_cast<const unsigned char*>(s.data()), s.size()) == 0) {
        if (olen == 16 || olen == 24 || olen == 32) {
            key_out.assign(b64.begin(), b64.begin() + olen);
            return true;
        }
    }
    if (len >= 16) {
        key_out.assign(raw, raw + 16);
        return true;
    }
    return false;
}
#endif

} // namespace

struct CarlifeHuServer::Impl {
    DaemonConfig        cfg;
    CarlifeHuCallbacks  cbs;

    volatile bool       running;
    volatile bool       session_active;
    volatile bool       handshake_done;
    volatile uint64_t   last_rx_ms;
    volatile uint64_t   session_start_ms;
    int                 listen_fds[CL_CH_COUNT];
    int                 sock_fds[CL_CH_COUNT];
    int                 beacon_tcp_fd;
    int                 beacon_udp_fd;
    pthread_t           main_thread;
    bool                main_thread_started;
    pthread_t           rsa_thread;
    bool                rsa_thread_started;

    pthread_mutex_t     tx_mu;
    pthread_mutex_t     crypto_mu;
    pthread_mutex_t     rsa_mu;

    bool                cmd_encrypted;
    int                 video_crypto; // 0=unknown, 1=pkcs5, 2=plain, 3=nopad
    int                 media_pcm_crypto; // 0=unknown, 1=plain, 2=aes_pkcs5, 3=aes_raw
    int                 media_probe_blocks;
    int                 media_cipher_votes;
    bool                media_first_logged;
    bool                tts_first_logged;
    bool                data_subscribed;
    bool                nav_packet_seen;
    volatile bool       sensor_feed_enabled;
    volatile bool       auto_day_night_enabled;
    int                 last_night_mode; // -1=unknown, 0=day, 1=night
    uint32_t            gps_tx_logged;
    uint32_t            speed_tx_logged;
    std::string         diag_md_feat;
    std::string         diag_rx_10031;
    std::string         diag_rx_10033;
    std::string         diag_last_gps;
    int32_t             diag_last_speed;
    uint64_t            diag_sensor_write_ms;
    uint32_t            unclassified_cmd_logged;
    uint32_t            unclassified_data_logged;
    uint32_t            nav_pb_logged;
    uint32_t            assist_pb_logged;
    std::string         diag_sub_summary;
    std::string         diag_nav_summary;
    std::string         diag_navi_info_summary;
    std::string         diag_assist_summary;
    std::string         diag_uncl_summary;
    std::vector<uint8_t> aes_key;
    uint64_t            video_chunks;
    uint32_t            panel_w;
    uint32_t            panel_h;
    volatile uint32_t   stream_w;
    volatile uint32_t   stream_h;
    uint64_t            touch_moves_logged;

#ifdef CARLINK_USE_MBEDTLS
    mbedtls_entropy_context  entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_pk_context       rsa_pk;
    bool                     rsa_ready;
    std::string              rsa_pub_b64;
#endif

    Impl(const DaemonConfig& c, const CarlifeHuCallbacks& cb)
        : cfg(c),
          cbs(cb),
          running(false),
          session_active(false),
          handshake_done(false),
          last_rx_ms(0),
          session_start_ms(0),
          main_thread_started(false),
          rsa_thread_started(false),
          beacon_tcp_fd(-1),
          beacon_udp_fd(-1),
          cmd_encrypted(false),
          video_crypto(0),
          media_pcm_crypto(0),
          media_probe_blocks(0),
          media_cipher_votes(0),
          media_first_logged(false),
          tts_first_logged(false),
          data_subscribed(false),
          nav_packet_seen(false),
          sensor_feed_enabled(c.car_gps_speed_feed != 0),
          auto_day_night_enabled(c.auto_day_night != 0),
          last_night_mode(-1),
          gps_tx_logged(0),
          speed_tx_logged(0),
          diag_last_speed(-1),
          diag_sensor_write_ms(0),
          unclassified_cmd_logged(0),
          unclassified_data_logged(0),
          nav_pb_logged(0),
          assist_pb_logged(0),
          video_chunks(0),
          panel_w(c.width > 0 ? c.width : 1280),
          panel_h(c.height > 0 ? c.height : 480),
          stream_w(c.width > 0 ? c.width : 1280),
          stream_h(c.height > 0 ? c.height : 480),
          touch_moves_logged(0)
#ifdef CARLINK_USE_MBEDTLS
          , rsa_ready(false)
#endif
    {
        for (int i = 0; i < CL_CH_COUNT; ++i) {
            listen_fds[i] = -1;
            sock_fds[i]   = -1;
        }
        pthread_mutex_init(&tx_mu, nullptr);
        pthread_mutex_init(&crypto_mu, nullptr);
        pthread_mutex_init(&rsa_mu, nullptr);
#ifdef CARLINK_USE_MBEDTLS
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
        mbedtls_pk_init(&rsa_pk);
        const char* pers = "nbt-carlink-carlife-rsa2048";
        mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                              reinterpret_cast<const unsigned char*>(pers), std::strlen(pers));
#endif
    }

    ~Impl() {
        stop_all();
#ifdef CARLINK_USE_MBEDTLS
        mbedtls_pk_free(&rsa_pk);
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_entropy_free(&entropy);
#endif
        pthread_mutex_destroy(&tx_mu);
        pthread_mutex_destroy(&crypto_mu);
        pthread_mutex_destroy(&rsa_mu);
    }

    bool ensure_rsa_keypair() {
#ifdef CARLINK_USE_MBEDTLS
        pthread_mutex_lock(&rsa_mu);
        if (rsa_ready) {
            pthread_mutex_unlock(&rsa_mu);
            return true;
        }
        mbedtls_pk_free(&rsa_pk);
        mbedtls_pk_init(&rsa_pk);
        int rc = mbedtls_pk_setup(&rsa_pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA));
        if (rc == 0) {
            rc = mbedtls_rsa_gen_key(mbedtls_pk_rsa(rsa_pk), mbedtls_ctr_drbg_random, &drbg, 2048, 65537);
        }
        if (rc != 0) {
            std::fprintf(stderr, "[CARLIFE] RSA-2048 keygen failed: -0x%04x\n", static_cast<unsigned>(-rc));
            pthread_mutex_unlock(&rsa_mu);
            return false;
        }
        unsigned char der_buf[1024];
        int der_len = mbedtls_pk_write_pubkey_der(&rsa_pk, der_buf, sizeof(der_buf));
        if (der_len <= 0) {
            std::fprintf(stderr, "[CARLIFE] RSA pubkey DER write failed: -0x%04x\n",
                         static_cast<unsigned>(-der_len));
            pthread_mutex_unlock(&rsa_mu);
            return false;
        }
        const unsigned char* der_start = der_buf + sizeof(der_buf) - der_len;
        unsigned char b64_buf[1024];
        size_t b64_len = 0;
        rc = mbedtls_base64_encode(b64_buf, sizeof(b64_buf), &b64_len, der_start, static_cast<size_t>(der_len));
        if (rc != 0) {
            pthread_mutex_unlock(&rsa_mu);
            return false;
        }
        rsa_pub_b64.assign(reinterpret_cast<const char*>(b64_buf), b64_len);
        rsa_ready = true;
        std::printf("[CARLIFE] Pre-warmed ephemeral RSA-2048 keypair (X.509 b64=%u chars)\n",
                    static_cast<unsigned>(rsa_pub_b64.size()));
        pthread_mutex_unlock(&rsa_mu);
        return true;
#else
        return false;
#endif
    }

    static void* rsa_warmup_entry(void* arg) {
        Impl* self = static_cast<Impl*>(arg);
        self->ensure_rsa_keypair();
        return nullptr;
    }

    void close_session_sockets() {
        pthread_mutex_lock(&tx_mu);
        for (int i = 0; i < CL_CH_COUNT; ++i) {
            if (sock_fds[i] >= 0) {
                ::shutdown(sock_fds[i], SHUT_RDWR);
                ::close(sock_fds[i]);
                sock_fds[i] = -1;
            }
        }
        pthread_mutex_unlock(&tx_mu);
    }

    void stop_all() {
        running = false;
        session_active = false;
        close_session_sockets();
        for (int i = 0; i < CL_CH_COUNT; ++i) {
            if (listen_fds[i] >= 0) {
                ::shutdown(listen_fds[i], SHUT_RDWR);
                ::close(listen_fds[i]);
                listen_fds[i] = -1;
            }
        }
        if (beacon_tcp_fd >= 0) {
            ::shutdown(beacon_tcp_fd, SHUT_RDWR);
            ::close(beacon_tcp_fd);
            beacon_tcp_fd = -1;
        }
        if (beacon_udp_fd >= 0) {
            ::close(beacon_udp_fd);
            beacon_udp_fd = -1;
        }
        if (main_thread_started) {
            pthread_join(main_thread, nullptr);
            main_thread_started = false;
        }
        if (rsa_thread_started) {
            pthread_join(rsa_thread, nullptr);
            rsa_thread_started = false;
        }
    }

    bool send_frame(int ch, uint32_t msg_id, const uint8_t* body, size_t len) {
        pthread_mutex_lock(&tx_mu);
        int fd = sock_fds[ch];
        if (fd < 0) {
            pthread_mutex_unlock(&tx_mu);
            return false;
        }
        bool is8 = is_eight_byte_channel(ch);
        size_t hdr_len = is8 ? 8 : 12;
        std::vector<uint8_t> pkt(hdr_len + len);
        if (is8) {
            if (len > 0xffffU) {
                pthread_mutex_unlock(&tx_mu);
                return false;
            }
            write_be16(&pkt[0], static_cast<uint16_t>(len));
            write_be16(&pkt[2], 0);
            write_be32(&pkt[4], msg_id);
        } else {
            write_be32(&pkt[0], static_cast<uint32_t>(len));
            write_be32(&pkt[4], static_cast<uint32_t>(std::time(nullptr)));
            write_be32(&pkt[8], msg_id);
        }
        if (len > 0 && body) {
            std::memcpy(&pkt[hdr_len], body, len);
        }
        bool ok = send_all_fd(fd, pkt.data(), pkt.size());
        pthread_mutex_unlock(&tx_mu);
        if (!ok && session_active && (ch == CL_CH_CMD || ch == CL_CH_VIDEO || ch == CL_CH_TOUCH)) {
            std::printf("[CARLIFE] TX failed on %s (errno=%d) -> tearing down dead session\n",
                        ch_name(ch), errno);
            session_active = false;
        }
        return ok;
    }

    bool send_cmd_encrypted_quiet(uint32_t msg_id, const std::vector<uint8_t>& body, bool* out_enc) {
        std::vector<uint8_t> wire = body;
        bool enc = false;
#ifdef CARLINK_USE_MBEDTLS
        pthread_mutex_lock(&crypto_mu);
        if (cmd_encrypted && !aes_key.empty()) {
            std::vector<uint8_t> c;
            if (aes_ecb_pkcs5_encrypt(aes_key, body.data(), body.size(), c)) {
                wire.swap(c);
                enc = true;
            }
        }
        pthread_mutex_unlock(&crypto_mu);
#endif
        if (out_enc) *out_enc = enc;
        return send_frame(CL_CH_CMD, msg_id, wire.data(), wire.size());
    }

    bool send_cmd_reply(uint32_t msg_id, const std::vector<uint8_t>& body, const char* desc) {
        std::vector<uint8_t> wire = body;
        bool enc = false;
#ifdef CARLINK_USE_MBEDTLS
        pthread_mutex_lock(&crypto_mu);
        if (cmd_encrypted && !aes_key.empty()) {
            std::vector<uint8_t> c;
            if (aes_ecb_pkcs5_encrypt(aes_key, body.data(), body.size(), c)) {
                wire.swap(c);
                enc = true;
            }
        }
        pthread_mutex_unlock(&crypto_mu);
#endif
        bool ok = send_frame(CL_CH_CMD, msg_id, wire.data(), wire.size());
        std::printf("[CARLIFE-CMD] TX 0x%x (%s) %uB %s -> %s\n",
                    msg_id, desc, static_cast<unsigned>(wire.size()),
                    enc ? "AES" : "plain", ok ? "OK" : "FAIL");
        return ok;
    }

    bool send_data_encrypted(uint32_t msg_id, const std::vector<uint8_t>& body, bool* out_enc = nullptr) {
        std::vector<uint8_t> wire = body;
        bool enc = false;
#ifdef CARLINK_USE_MBEDTLS
        pthread_mutex_lock(&crypto_mu);
        if (cmd_encrypted && !aes_key.empty() && !body.empty()) {
            std::vector<uint8_t> c;
            if (aes_ecb_pkcs5_encrypt(aes_key, body.data(), body.size(), c)) {
                wire.swap(c);
                enc = true;
            }
        }
        pthread_mutex_unlock(&crypto_mu);
#endif
        if (out_enc) *out_enc = enc;
        return send_frame(CL_CH_DATA, msg_id, wire.data(), wire.size());
    }

    // CarLife+ TOUCH channel (:9340/:19340) MUST be AES/ECB/PKCS5-encrypted when CONTENT_ENCRYPTION=1!
    // Sending plaintext causes OPPO Car+ (com.oplus.ocar) to silently discard 100% of touch & hard-key frames.
    bool send_touch_encrypted(uint32_t msg_id, const std::vector<uint8_t>& body, bool* out_enc = nullptr) {
        std::vector<uint8_t> wire = body;
        bool enc = false;
#ifdef CARLINK_USE_MBEDTLS
        pthread_mutex_lock(&crypto_mu);
        if (cmd_encrypted && !aes_key.empty() && !body.empty()) {
            std::vector<uint8_t> c;
            if (aes_ecb_pkcs5_encrypt(aes_key, body.data(), body.size(), c)) {
                wire.swap(c);
                enc = true;
            }
        }
        pthread_mutex_unlock(&crypto_mu);
#endif
        if (out_enc) *out_enc = enc;
        return send_frame(CL_CH_TOUCH, msg_id, wire.data(), wire.size());
    }

    int map_x_to_stream(int px) const {
        uint32_t pw = panel_w > 0 ? panel_w : 1280;
        uint32_t sw = stream_w > 0 ? stream_w : pw;
        int64_t scaled = (static_cast<int64_t>(px) * static_cast<int64_t>(sw) + static_cast<int64_t>(pw / 2)) /
                         static_cast<int64_t>(pw);
        if (scaled < 0) scaled = 0;
        if (scaled >= static_cast<int64_t>(sw)) scaled = static_cast<int64_t>(sw) - 1;
        return static_cast<int>(scaled);
    }

    int map_y_to_stream(int py) const {
        uint32_t ph = panel_h > 0 ? panel_h : 480;
        uint32_t sh = stream_h > 0 ? stream_h : ph;
        int64_t scaled = (static_cast<int64_t>(py) * static_cast<int64_t>(sh) + static_cast<int64_t>(ph / 2)) /
                         static_cast<int64_t>(ph);
        if (scaled < 0) scaled = 0;
        if (scaled >= static_cast<int64_t>(sh)) scaled = static_cast<int64_t>(sh) - 1;
        return static_cast<int>(scaled);
    }

    std::vector<uint8_t> cmd_decrypt_if_needed(const std::vector<uint8_t>& body) {
#ifdef CARLINK_USE_MBEDTLS
        pthread_mutex_lock(&crypto_mu);
        bool enc = cmd_encrypted && !aes_key.empty();
        std::vector<uint8_t> k = aes_key;
        pthread_mutex_unlock(&crypto_mu);
        if (enc && !body.empty() && (body.size() % 16) == 0) {
            std::vector<uint8_t> plain;
            if (aes_ecb_pkcs5_decrypt(k, body.data(), body.size(), plain)) {
                return plain;
            }
        }
#endif
        return body;
    }

    std::string generate_md_nonce() {
        uint8_t rnd[16];
#ifdef CARLINK_USE_MBEDTLS
        mbedtls_ctr_drbg_random(&drbg, rnd, sizeof(rnd));
#else
        for (size_t i = 0; i < sizeof(rnd); ++i) rnd[i] = static_cast<uint8_t>(std::rand() & 0xff);
#endif
        return std::string("2.0;") + hex_preview(rnd, sizeof(rnd), sizeof(rnd));
    }

    void write_nav_diag_snapshot() {
        // Production v1.3.0: disabled runtime diagnostic snapshot writes (zero shmem I/O).
    }

    static std::string pb_debug_dump(const uint8_t* data, size_t len) {
        if (!data || len == 0) return "{}";
        std::string out = "{";
        size_t pos = 0;
        int fields = 0;
        while (pos < len && fields < 12) {
            uint64_t tag = 0;
            if (!pb_read_varint(data, len, pos, tag)) break;
            uint32_t fn = static_cast<uint32_t>(tag >> 3);
            uint32_t wt = static_cast<uint32_t>(tag & 7ULL);
            if (fn == 0 || fn > 64) break;
            if (fields > 0) out += ", ";
            char kbuf[32];
            std::snprintf(kbuf, sizeof(kbuf), "%u:", fn);
            out += kbuf;
            if (wt == 0) {
                uint64_t v = 0;
                if (!pb_read_varint(data, len, pos, v)) break;
                char vbuf[32];
                std::snprintf(vbuf, sizeof(vbuf), "%lld", static_cast<long long>(static_cast<int64_t>(v)));
                out += vbuf;
            } else if (wt == 2) {
                uint64_t slen = 0;
                if (!pb_read_varint(data, len, pos, slen) || pos + slen > len) break;
                bool printable = (slen > 0 && slen <= 64);
                for (size_t i = 0; printable && i < static_cast<size_t>(slen); ++i) {
                    uint8_t c = data[pos + i];
                    if (c < 0x20U && c != '\t') printable = false;
                }
                if (printable) {
                    out.push_back('"');
                    out.append(reinterpret_cast<const char*>(data + pos), static_cast<size_t>(slen));
                    out.push_back('"');
                } else {
                    char bbuf[48];
                    std::snprintf(bbuf, sizeof(bbuf), "<%uB:%s>", static_cast<unsigned>(slen),
                                  hex_preview(data + pos, static_cast<size_t>(slen), 12).c_str());
                    out += bbuf;
                }
                pos += static_cast<size_t>(slen);
            } else if (wt == 5) {
                if (pos + 4 > len) break;
                out += "<f32>";
                pos += 4;
            } else if (wt == 1) {
                if (pos + 8 > len) break;
                out += "<f64>";
                pos += 8;
            } else {
                break;
            }
            ++fields;
        }
        out.push_back('}');
        return out;
    }

    static std::vector<uint8_t> build_subscribe_list(const std::vector<int>& module_ids) {
        std::vector<uint8_t> out;
        pb_u32(out, 1, static_cast<uint32_t>(module_ids.size())); // cnt
        for (size_t i = 0; i < module_ids.size(); ++i) {
            std::vector<uint8_t> entry;
            pb_u32(entry, 1, static_cast<uint32_t>(module_ids[i])); // moduleID
            pb_u32(entry, 2, 1U);                                   // supportFlag = true
            pb_u32(entry, 3, 1U);                                   // frequency = 1Hz
            pb_bytes(out, 2, entry.data(), entry.size());
        }
        return out;
    }

    void send_data_subscribe_handshake(const char* why) {
        // Subscribe across ALL CarLife+ mobile info moduleIDs (0..8) so OPPO Car+ pushes every
        // HUD navigation, assistant/speed-camera (0x10047), traffic, media & cruise EDOG feed it supports!
        std::vector<int> mods;
        for (int m = 0; m <= 8; ++m) mods.push_back(m);
        std::vector<uint8_t> payload = build_subscribe_list(mods);
        send_cmd_reply(kMsgDataSubscribe, payload, "CARLIFE_DATA_SUBSCRIBE(0..8)");
        ::usleep(25000);
        send_cmd_reply(kMsgDataSubStart, payload, "CARLIFE_DATA_SUBSCRIBE_START(0..8)");
        std::printf("[CARLIFE-SUB] Requested all mobile info modules 0..8 (%s)\n", why);
    }

    void write_sensor_shmem_snapshot(bool force = false) {
        // Pure RAM (/dev/shmem) lightweight status snapshot (0 disk I/O) so SSH can inspect
        // whether OPPO Car+ subscribed to 0x10031/0x10033 and whether MOST GPS/Speed frames are flowing
        // WITHOUT ever restarting nbt-carlinkd.
        uint64_t now_s = static_cast<uint64_t>(std::time(nullptr));
        if (!force && diag_sensor_write_ms != 0 && (now_s - diag_sensor_write_ms) < 5ULL) {
            return;
        }
        diag_sensor_write_ms = now_s;
        FILE* fp = std::fopen("/dev/shmem/nbt-carlink-sensor", "w");
        if (!fp) return;
        std::fprintf(fp,
                     "feed_enabled=%d\n"
                     "handshake_done=%d\n"
                     "md_feat_10051=%s\n"
                     "rx_10031=%s\n"
                     "rx_10033=%s\n"
                     "tx_speed_cnt=%u last_speed_kmh=%d\n"
                     "tx_gps_cnt=%u last_gps=%s\n",
                     sensor_feed_enabled ? 1 : 0,
                     handshake_done ? 1 : 0,
                     diag_md_feat.empty() ? "(none)" : diag_md_feat.c_str(),
                     diag_rx_10031.empty() ? "(none)" : diag_rx_10031.c_str(),
                     diag_rx_10033.empty() ? "(none)" : diag_rx_10033.c_str(),
                     static_cast<unsigned>(speed_tx_logged),
                     static_cast<int>(diag_last_speed),
                     static_cast<unsigned>(gps_tx_logged),
                     diag_last_gps.empty() ? "(none)" : diag_last_gps.c_str());
        std::fclose(fp);
    }

    void handle_car_data_subscribe_req(const std::vector<uint8_t>& body) {
        std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
        std::string req_raw = pb_debug_dump(plain.data(), plain.size());
        // Official Baidu CarLife CarlifeVehicleInfoProto.proto:
        //   message CarlifeVehicleInfo { required int32 moduleID = 1; optional int32 flag = 2; optional int32 frequency = 3; }
        //   message CarlifeVehicleInfoList { required int32 cnt = 1; repeated CarlifeVehicleInfo vehicleInfo = 2; }
        // Official CarDataManager.java:
        //   MODULE_GPS_DATA = 0 (flag = GPS_FORMAT_WGS84 = 1, frequency = 0 report-on-change)
        //   MODULE_CAR_VELOCITY = 1 (flag = 0, frequency = 1)
        const bool allow = sensor_feed_enabled;
        std::vector<uint8_t> resp;
        std::string desc = std::string("req=") + req_raw + " -> ";
        if (allow) {
            std::vector<uint8_t> gps_item;
            pb_u32(gps_item, 1, 0U); // MODULE_GPS_DATA = 0
            pb_u32(gps_item, 2, 1U); // GPS_FORMAT_WGS84 = 1 (official Baidu GPSListenersMaker.java!)
            pb_u32(gps_item, 3, 0U); // frequency = 0 (report on change)

            std::vector<uint8_t> spd_item;
            pb_u32(spd_item, 1, 1U); // MODULE_CAR_VELOCITY = 1
            pb_u32(spd_item, 2, 0U); // flag = 0
            pb_u32(spd_item, 3, 1U); // frequency = 1

            pb_u32(resp, 1, 2U); // cnt = 2
            pb_bytes(resp, 2, gps_item.data(), gps_item.size());
            pb_bytes(resp, 2, spd_item.data(), spd_item.size());
            desc += "m0(GPS,WGS84=1,f0) m1(VEL,f1)";
        } else {
            pb_u32(resp, 1, 0U); // cnt = 0 (disabled by user in ID6 Settings)
            desc += "disabled";
        }
        std::printf("[CARLIFE-SENSOR] 0x10031 phone sensor query -> 0x18032 RSP [%s]\n", desc.c_str());
        diag_rx_10031 = desc;
        write_sensor_shmem_snapshot(true);
        send_cmd_reply(kMsgCarDataSubDone, resp, "CAR_DATA_SUBSCRIBE_DONE");
    }

    void parse_and_emit_navi_assist(uint32_t msg_id, const std::vector<uint8_t>& body) {
        std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
        CarlifeNaviAssistInfo info;
        info.active            = true;
        info.action            = 0;
        info.assistant_type    = 0;
        info.traffic_sign_type = 0;
        info.total_dist_m      = 0;
        info.remain_dist_m     = 0;
        info.camera_speed      = 0;

        size_t pos = 0;
        bool parsed_any = false;
        while (pos < plain.size()) {
            uint64_t tag = 0;
            if (!pb_read_varint(plain.data(), plain.size(), pos, tag)) break;
            uint32_t fn = static_cast<uint32_t>(tag >> 3);
            uint32_t wt = static_cast<uint32_t>(tag & 7ULL);
            if (wt == 0) {
                uint64_t val = 0;
                if (!pb_read_varint(plain.data(), plain.size(), pos, val)) break;
                parsed_any = true;
                int32_t sv = static_cast<int32_t>(val);
                if (fn == 1) info.action = sv;
                else if (fn == 2) info.assistant_type = sv;
                else if (fn == 3) info.traffic_sign_type = sv;
                else if (fn == 4) info.total_dist_m = sv;
                else if (fn == 5) info.remain_dist_m = sv;
                else if (fn == 6) info.camera_speed = sv;
            } else if (wt == 2) {
                uint64_t slen = 0;
                if (!pb_read_varint(plain.data(), plain.size(), pos, slen) || pos + slen > plain.size()) break;
                pos += static_cast<size_t>(slen);
            } else if (wt == 5) {
                if (pos + 4 > plain.size()) break;
                pos += 4;
            } else if (wt == 1) {
                if (pos + 8 > plain.size()) break;
                pos += 8;
            } else {
                break;
            }
        }
        if (info.action == 3 || (info.remain_dist_m <= 0 && info.camera_speed <= 0 && info.assistant_type <= 0)) {
            info.active = false;
        }
        std::string pb_raw = pb_debug_dump(plain.data(), plain.size());
        diag_assist_summary = pb_raw;
        write_nav_diag_snapshot();
        if (assist_pb_logged < 8U) {
            ++assist_pb_logged;
            std::printf("[CARLIFE-ASSIST] 0x%x action=%d type=%d sign=%d speed=%dkm/h remain=%dm/%dm active=%d pb=%s\n",
                        msg_id, info.action, info.assistant_type, info.traffic_sign_type,
                        info.camera_speed, info.remain_dist_m, info.total_dist_m, info.active ? 1 : 0, pb_raw.c_str());
        } else {
            std::printf("[CARLIFE-ASSIST] 0x%x action=%d type=%d sign=%d speed=%dkm/h remain=%dm/%dm active=%d\n",
                        msg_id, info.action, info.assistant_type, info.traffic_sign_type,
                        info.camera_speed, info.remain_dist_m, info.total_dist_m, info.active ? 1 : 0);
        }
        if (parsed_any && cbs.on_navi_assist_info) {
            cbs.on_navi_assist_info(info);
        }
    }

    void parse_and_emit_nav_turn(uint32_t msg_id, const std::vector<uint8_t>& body) {
        std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
        CarlifeNavTurnInfo info;
        info.active        = true;
        info.action        = 0;
        info.next_turn     = 0;
        info.total_dist_m  = 0;
        info.remain_dist_m = 0;
        info.remain_time_s = 0;

        size_t pos = 0;
        size_t icon_bytes = 0;
        bool parsed_any = false;
        while (pos < plain.size()) {
            uint64_t tag = 0;
            if (!pb_read_varint(plain.data(), plain.size(), pos, tag)) break;
            uint32_t fn = static_cast<uint32_t>(tag >> 3);
            uint32_t wt = static_cast<uint32_t>(tag & 7ULL);
            if (wt == 0) {
                uint64_t val = 0;
                if (!pb_read_varint(plain.data(), plain.size(), pos, val)) break;
                parsed_any = true;
                int32_t sv = static_cast<int32_t>(val);
                if (fn == 1) info.action = sv;
                else if (fn == 2) info.next_turn = sv;
                else if (fn == 4) info.total_dist_m = sv;
                else if (fn == 5) info.remain_dist_m = sv;
                else if (fn == 7) info.remain_time_s = sv;
            } else if (wt == 2) {
                uint64_t slen = 0;
                if (!pb_read_varint(plain.data(), plain.size(), pos, slen) || pos + slen > plain.size()) break;
                parsed_any = true;
                if (fn == 3 && slen > 0 && slen <= 128) {
                    info.road_name.assign(reinterpret_cast<const char*>(plain.data() + pos), static_cast<size_t>(slen));
                } else if (fn == 6) {
                    icon_bytes = static_cast<size_t>(slen);
                }
                pos += static_cast<size_t>(slen);
            } else if (wt == 5) {
                if (pos + 4 > plain.size()) break;
                pos += 4;
            } else if (wt == 1) {
                if (pos + 8 > plain.size()) break;
                pos += 8;
            } else {
                break;
            }
        }
        // Official CarlifeNaviNextTurnInfo schema:
        //   field 1 action: 1=START, 2=UPDATE, 3=END/ARRIVED
        //   field 2 nextTurn: 1=straight, 2=slight-R, 3=R, 5=U-turn, 7=L, 8=slight-L, 9/10=roundabout, 24=arrive
        //   field 3 roadName, field 4 totalDistance (m), field 5 remainDistance (m), field 6 turnIconData, field 7 time (s)
        if (info.action == 3) {
            info.active = false;
        } else {
            if (info.next_turn <= 0) info.next_turn = 1;
            if (info.remain_dist_m <= 0 && info.total_dist_m > 0) {
                info.remain_dist_m = info.total_dist_m;
            }
        }
        nav_packet_seen = true;
        std::string pb_raw = pb_debug_dump(plain.data(), plain.size());
        diag_nav_summary = pb_raw;
        write_nav_diag_snapshot();
        if (nav_pb_logged < 8U) {
            ++nav_pb_logged;
            std::printf("[CARLIFE-NAV] 0x%x action=%d nextTurn=%d remain=%dm total=%dm time=%ds road='%s' icon=%uB pb=%s\n",
                        msg_id, info.action, info.next_turn, info.remain_dist_m, info.total_dist_m,
                        info.remain_time_s, info.road_name.c_str(), static_cast<unsigned>(icon_bytes),
                        pb_raw.c_str());
        } else {
            std::printf("[CARLIFE-NAV] 0x%x action=%d nextTurn=%d remain=%dm total=%dm time=%ds road='%s' icon=%uB (%s)\n",
                        msg_id, info.action, info.next_turn, info.remain_dist_m, info.total_dist_m,
                        info.remain_time_s, info.road_name.c_str(), static_cast<unsigned>(icon_bytes),
                        parsed_any ? "OK" : "empty");
        }
        if (parsed_any && cbs.on_nav_turn_info) {
            cbs.on_nav_turn_info(info);
        }
    }

    void emit_nav_stop(const char* why) {
        std::printf("[CARLIFE-NAV] Navigation ended (%s) -> clearing cluster display\n", why);
        if (cbs.on_nav_turn_info) {
            CarlifeNavTurnInfo off;
            off.active        = false;
            off.action        = 3;
            off.next_turn     = 0;
            off.total_dist_m  = 0;
            off.remain_dist_m = 0;
            off.remain_time_s = 0;
            cbs.on_nav_turn_info(off);
        }
    }

    void handle_data_frame(uint32_t msg_id, const std::vector<uint8_t>& body) {
        if (msg_id == kRxNaviNextTurn || msg_id == kRxNaviTurnLegacy) {
            parse_and_emit_nav_turn(msg_id, body);
            return;
        }
        if (msg_id == kRxNaviAssistant) {
            parse_and_emit_navi_assist(msg_id, body);
            return;
        }
        if (msg_id == kRxNaviInfo) {
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            std::string pb_raw = pb_debug_dump(plain.data(), plain.size());
            diag_navi_info_summary = pb_raw;
            write_nav_diag_snapshot();
            std::printf("[CARLIFE-DATA] 0x1003b NAVI_INFO (%uB) pb=%s\n",
                        static_cast<unsigned>(plain.size()), pb_raw.c_str());
            return;
        }
        if (msg_id == kRxNaviStopLegacy) {
            emit_nav_stop("DATA 0x1001f");
            return;
        }
        if (unclassified_data_logged < 30U) {
            ++unclassified_data_logged;
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            std::string pb_raw = pb_debug_dump(plain.data(), plain.size());
            char ub[160];
            std::snprintf(ub, sizeof(ub), "DATA:0x%x(%uB)%s", msg_id, static_cast<unsigned>(plain.size()), pb_raw.c_str());
            diag_uncl_summary = ub;
            write_nav_diag_snapshot();
            std::printf("[CARLIFE-DATA] RX 0x%x (%uB->%uB) pb=%s\n",
                        msg_id, static_cast<unsigned>(body.size()), static_cast<unsigned>(plain.size()),
                        pb_raw.c_str());
        }
    }

    void handle_cmd_frame(uint32_t msg_id, const std::vector<uint8_t>& body) {
        if (msg_id != 0x10035U && msg_id != 0x10036U) { // Suppress high-rate music progress & album art spam
            std::printf("[CARLIFE-CMD] RX 0x%x (%uB) head=%s\n",
                        msg_id, static_cast<unsigned>(body.size()),
                        hex_preview(body.data(), body.size(), 16).c_str());
        }

        switch (msg_id) {
        case kRxVersion:
        case 0x10018U:
        case 0x1001bU:
        case 0x10022U:
        case 0x10035U:
        case 0x10036U:
            // Informational / media progress notifications; no reply needed
            break;

        case kRxCarDataSub:
            handle_car_data_subscribe_req(body);
            break;

        case kRxCarDataSubStart: {
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            std::string entry = pb_debug_dump(plain.data(), plain.size());
            if (diag_rx_10033.empty()) {
                diag_rx_10033 = entry;
            } else if (diag_rx_10033.size() + entry.size() + 3U < 180U) {
                diag_rx_10033 += " | ";
                diag_rx_10033 += entry;
            }
            write_sensor_shmem_snapshot(true);
            std::printf("[CARLIFE-SENSOR] 0x10033 CAR_DATA_SUBSCRIBE_START pb=%s\n",
                        entry.c_str());
            break;
        }

        case kRxCarDataSubStop: {
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            std::printf("[CARLIFE-SENSOR] 0x10034 CAR_DATA_SUBSCRIBE_STOP pb=%s\n",
                        pb_debug_dump(plain.data(), plain.size()).c_str());
            break;
        }

        case kRxFeatureConfigReq: {
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            diag_md_feat = pb_debug_dump(plain.data(), plain.size());
            write_sensor_shmem_snapshot(true);
            std::printf("[CARLIFE-CMD] 0x10051 MD_FEATURE_CONFIG plain(%uB)=%s\n",
                        static_cast<unsigned>(plain.size()),
                        diag_md_feat.c_str());
            break;
        }

        case kRxDataSubDone: {
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            std::vector<int> supported;
            std::string desc;
            size_t pos = 0;
            while (pos < plain.size()) {
                uint64_t tag = 0;
                if (!pb_read_varint(plain.data(), plain.size(), pos, tag)) break;
                uint32_t fn = static_cast<uint32_t>(tag >> 3);
                uint32_t wt = static_cast<uint32_t>(tag & 7ULL);
                if (wt == 0) {
                    uint64_t v = 0;
                    if (!pb_read_varint(plain.data(), plain.size(), pos, v)) break;
                } else if (wt == 2) {
                    uint64_t slen = 0;
                    if (!pb_read_varint(plain.data(), plain.size(), pos, slen) || pos + slen > plain.size()) break;
                    if (fn == 2) {
                        size_t j = pos, end = pos + static_cast<size_t>(slen);
                        int mid = -1, sup = 0, freq = 0;
                        while (j < end) {
                            uint64_t t2 = 0, v2 = 0;
                            if (!pb_read_varint(plain.data(), end, j, t2)) break;
                            if ((t2 & 7ULL) != 0) break;
                            if (!pb_read_varint(plain.data(), end, j, v2)) break;
                            uint32_t f2 = static_cast<uint32_t>(t2 >> 3);
                            if (f2 == 1) mid = static_cast<int>(v2);
                            else if (f2 == 2) sup = static_cast<int>(v2);
                            else if (f2 == 3) freq = static_cast<int>(v2);
                        }
                        if (mid >= 0) {
                            char item[32];
                            std::snprintf(item, sizeof(item), "%smod%d=%d(f%d)", desc.empty() ? "" : " ", mid, sup, freq);
                            desc += item;
                            if (sup != 0) supported.push_back(mid);
                        }
                    }
                    pos += static_cast<size_t>(slen);
                } else {
                    break;
                }
            }
            std::printf("[CARLIFE-SUB] 0x10044 DATA_SUBSCRIBE_DONE: [%s]\n", desc.c_str());
            diag_sub_summary = desc;
            write_nav_diag_snapshot();
            if (!supported.empty()) {
                std::vector<uint8_t> start_pl = build_subscribe_list(supported);
                send_cmd_reply(kMsgDataSubStart, start_pl, "CARLIFE_DATA_SUBSCRIBE_START(confirmed)");
            }
            break;
        }

        case kRxMicRecordRecog:
            std::printf("[CARLIFE-CMD] Phone requested HU Voice Recognition microphone OPEN (0x10024)\n");
            if (cbs.on_vr_mic_request) cbs.on_vr_mic_request(true);
            break;

        case kRxMicRecordEnd:
            std::printf("[CARLIFE-CMD] Phone requested HU Voice Recognition microphone CLOSE (0x10023)\n");
            if (cbs.on_vr_mic_request) cbs.on_vr_mic_request(false);
            break;

        case kRxEligibility: {
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            std::printf("[CARLIFE-CMD] 0x1004b eligibility plain=%s\n",
                        hex_preview(plain.data(), plain.size(), 24).c_str());
            break;
        }

        case kRxNaviStartLegacy:
            std::printf("[CARLIFE-NAV] Legacy nav start (0x1001e)\n");
            break;

        case kRxNaviStopLegacy:
            emit_nav_stop("CMD 0x1001f");
            break;

        case kRxNaviNextTurn:
        case kRxNaviTurnLegacy:
            parse_and_emit_nav_turn(msg_id, body);
            break;

        case kRxNaviInfo: {
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            std::string pb_raw = pb_debug_dump(plain.data(), plain.size());
            diag_navi_info_summary = pb_raw;
            write_nav_diag_snapshot();
            std::printf("[CARLIFE-NAV] 0x1003b NAVI_INFO (%uB) pb=%s\n",
                        static_cast<unsigned>(plain.size()), pb_raw.c_str());
            break;
        }

        case kRxNaviAssistant:
            parse_and_emit_navi_assist(msg_id, body);
            break;

        case kRxMdModuleStatus: {
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            // Official CarlifeModuleStatusList: {1: cnt, 2: repeated {1: moduleID, 2: statusID}}
            // Fallback: flat CarlifeModuleStatus {1: moduleID, 2: statusID}
            // moduleID: 1=PHONE, 2=NAVI (0=IDLE,1=START,2=STOP), 3=MUSIC, 4=VR, 6=MIC
            std::vector<std::pair<uint32_t, uint32_t>> mods;
            uint32_t flat_mod = 0, flat_st = 0;
            bool has_nested = false;
            size_t pos = 0;
            while (pos < plain.size()) {
                uint64_t tag = 0;
                if (!pb_read_varint(plain.data(), plain.size(), pos, tag)) break;
                uint32_t fn = static_cast<uint32_t>(tag >> 3);
                uint32_t wt = static_cast<uint32_t>(tag & 7ULL);
                if (wt == 0) {
                    uint64_t val = 0;
                    if (!pb_read_varint(plain.data(), plain.size(), pos, val)) break;
                    if (fn == 1) flat_mod = static_cast<uint32_t>(val);
                    else if (fn == 2) flat_st = static_cast<uint32_t>(val);
                } else if (wt == 2) {
                    uint64_t slen = 0;
                    if (!pb_read_varint(plain.data(), plain.size(), pos, slen) || pos + slen > plain.size()) break;
                    if (fn == 2) {
                        has_nested = true;
                        size_t j = pos, end = pos + static_cast<size_t>(slen);
                        uint32_t m = 0, s = 0;
                        bool got_m = false;
                        while (j < end) {
                            uint64_t t2 = 0, v2 = 0;
                            if (!pb_read_varint(plain.data(), end, j, t2)) break;
                            if ((t2 & 7ULL) != 0) break;
                            if (!pb_read_varint(plain.data(), end, j, v2)) break;
                            uint32_t f2 = static_cast<uint32_t>(t2 >> 3);
                            if (f2 == 1) { m = static_cast<uint32_t>(v2); got_m = true; }
                            else if (f2 == 2) { s = static_cast<uint32_t>(v2); }
                        }
                        if (got_m) mods.push_back(std::make_pair(m, s));
                    }
                    pos += static_cast<size_t>(slen);
                } else {
                    break;
                }
            }
            if (!has_nested && flat_mod > 0) {
                mods.push_back(std::make_pair(flat_mod, flat_st));
            }
            std::string summary;
            for (size_t i = 0; i < mods.size(); ++i) {
                char item[32];
                std::snprintf(item, sizeof(item), "%s%u=%u", summary.empty() ? "" : " ",
                              mods[i].first, mods[i].second);
                summary += item;
            }
            std::printf("[CARLIFE-CMD] 0x10026 MD modules=[%s] (%uB)\n",
                        summary.c_str(), static_cast<unsigned>(plain.size()));
            for (size_t i = 0; i < mods.size(); ++i) {
                if (mods[i].first == 2U) { // NAVI module
                    if (mods[i].second == 0U || mods[i].second == 2U) {
                        emit_nav_stop("module NAVI=IDLE/STOP");
                    } else if (mods[i].second == 1U && !nav_packet_seen) {
                        // Navigation just started; re-assert HUD subscription in case phone ignored early subscribe
                        send_data_subscribe_handshake("NAVI module started");
                    }
                }
            }
            break;
        }

        case kRxMdInfo: {
            // Send 0x18048 MD_INFO_ACK ("2.0;" + 32 hex chars -> 38 bytes total for OPPO Car+)
            std::string nonce = generate_md_nonce();
            std::vector<uint8_t> ack;
            pb_str(ack, 1, nonce);
            send_cmd_reply(kMsgMdInfoAck, ack, "MD_INFO_ACK");
            break;
        }

        case kRxProof: {
            // 1) 0x1804a Proof PASSED
            std::vector<uint8_t> passed;
            pb_u32(passed, 1, 1);
            send_cmd_reply(kMsgProofResult, passed, "PROOF_PASSED");

            // 2) 0x18003 CarlifeDeviceInfo (field 24 carlifeversion is mandatory!)
            std::vector<uint8_t> dev;
            pb_str(dev, 1, "Android");
            pb_str(dev, 4, "Baidu");
            pb_str(dev, 14, cfg.device_name[0] ? std::string(cfg.device_name) : std::string("BMW-CarLink"));
            pb_str(dev, 20, "37");
            pb_u32(dev, 21, 37);
            pb_str(dev, 24, "4.1.9.3");
            send_cmd_reply(kMsgReceiverInfo, dev, "DEVICE_INFO");

            // 3) 0x18027 CarlifeStatisticsInfo (channel must match 2\d{7} and != 20000000)
            std::vector<uint8_t> st;
            pb_str(st, 1, "nbt-carlink-hu");
            pb_str(st, 2, "4.1.9.3");
            pb_u32(st, 3, 1);
            pb_str(st, 4, "20011100");
            pb_u32(st, 5, 1);
            pb_u32(st, 6, 0);
            pb_u32(st, 7, 0);
            send_cmd_reply(kMsgChannelInfo, st, "CHANNEL_INFO");

            // 4) 0x18052 FeatureConfig: CONTENT_ENCRYPTION=1 + DISABLE_RESOLUTION_OPTION=1 + VEHICLE_GPS=1 + GPS_FORMAT=1 (WGS-84)
            diag_rx_10033.clear();
            std::vector<uint8_t> e1, e2, e3, e4, feat;
            pb_str(e1, 1, "CONTENT_ENCRYPTION");
            pb_u32(e1, 2, 1);
            pb_str(e2, 1, "DISABLE_RESOLUTION_OPTION");
            pb_u32(e2, 2, 1);
            pb_str(e3, 1, "VEHICLE_GPS");
            pb_u32(e3, 2, sensor_feed_enabled ? 1U : 0U);
            pb_str(e4, 1, "GPS_FORMAT");
            pb_u32(e4, 2, 1); // Official Baidu GPSListenersMaker.java: 1 = GPS_FORMAT_WGS84, 2 = GPS_FORMAT_GCJ02!
            pb_u32(feat, 1, 4);
            pb_bytes(feat, 2, e1.data(), e1.size());
            pb_bytes(feat, 2, e2.data(), e2.size());
            pb_bytes(feat, 2, e3.data(), e3.size());
            pb_bytes(feat, 2, e4.data(), e4.size());
            send_cmd_reply(kMsgCapability, feat, "FEATURE_CONFIG");
            write_sensor_shmem_snapshot(true);
            break;
        }

        case kRxRsaRequest: {
#ifdef CARLINK_USE_MBEDTLS
            if (!ensure_rsa_keypair()) {
                std::fprintf(stderr, "[CARLIFE-CMD] Cannot answer 0x1006a: RSA keypair unavailable\n");
                break;
            }
            std::vector<uint8_t> pub_pb;
            pthread_mutex_lock(&rsa_mu);
            pb_str(pub_pb, 1, rsa_pub_b64);
            pthread_mutex_unlock(&rsa_mu);
            send_cmd_reply(kMsgRsaKey, pub_pb, "RSA_PUBKEY");
#else
            std::fprintf(stderr, "[CARLIFE-CMD] Built without mbedTLS; cannot answer 0x1006a\n");
#endif
            break;
        }

        case kRxEncryptedSeed: {
#ifdef CARLINK_USE_MBEDTLS
            std::vector<uint8_t> cipher;
            std::vector<uint8_t> f1;
            if (pb_extract_field1_bytes(body.data(), body.size(), f1)) {
                if (f1.size() == 256) {
                    cipher = f1;
                } else {
                    std::string s(reinterpret_cast<const char*>(f1.data()), f1.size());
                    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
                    std::vector<uint8_t> dec(s.size() + 16);
                    size_t olen = 0;
                    if (mbedtls_base64_decode(dec.data(), dec.size(), &olen,
                                              reinterpret_cast<const unsigned char*>(s.data()), s.size()) == 0 &&
                        olen == 256) {
                        cipher.assign(dec.begin(), dec.begin() + olen);
                    }
                }
            }
            if (cipher.size() != 256 && body.size() == 256) {
                cipher = body;
            }

            bool key_ok = false;
            if (cipher.size() == 256) {
                unsigned char plain[256];
                size_t olen = 0;
                pthread_mutex_lock(&rsa_mu);
                int rc = mbedtls_rsa_pkcs1_decrypt(mbedtls_pk_rsa(rsa_pk),
                                                   mbedtls_ctr_drbg_random, &drbg,
                                                   MBEDTLS_RSA_PRIVATE,
                                                   &olen, cipher.data(), plain, sizeof(plain));
                pthread_mutex_unlock(&rsa_mu);
                if (rc == 0 && olen > 0) {
                    std::vector<uint8_t> key;
                    if (normalize_aes_key(plain, olen, key)) {
                        pthread_mutex_lock(&crypto_mu);
                        aes_key = key;
                        pthread_mutex_unlock(&crypto_mu);
                        key_ok = true;
                        std::printf("[CARLIFE-RSA] Decrypted AES content key (%uB -> normalized %uB)\n",
                                    static_cast<unsigned>(olen), static_cast<unsigned>(key.size()));
                    }
                } else {
                    std::fprintf(stderr, "[CARLIFE-RSA] RSA PKCS#1 decrypt failed: -0x%04x\n",
                                 static_cast<unsigned>(-rc));
                }
            } else {
                std::fprintf(stderr, "[CARLIFE-RSA] Unexpected 0x1006c payload size (%uB)\n",
                             static_cast<unsigned>(body.size()));
            }

            // 0x1806d SEED_ACK is sent BEFORE flipping cmd_encrypted = true!
            std::vector<uint8_t> empty;
            send_cmd_reply(kMsgSeedAck, empty, "SEED_ACK");

            pthread_mutex_lock(&crypto_mu);
            cmd_encrypted = key_ok;
            pthread_mutex_unlock(&crypto_mu);
            std::printf("[CARLIFE-AES] Content encryption %s\n", key_ok ? "ENABLED" : "DISABLED");
#endif
            break;
        }

        case kRxMdEncryptReady: {
            uint32_t w   = ((panel_w > 0 ? panel_w : 1280) / 2U) * 2U;
            uint32_t h   = ((panel_h > 0 ? panel_h : 480) / 2U) * 2U;
            uint32_t fps = cfg.fps > 0 ? cfg.fps : 30;
            stream_w = w;
            stream_h = h;
            std::vector<uint8_t> fmt;
            pb_u32(fmt, 1, w);
            pb_u32(fmt, 2, h);
            pb_u32(fmt, 3, fps);
            std::printf("[CARLIFE-CMD] Requesting BMW CID fullscreen encode format %ux%u@%ufps\n", w, h, fps);
            send_cmd_reply(kMsgVideoEncoderInit, fmt, "VIDEO_ENCODER_INIT");
            break;
        }

        case kRxVideoInitDone: {
            std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
            // Parse optional {1:w, 2:h, 3:fps}
            uint32_t rw = 0, rh = 0, rfps = 0;
            size_t pos = 0;
            while (pos < plain.size()) {
                uint64_t tag = 0, val = 0;
                if (!pb_read_varint(plain.data(), plain.size(), pos, tag)) break;
                if ((tag & 7ULL) != 0) break;
                if (!pb_read_varint(plain.data(), plain.size(), pos, val)) break;
                uint32_t f = static_cast<uint32_t>(tag >> 3);
                if (f == 1) rw = static_cast<uint32_t>(val);
                else if (f == 2) rh = static_cast<uint32_t>(val);
                else if (f == 3) rfps = static_cast<uint32_t>(val);
            }
            std::printf("[CARLIFE-CMD] Peer VIDEO_INIT_DONE: %ux%u@%ufps (panel=%ux%u)\n",
                        rw, rh, rfps, panel_w, panel_h);
            if (rw >= 320 && rh >= 240 && rw <= 8192 && rh <= 8192) {
                stream_w = rw;
                stream_h = rh;
                if (cbs.on_video_size_changed) {
                    cbs.on_video_size_changed(rw, rh);
                }
            }

            // Prepare mm-renderer mdevpush + LayerManager surface 1283 BEFORE sending 0x18009 VIDEO_ACK
            // so the very first IDR frame from OPPO Car+ lands directly onto the active hardware surface!
            handshake_done = true;
            write_sensor_shmem_snapshot(true);
            if (cbs.on_state_changed) {
                cbs.on_state_changed(STATE_STREAMING, "OPPO_CARLIFE_STREAMING");
            }

            std::vector<uint8_t> empty;
            send_cmd_reply(kMsgVideoAck, empty, "VIDEO_ACK");
            std::printf("[CARLIFE] *** Handshake complete! Surface ready & VIDEO_ACK sent ***\n");
            if (!data_subscribed) {
                data_subscribed = true;
                send_data_subscribe_handshake("post-VIDEO_ACK");
            }
            if (auto_day_night_enabled && last_night_mode >= 0) {
                std::vector<uint8_t> tm;
                pb_u32(tm, 1, static_cast<uint32_t>(last_night_mode));
                send_cmd_reply(kMsgThemeChange, tm, last_night_mode ? "THEME_NIGHT(initial)" : "THEME_DAY(initial)");
            }
            break;
        }

        default:
            if (unclassified_cmd_logged < 40U) {
                ++unclassified_cmd_logged;
                std::vector<uint8_t> plain = cmd_decrypt_if_needed(body);
                std::string pb_raw = pb_debug_dump(plain.data(), plain.size());
                char ub[160];
                std::snprintf(ub, sizeof(ub), "CMD:0x%x(%uB)%s", msg_id, static_cast<unsigned>(plain.size()), pb_raw.c_str());
                diag_uncl_summary = ub;
                write_nav_diag_snapshot();
                std::printf("[CARLIFE-CMD] Unclassified 0x%x (%uB->%uB) pb=%s\n",
                            msg_id, static_cast<unsigned>(body.size()), static_cast<unsigned>(plain.size()),
                            pb_raw.c_str());
            }
            break;
        }
    }

    void handle_video_chunk(uint32_t ts, const std::vector<uint8_t>& body) {
        if (body.empty()) return;
        const uint8_t* ptr = body.data();
        size_t len = body.size();
        std::vector<uint8_t> decrypted;

#ifdef CARLINK_USE_MBEDTLS
        if (video_crypto != 2) {
            if (video_crypto == 0 && is_annexb_start(ptr, len)) {
                video_crypto = 2;
                std::printf("[CARLIFE-VID] VIDEO channel is plaintext Annex-B\n");
            } else if ((len % 16) == 0) {
                pthread_mutex_lock(&crypto_mu);
                std::vector<uint8_t> k = aes_key;
                pthread_mutex_unlock(&crypto_mu);
                if (!k.empty()) {
                    if (video_crypto == 0) {
                        std::vector<uint8_t> p5, np;
                        if (aes_ecb_pkcs5_decrypt(k, ptr, len, p5) && is_annexb_start(p5.data(), p5.size())) {
                            video_crypto = 1;
                            decrypted.swap(p5);
                            std::printf("[CARLIFE-VID] VIDEO channel is AES/ECB/PKCS5Padding\n");
                        } else if (aes_ecb_decrypt_raw(k, ptr, len, np) && is_annexb_start(np.data(), np.size())) {
                            video_crypto = 3;
                            decrypted.swap(np);
                            std::printf("[CARLIFE-VID] VIDEO channel is AES/ECB/NoPadding\n");
                        }
                    } else if (video_crypto == 1) {
                        if (!aes_ecb_pkcs5_decrypt(k, ptr, len, decrypted)) {
                            aes_ecb_decrypt_raw(k, ptr, len, decrypted);
                        }
                    } else if (video_crypto == 3) {
                        aes_ecb_decrypt_raw(k, ptr, len, decrypted);
                    }
                    if (!decrypted.empty()) {
                        ptr = decrypted.data();
                        len = decrypted.size();
                    }
                }
            }
        }
#endif

        video_chunks++;
        if (video_chunks <= 3 || (video_chunks % 3000) == 0) {
            std::printf("[CARLIFE-VID] chunk #%llu len=%uB head=%s idr=%d\n",
                        static_cast<unsigned long long>(video_chunks),
                        static_cast<unsigned>(len),
                        hex_preview(ptr, len, 12).c_str(),
                        has_h264_idr_nal(ptr, len) ? 1 : 0);
        }

        if (cbs.on_video_frame) {
            media::AccessUnit au;
            au.pts_90khz   = static_cast<uint64_t>(ts) * 90ULL;
            au.is_keyframe = has_h264_idr_nal(ptr, len);
            au.data.assign(ptr, ptr + len);
            cbs.on_video_frame(au);
        }
    }

    std::vector<uint8_t> decrypt_short_config_frame(const std::vector<uint8_t>& body) {
#ifdef CARLINK_USE_MBEDTLS
        pthread_mutex_lock(&crypto_mu);
        bool enc = cmd_encrypted && !aes_key.empty();
        std::vector<uint8_t> k = aes_key;
        pthread_mutex_unlock(&crypto_mu);
        if (enc && !body.empty() && (body.size() % 16U) == 0U) {
            std::vector<uint8_t> plain;
            if (aes_ecb_pkcs5_decrypt(k, body.data(), body.size(), plain) && !plain.empty()) {
                return plain;
            }
            if (aes_ecb_decrypt_raw(k, body.data(), body.size(), plain) && !plain.empty()) {
                return plain;
            }
        }
#endif
        return body;
    }

    void handle_media_frame(uint32_t msg_id, const std::vector<uint8_t>& body) {
        if (msg_id == kMsgMediaInit) {
            std::vector<uint8_t> plain = decrypt_short_config_frame(body);
            uint32_t rate = 44100, ch = 2, bits = 16;
            if (parse_audio_config_pb(plain.data(), plain.size(), &rate, &ch, &bits)) {
                std::printf("[CARLIFE-AUDIO] MEDIA 0x30001 format: %u Hz, %u ch, %u-bit\n", rate, ch, bits);
                if (cbs.on_media_audio_init) cbs.on_media_audio_init(rate, ch, bits);
            } else {
                std::printf("[CARLIFE-AUDIO] MEDIA 0x30001 unparsed (%uB), keeping default 44100Hz 2ch\n",
                            static_cast<unsigned>(body.size()));
            }
            return;
        }
        if (msg_id == kMsgMediaStop || msg_id == kMsgMediaPause) {
            if (cbs.on_media_audio_stop) cbs.on_media_audio_stop(msg_id == kMsgMediaPause);
            return;
        }
        if (msg_id == kMsgMediaResume || body.empty()) {
            return;
        }
        if (msg_id != kMsgMediaPcm && body.size() <= 64U) {
            // Short non-PCM control frame on MEDIA
            std::vector<uint8_t> plain = decrypt_short_config_frame(body);
            uint32_t rate = 0, ch = 0, bits = 0;
            if (parse_audio_config_pb(plain.data(), plain.size(), &rate, &ch, &bits)) {
                if (cbs.on_media_audio_init) cbs.on_media_audio_init(rate, ch, bits);
            }
            return;
        }

        const uint8_t* pcm_ptr = body.data();
        size_t pcm_len         = body.size();
        std::vector<uint8_t> dec;

#ifdef CARLINK_USE_MBEDTLS
        if (media_pcm_crypto == 0) {
            if (pcm_len < 64U) {
                media_pcm_crypto = 1;
            } else {
                double raw_rms = 0.0;
                analyze_pcm_s16le(pcm_ptr, pcm_len, &raw_rms, nullptr);
                if (raw_rms < 12000.0) {
                    media_pcm_crypto = 1;
                    std::printf("[CARLIFE-AUDIO] MEDIA PCM verdict: plaintext S16LE (rms=%.0f)\n", raw_rms);
                } else {
                    ++media_probe_blocks;
                    pthread_mutex_lock(&crypto_mu);
                    std::vector<uint8_t> k = aes_key;
                    pthread_mutex_unlock(&crypto_mu);
                    if (!k.empty() && (pcm_len % 16U) == 0U) {
                        std::vector<uint8_t> cand;
                        int mode_hit = 0;
                        if (aes_ecb_pkcs5_decrypt(k, pcm_ptr, pcm_len, cand) && !cand.empty()) {
                            double dr = 0.0;
                            analyze_pcm_s16le(cand.data(), cand.size(), &dr, nullptr);
                            if (dr + 1500.0 < raw_rms) mode_hit = 2;
                        } else if (aes_ecb_decrypt_raw(k, pcm_ptr, pcm_len, cand) && !cand.empty()) {
                            double dr = 0.0;
                            analyze_pcm_s16le(cand.data(), cand.size(), &dr, nullptr);
                            if (dr + 1500.0 < raw_rms) mode_hit = 3;
                        }
                        if (mode_hit > 0) {
                            ++media_cipher_votes;
                        }
                    }
                    if (media_probe_blocks < 3) {
                        return; // Hold 2-3 blocks (~50ms) until cipher verdict is certain
                    }
                    media_pcm_crypto = (media_cipher_votes >= 2) ? 2 : 1;
                    std::printf("[CARLIFE-AUDIO] MEDIA PCM verdict: %s (%d/%d votes)\n",
                                (media_pcm_crypto == 2) ? "AES-ECB encrypted" : "plaintext",
                                media_cipher_votes, media_probe_blocks);
                }
            }
        }

        if (media_pcm_crypto == 2 || media_pcm_crypto == 3) {
            pthread_mutex_lock(&crypto_mu);
            std::vector<uint8_t> k = aes_key;
            pthread_mutex_unlock(&crypto_mu);
            if (k.empty() || (pcm_len % 16U) != 0U) return;
            if (!aes_ecb_pkcs5_decrypt(k, pcm_ptr, pcm_len, dec) || dec.empty()) {
                if (!aes_ecb_decrypt_raw(k, pcm_ptr, pcm_len, dec) || dec.empty()) {
                    return;
                }
            }
            pcm_ptr = dec.data();
            pcm_len = dec.size();
        }
#endif

        if (!media_first_logged) {
            media_first_logged = true;
            std::printf("[CARLIFE-AUDIO] First MEDIA PCM chunk (%uB) -> BMW A2I speakers\n",
                        static_cast<unsigned>(pcm_len));
        }
        if (cbs.on_media_audio_pcm && pcm_len >= 2U) {
            cbs.on_media_audio_pcm(pcm_ptr, pcm_len);
        }
    }

    void handle_tts_or_vr_downlink(int ch, uint32_t msg_id, const std::vector<uint8_t>& body) {
        if (msg_id == kMsgTtsStop || msg_id == kMsgVrAudioStop || msg_id == kMsgVrAudioInterrupt) {
            if (cbs.on_tts_audio_stop) cbs.on_tts_audio_stop();
            return;
        }
        if (body.empty()) return;

        // Short frames (<= 64B) are format init {1:rate, 2:ch, 3:bits} or control frames
        if (body.size() <= 64U || msg_id == kMsgTtsInit || msg_id == kMsgVrAudioInit) {
            std::vector<uint8_t> plain = decrypt_short_config_frame(body);
            uint32_t rate = 16000, ch_cnt = 1, bits = 16;
            if (parse_audio_config_pb(plain.data(), plain.size(), &rate, &ch_cnt, &bits)) {
                std::printf("[CARLIFE-AUDIO] %s 0x%x format: %u Hz, %u ch, %u-bit\n",
                            ch_name(ch), msg_id, rate, ch_cnt, bits);
                if (cbs.on_tts_audio_init) cbs.on_tts_audio_init(rate, ch_cnt, bits);
            }
            return;
        }

        const uint8_t* pcm_ptr = body.data();
        size_t pcm_len         = body.size();
        double rms             = 0.0;
        bool noise_like        = false;
        analyze_pcm_s16le(pcm_ptr, pcm_len, &rms, &noise_like);

        std::vector<uint8_t> dec;
#ifdef CARLINK_USE_MBEDTLS
        if (rms >= 12000.0 && (pcm_len % 16U) == 0U) {
            pthread_mutex_lock(&crypto_mu);
            std::vector<uint8_t> k = aes_key;
            pthread_mutex_unlock(&crypto_mu);
            if (!k.empty()) {
                if (aes_ecb_pkcs5_decrypt(k, pcm_ptr, pcm_len, dec) && !dec.empty()) {
                    pcm_ptr = dec.data();
                    pcm_len = dec.size();
                    analyze_pcm_s16le(pcm_ptr, pcm_len, &rms, &noise_like);
                } else if (aes_ecb_decrypt_raw(k, pcm_ptr, pcm_len, dec) && !dec.empty()) {
                    pcm_ptr = dec.data();
                    pcm_len = dec.size();
                    analyze_pcm_s16le(pcm_ptr, pcm_len, &rms, &noise_like);
                }
            }
        }
#endif
        if (noise_like) {
            // Undecryptable control/ciphertext block: drop silently so speakers never play static
            return;
        }
        if (!tts_first_logged) {
            tts_first_logged = true;
            std::printf("[CARLIFE-AUDIO] First %s speech chunk (0x%x, %uB, rms=%.0f) -> BMW A2I speakers\n",
                        ch_name(ch), msg_id, static_cast<unsigned>(pcm_len), rms);
        }
        if (cbs.on_tts_audio_pcm && pcm_len >= 2U) {
            cbs.on_tts_audio_pcm(pcm_ptr, pcm_len);
        }
    }

    struct ReaderArg {
        Impl* self;
        int   ch;
        int   fd;
    };

    static void* channel_reader_entry(void* p) {
        ReaderArg* arg = static_cast<ReaderArg*>(p);
        Impl* self = arg->self;
        int ch = arg->ch;
        int fd = arg->fd;
        delete arg;

        bool is8 = is_eight_byte_channel(ch);
        size_t hdr_len = is8 ? 8 : 12;
        size_t max_body = is8 ? kMaxSmallBody : kMaxMediaBody;
        uint8_t hdr[12];
        std::vector<uint8_t> body;

        while (self->running && self->session_active) {
            if (!recv_exact_fd(fd, hdr, hdr_len, &self->session_active)) {
                break;
            }
            uint32_t blen   = is8 ? read_be16(&hdr[0]) : read_be32(&hdr[0]);
            uint32_t ts     = is8 ? 0 : read_be32(&hdr[4]);
            uint32_t msg_id = is8 ? read_be32(&hdr[4]) : read_be32(&hdr[8]);

            if (blen > max_body) {
                std::fprintf(stderr, "[CARLIFE] %s invalid body len %u > %u\n",
                             ch_name(ch), blen, static_cast<unsigned>(max_body));
                break;
            }
            body.resize(blen);
            if (blen > 0 && !recv_exact_fd(fd, body.data(), blen, &self->session_active)) {
                break;
            }
            self->last_rx_ms = carlife_mono_ms();

            if (ch == CL_CH_CMD) {
                self->handle_cmd_frame(msg_id, body);
            } else if (ch == CL_CH_VIDEO) {
                if (msg_id == kMsgVideoChunk) {
                    self->handle_video_chunk(ts, body);
                }
            } else if (ch == CL_CH_MEDIA) {
                self->handle_media_frame(msg_id, body);
            } else if (ch == CL_CH_TTS || ch == CL_CH_VR) {
                self->handle_tts_or_vr_downlink(ch, msg_id, body);
            } else if (ch == CL_CH_DATA) {
                self->handle_data_frame(msg_id, body);
            }
        }

        std::printf("[CARLIFE] Channel %s reader ended\n", ch_name(ch));
        if (ch == CL_CH_CMD || ch == CL_CH_VIDEO) {
            // Core channel closed -> tear down session so next round reconnects cleanly
            self->session_active = false;
        }
        return nullptr;
    }

    void run_active_session(const char* mode_label) {
        pthread_mutex_lock(&crypto_mu);
        cmd_encrypted      = false;
        video_crypto       = 0;
        media_pcm_crypto   = 0;
        media_probe_blocks = 0;
        media_cipher_votes = 0;
        media_first_logged = false;
        tts_first_logged   = false;
        data_subscribed    = false;
        nav_packet_seen    = false;
        gps_tx_logged      = 0;
        speed_tx_logged    = 0;
        unclassified_cmd_logged  = 0;
        unclassified_data_logged = 0;
        nav_pb_logged            = 0;
        assist_pb_logged         = 0;
        diag_sub_summary.clear();
        diag_nav_summary.clear();
        diag_navi_info_summary.clear();
        diag_assist_summary.clear();
        diag_uncl_summary.clear();
        aes_key.clear();
        pthread_mutex_unlock(&crypto_mu);
        handshake_done     = false;
        video_chunks       = 0;
        touch_moves_logged = 0;
        stream_w           = panel_w;
        stream_h           = panel_h;
        session_start_ms   = carlife_mono_ms();
        last_rx_ms         = session_start_ms;
        session_active     = true;

        std::printf("[CARLIFE] === Session started (%s) ===\n", mode_label);
        if (cbs.on_state_changed) {
            cbs.on_state_changed(STATE_WIFI_HANDOVER, "CARLIFE_CONNECTED");
        }

        // Start 7 channel reader threads
        pthread_t tids[CL_CH_COUNT];
        bool tid_ok[CL_CH_COUNT];
        for (int i = 0; i < CL_CH_COUNT; ++i) {
            tid_ok[i] = false;
            if (sock_fds[i] >= 0) {
                tune_stream_socket(sock_fds[i], i);
                ReaderArg* arg = new ReaderArg{this, i, sock_fds[i]};
                if (pthread_create(&tids[i], nullptr, &Impl::channel_reader_entry, arg) == 0) {
                    tid_ok[i] = true;
                } else {
                    delete arg;
                }
            }
        }

        // Kick off CarLife+ handshake: 0x18001 hello = {1: 4, 2: 0} -> 08 04 10 00
        std::vector<uint8_t> hello;
        pb_u32(hello, 1, 4);
        pb_u32(hello, 2, 0);
        send_cmd_reply(kMsgHello, hello, "HELLO_v4");

        // Active dead-peer watchdog + instant incoming-reconnect preemption loop!
        // Prevents half-open Wi-Fi drops from freezing surface 1283 or blocking future reconnects.
        uint64_t last_probe_ms = session_start_ms;
        int      unacked_strikes = 0;

        while (running && session_active) {
            // Keep :17239 readiness beacon alive AND immediately preempt stale session if a new phone connects!
            fd_set rfds;
            FD_ZERO(&rfds);
            int max_fd = -1;
            if (beacon_tcp_fd >= 0) {
                FD_SET(beacon_tcp_fd, &rfds);
                if (beacon_tcp_fd > max_fd) max_fd = beacon_tcp_fd;
            }
            if (beacon_udp_fd >= 0) {
                FD_SET(beacon_udp_fd, &rfds);
                if (beacon_udp_fd > max_fd) max_fd = beacon_udp_fd;
            }
            if (listen_fds[CL_CH_CMD] >= 0) {
                FD_SET(listen_fds[CL_CH_CMD], &rfds);
                if (listen_fds[CL_CH_CMD] > max_fd) max_fd = listen_fds[CL_CH_CMD];
            }

            struct timeval tv;
            tv.tv_sec  = 0;
            tv.tv_usec = 200000;
            int sr = (max_fd >= 0) ? ::select(max_fd + 1, &rfds, nullptr, nullptr, &tv) : 0;
            if (sr > 0) {
                if (beacon_tcp_fd >= 0 && FD_ISSET(beacon_tcp_fd, &rfds)) {
                    struct sockaddr_in peer;
                    socklen_t plen = sizeof(peer);
                    int bfd = ::accept(beacon_tcp_fd, reinterpret_cast<struct sockaddr*>(&peer), &plen);
                    if (bfd >= 0) {
                        static const char kReady[] = "NBTCARLIFE_READY v1.1.3\n";
                        ::send(bfd, kReady, sizeof(kReady) - 1, 0);
                        ::close(bfd);
                    }
                }
                if (beacon_udp_fd >= 0 && FD_ISSET(beacon_udp_fd, &rfds)) {
                    char ubuf[128];
                    struct sockaddr_in peer;
                    socklen_t plen = sizeof(peer);
                    ssize_t un = ::recvfrom(beacon_udp_fd, ubuf, sizeof(ubuf), 0,
                                            reinterpret_cast<struct sockaddr*>(&peer), &plen);
                    if (un > 0) {
                        static const char kReady[] = "NBTCARLIFE_READY v1.1.3\n";
                        ::sendto(beacon_udp_fd, kReady, sizeof(kReady) - 1, 0,
                                 reinterpret_cast<const struct sockaddr*>(&peer), plen);
                    }
                }
                if (listen_fds[CL_CH_CMD] >= 0 && FD_ISSET(listen_fds[CL_CH_CMD], &rfds)) {
                    // Fresh phone connection arrived on :17240 -> immediately preempt old session!
                    std::printf("[CARLIFE] New incoming connection on :17240 -> preempting previous session immediately!\n");
                    session_active = false;
                    break;
                }
            } else if (max_fd < 0) {
                ::usleep(200000);
            }

            if (!session_active || !running) break;

            const uint64_t now = carlife_mono_ms();
            // 1) Handshake stuck > 12s -> abort so screen never freezes on half-connected session
            if (!handshake_done && (now - session_start_ms) >= 12000ULL) {
                std::printf("[CARLIFE] Handshake timeout (>12s) -> tearing down stale session\n");
                session_active = false;
                break;
            }

            // 2) Active TCP-ACK liveness watchdog during silence (>= 2.5s without RX on any channel):
            //    Sends harmless 12B CarLife VIDEO heartbeat (0x20002) every 2s and checks QNX FIONWRITE.
            //    - Alive phone (even static screen): Android TCP ACKs in ~10ms -> FIONWRITE == 0 (zero false drops!)
            //    - Dead/dropped Wi-Fi peer: no TCP ACK -> FIONWRITE stays > 0 -> clean drop in ~4-5s!
            if (handshake_done && (now - last_rx_ms) >= 2500ULL) {
                if ((now - last_probe_ms) >= 2000ULL) {
                    last_probe_ms = now;
                    int vfd = sock_fds[CL_CH_VIDEO];
                    int cfd = sock_fds[CL_CH_CMD];
                    int so_err = 0;
                    socklen_t slen = sizeof(so_err);
                    if ((vfd >= 0 && ::getsockopt(vfd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err != 0) ||
                        (cfd >= 0 && ::getsockopt(cfd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err != 0)) {
                        std::printf("[CARLIFE] Socket error detected (SO_ERROR=%d) -> peer disconnected!\n", so_err);
                        session_active = false;
                        break;
                    }
                    int unacked = query_socket_unacked_bytes(vfd >= 0 ? vfd : cfd);
                    if (unacked > 0) {
                        ++unacked_strikes;
                        std::printf("[CARLIFE] Watchdog: peer silent %llums, unacked=%dB (strike %d/2)\n",
                                    static_cast<unsigned long long>(now - last_rx_ms), unacked, unacked_strikes);
                        if (unacked_strikes >= 2) {
                            std::printf("[CARLIFE] Peer TCP unreachable (unacked=%dB) -> auto-disconnecting & returning to BMW ID6!\n",
                                        unacked);
                            session_active = false;
                            break;
                        }
                    } else {
                        unacked_strikes = 0;
                    }
                    if (!send_frame(CL_CH_VIDEO, kMsgVideoHeartbeat, nullptr, 0)) {
                        std::printf("[CARLIFE] Watchdog heartbeat TX failed -> peer disconnected!\n");
                        session_active = false;
                        break;
                    }
                }
            } else {
                unacked_strikes = 0;
            }
        }

        session_active = false;
        close_session_sockets();
        for (int i = 0; i < CL_CH_COUNT; ++i) {
            if (tid_ok[i]) {
                pthread_join(tids[i], nullptr);
            }
        }

        handshake_done = false;
        std::printf("[CARLIFE] === Session ended (videoChunks=%llu) ===\n",
                    static_cast<unsigned long long>(video_chunks));
        if (cbs.on_state_changed) {
            cbs.on_state_changed(STATE_IDLE, "CARLIFE_DISCONNECTED");
        }
    }

    bool try_direct_connect(const std::string& ip) {
        int cmd_fd = connect_with_timeout(ip, kCarlifeDirectPorts[CL_CH_CMD], 180);
        if (cmd_fd < 0) return false;

        std::printf("[CARLIFE] Direct probe hit %s:7240! Connecting all 7 channels...\n", ip.c_str());
        sock_fds[CL_CH_CMD] = cmd_fd;
        int ok_cnt = 1;
        for (int i = 1; i < CL_CH_COUNT; ++i) {
            int fd = connect_with_timeout(ip, kCarlifeDirectPorts[i], 500);
            if (fd >= 0) {
                sock_fds[i] = fd;
                ok_cnt++;
            }
        }
        if (sock_fds[CL_CH_VIDEO] < 0) {
            close_session_sockets();
            return false;
        }
        std::printf("[CARLIFE] Direct connected %d/7 channels to %s\n", ok_cnt, ip.c_str());
        return true;
    }

    static void* main_loop_entry(void* arg) {
        Impl* self = static_cast<Impl*>(arg);
        self->main_loop();
        return nullptr;
    }

    void main_loop() {
        for (int i = 0; i < CL_CH_COUNT; ++i) {
            listen_fds[i] = create_listen_socket(kCarlifeBridgePorts[i]);
            if (listen_fds[i] < 0) {
                std::fprintf(stderr, "[CARLIFE] Failed to bind bridge port %u: %s\n",
                             kCarlifeBridgePorts[i], std::strerror(errno));
            }
        }
        beacon_tcp_fd = create_listen_socket(kCarlifeBeaconPort);
        beacon_udp_fd = create_beacon_udp_socket(kCarlifeBeaconPort);
        std::printf("[CARLIFE] Ready. Beacon=:17239(TCP/UDP) | Bridge=:17240..19440 | Direct probe=uap0+wfd0:7240\n");

        time_t last_direct_scan = 0;
        time_t last_beacon_ts   = 0;
        time_t bridge_first_ts  = 0;

        while (running) {
            fd_set rfds;
            FD_ZERO(&rfds);
            int max_fd = -1;
            for (int i = 0; i < CL_CH_COUNT; ++i) {
                if (listen_fds[i] >= 0) {
                    FD_SET(listen_fds[i], &rfds);
                    if (listen_fds[i] > max_fd) max_fd = listen_fds[i];
                }
            }
            if (beacon_tcp_fd >= 0) {
                FD_SET(beacon_tcp_fd, &rfds);
                if (beacon_tcp_fd > max_fd) max_fd = beacon_tcp_fd;
            }
            if (beacon_udp_fd >= 0) {
                FD_SET(beacon_udp_fd, &rfds);
                if (beacon_udp_fd > max_fd) max_fd = beacon_udp_fd;
            }

            struct timeval tv;
            tv.tv_sec  = 0;
            tv.tv_usec = 300000;
            int sr = ::select(max_fd + 1, &rfds, nullptr, nullptr, &tv);
            if (sr < 0) {
                if (errno == EINTR) continue;
                break;
            }

            time_t now = std::time(nullptr);
            if (sr > 0) {
                // Stateless TCP readiness probe (:17239) -> never disturbs 7-channel session state!
                if (beacon_tcp_fd >= 0 && FD_ISSET(beacon_tcp_fd, &rfds)) {
                    struct sockaddr_in peer;
                    socklen_t plen = sizeof(peer);
                    int bfd = ::accept(beacon_tcp_fd, reinterpret_cast<struct sockaddr*>(&peer), &plen);
                    if (bfd >= 0) {
                        static const char kReady[] = "NBTCARLIFE_READY v1.0.0\n";
                        ::send(bfd, kReady, sizeof(kReady) - 1, 0);
                        ::close(bfd);
                    }
                }
                // Stateless UDP readiness ping (:17239)
                if (beacon_udp_fd >= 0 && FD_ISSET(beacon_udp_fd, &rfds)) {
                    char ubuf[128];
                    struct sockaddr_in peer;
                    socklen_t plen = sizeof(peer);
                    ssize_t un = ::recvfrom(beacon_udp_fd, ubuf, sizeof(ubuf), 0,
                                            reinterpret_cast<struct sockaddr*>(&peer), &plen);
                    if (un > 0) {
                        static const char kReady[] = "NBTCARLIFE_READY v1.0.0\n";
                        ::sendto(beacon_udp_fd, kReady, sizeof(kReady) - 1, 0,
                                 reinterpret_cast<const struct sockaddr*>(&peer), plen);
                    }
                }

                for (int i = 0; i < CL_CH_COUNT; ++i) {
                    if (listen_fds[i] >= 0 && FD_ISSET(listen_fds[i], &rfds)) {
                        struct sockaddr_in peer;
                        socklen_t plen = sizeof(peer);
                        int cfd = ::accept(listen_fds[i], reinterpret_cast<struct sockaddr*>(&peer), &plen);
                        if (cfd >= 0) {
                            if (sock_fds[i] >= 0) ::close(sock_fds[i]);
                            sock_fds[i] = cfd;
                            if (bridge_first_ts == 0) bridge_first_ts = now;
                            char ipbuf[32];
                            ::inet_ntop(AF_INET, &peer.sin_addr, ipbuf, sizeof(ipbuf));
                            std::printf("[CARLIFE] Bridge accepted %s(:%u) from %s\n",
                                        ch_name(i), kCarlifeBridgePorts[i], ipbuf);
                        }
                    }
                }
            }

            // Broadcast UDP auto-discovery beacon every 2s on uap0 + wfd0 while waiting for phone
            if ((now - last_beacon_ts) >= 2) {
                last_beacon_ts = now;
                broadcast_carlife_beacon(beacon_udp_fd);
            }

            // Count accepted bridge channels
            int bridge_cnt = 0;
            for (int i = 0; i < CL_CH_COUNT; ++i) {
                if (sock_fds[i] >= 0) bridge_cnt++;
            }

            // Start bridge session as soon as all 7 channels arrive (or CMD+VIDEO+TOUCH after 2s grace)
            if (bridge_cnt == CL_CH_COUNT ||
                (sock_fds[CL_CH_CMD] >= 0 && sock_fds[CL_CH_VIDEO] >= 0 &&
                 bridge_first_ts > 0 && (now - bridge_first_ts) >= 2)) {
                bridge_first_ts = 0;
                run_active_session("Phone-App Reverse-Bridge");
                last_direct_scan = std::time(nullptr);
                continue;
            }

            // Abandon stale partial bridge attempt after 5s
            if (bridge_cnt > 0 && bridge_first_ts > 0 && (now - bridge_first_ts) >= 5) {
                std::printf("[CARLIFE] Incomplete bridge (%d/7 channels), resetting\n", bridge_cnt);
                close_session_sockets();
                bridge_first_ts = 0;
            }

            // Secondary mode: direct outbound probe against active BMW wfd0 DHCP leases every 3s
            if (bridge_cnt == 0 && (now - last_direct_scan) >= 3) {
                last_direct_scan = now;
                std::vector<std::string> leases = collect_wfd_lease_ips();
                for (size_t i = 0; i < leases.size() && running; ++i) {
                    if (try_direct_connect(leases[i])) {
                        run_active_session("Direct wfd0 Outbound");
                        break;
                    }
                }
            }
        }
    }
};

CarlifeHuServer::CarlifeHuServer(const DaemonConfig& cfg, const CarlifeHuCallbacks& cbs)
    : impl_(new Impl(cfg, cbs)) {}

CarlifeHuServer::~CarlifeHuServer() {
    delete impl_;
}

bool CarlifeHuServer::start() {
    if (impl_->running) return true;
    impl_->running = true;

    // Pre-warm RSA-2048 keypair in background so 0x1006a replies in <1ms!
    if (pthread_create(&impl_->rsa_thread, nullptr, &Impl::rsa_warmup_entry, impl_) == 0) {
        impl_->rsa_thread_started = true;
    }

    if (pthread_create(&impl_->main_thread, nullptr, &Impl::main_loop_entry, impl_) != 0) {
        impl_->running = false;
        return false;
    }
    impl_->main_thread_started = true;
    return true;
}

void CarlifeHuServer::stop() {
    impl_->stop_all();
}

bool CarlifeHuServer::is_streaming() const {
    return impl_->session_active && impl_->handshake_done;
}

void CarlifeHuServer::set_stream_size(uint32_t w, uint32_t h) {
    if (w >= 320 && h >= 240 && w <= 8192 && h <= 8192) {
        impl_->stream_w = w;
        impl_->stream_h = h;
        std::printf("[CARLIFE-INPUT] Touch target stream size -> %ux%u (panel=%ux%u)\n",
                    w, h, impl_->panel_w, impl_->panel_h);
    }
}

bool CarlifeHuServer::send_hard_key(int android_keycode) {
    if (!impl_->session_active || android_keycode < 0) return false;
    std::vector<uint8_t> body;
    pb_u32(body, 1, static_cast<uint64_t>(android_keycode));
    bool enc = false;
    bool ok = impl_->send_touch_encrypted(kMsgHardKey, body, &enc);
    std::printf("[CARLIFE-INPUT] HardKey code=%d (0x68008 %s) -> %s\n",
                android_keycode, enc ? "AES" : "plain", ok ? "OK" : "FAIL");
    return ok;
}

bool CarlifeHuServer::send_touch_action(int motion_action, int panel_x0, int panel_y0,
                                        int panel_x1, int panel_y1) {
    if (!impl_->session_active) return false;
    int vx0 = impl_->map_x_to_stream(panel_x0);
    int vy0 = impl_->map_y_to_stream(panel_y0);
    std::vector<uint8_t> body;
    pb_u32(body, 1, static_cast<uint64_t>(motion_action >= 0 ? motion_action : 0));
    pb_u32(body, 2, static_cast<uint64_t>(vx0));
    pb_u32(body, 3, static_cast<uint64_t>(vy0));
    int vx1 = -1, vy1 = -1;
    if (panel_x1 >= 0 && panel_y1 >= 0) {
        vx1 = impl_->map_x_to_stream(panel_x1);
        vy1 = impl_->map_y_to_stream(panel_y1);
        pb_u32(body, 4, static_cast<uint64_t>(vx1));
        pb_u32(body, 5, static_cast<uint64_t>(vy1));
    }
    bool enc = false;
    bool ok = impl_->send_touch_encrypted(kMsgTouchAction, body, &enc);
    if ((motion_action & 0xff) != 2) {
        std::printf("[CARLIFE-INPUT] Touch action=0x%x panel=(%d,%d)->stream=(%d,%d)%s (%s) -> %s\n",
                    static_cast<unsigned>(motion_action), panel_x0, panel_y0, vx0, vy0,
                    (vx1 >= 0) ? " [2-finger]" : "",
                    enc ? "AES" : "plain", ok ? "OK" : "FAIL");
    } else if ((++impl_->touch_moves_logged % 30ULL) == 1ULL) {
        std::printf("[CARLIFE-INPUT] Touch MOVE #%llu stream=(%d,%d) (%s) -> %s\n",
                    static_cast<unsigned long long>(impl_->touch_moves_logged),
                    vx0, vy0, enc ? "AES" : "plain", ok ? "OK" : "FAIL");
    }
    return ok;
}

bool CarlifeHuServer::send_touch(int action, int panel_x, int panel_y) {
    // Map legacy 0=DOWN, 1=MOVE, 2=UP to Android MotionEvent 0=ACTION_DOWN, 2=ACTION_MOVE, 1=ACTION_UP
    int motion_action = (action == 0) ? 0 : ((action == 2) ? 1 : 2);
    return send_touch_action(motion_action, panel_x, panel_y, -1, -1);
}

bool CarlifeHuServer::trigger_voice_assistant(bool overlay_visible) {
    if (!impl_->session_active) return false;

    // 1) Send Baidu CarLife KEYCODE_VR_START (0x21 = 33) over AES-encrypted 0x68008 HardKey
    bool ok_key = send_hard_key(0x21);

    // 2) Also tap the OPPO Car+ Xiaobu / Breeno Voice Assistant Orb directly in stream coordinates
    //    when CarLife+ is visible on screen (widescreen dock: x=34, y=stream_h-84 -> (34,396) on 1280x480;
    //    narrow bottom dock: x=105, y=stream_h-24), guaranteeing 100% reliable wake-up!
    bool ok_tap = false;
    if (overlay_visible) {
        uint32_t sw = impl_->stream_w > 0 ? impl_->stream_w : 1280U;
        uint32_t sh = impl_->stream_h > 0 ? impl_->stream_h : 480U;
        int vx = (sw >= 1000U) ? 34 : 105;
        int vy = (sw >= 1000U) ? (static_cast<int>(sh) - 84) : (static_cast<int>(sh) - 24);
        if (vy < 16) vy = 16;

        const char* env_vx = std::getenv("CARLINK_VR_TAP_X");
        const char* env_vy = std::getenv("CARLINK_VR_TAP_Y");
        if (env_vx && *env_vx) vx = std::atoi(env_vx);
        if (env_vy && *env_vy) vy = std::atoi(env_vy);

        std::vector<uint8_t> down_pb, up_pb;
        pb_u32(down_pb, 1, 0); // ACTION_DOWN
        pb_u32(down_pb, 2, static_cast<uint64_t>(vx));
        pb_u32(down_pb, 3, static_cast<uint64_t>(vy));
        pb_u32(up_pb, 1, 1);   // ACTION_UP
        pb_u32(up_pb, 2, static_cast<uint64_t>(vx));
        pb_u32(up_pb, 3, static_cast<uint64_t>(vy));

        bool enc = false;
        bool d_ok = impl_->send_touch_encrypted(kMsgTouchAction, down_pb, &enc);
        ::usleep(45000);
        bool u_ok = impl_->send_touch_encrypted(kMsgTouchAction, up_pb, &enc);
        ok_tap = d_ok && u_ok;
        std::printf("[CARLIFE-VR] Woke OPPO Car+ Xiaobu Voice Assistant: HardKey(0x21)=%s + OrbTap(%d,%d %s)=%s\n",
                    ok_key ? "OK" : "FAIL", vx, vy, enc ? "AES" : "plain", ok_tap ? "OK" : "FAIL");
    } else {
        std::printf("[CARLIFE-VR] Woke Voice Assistant in background (CLKEY_VR_START 0x21 -> %s)\n",
                    ok_key ? "OK" : "FAIL");
    }
    return ok_key || ok_tap;
}

bool CarlifeHuServer::launch_dock_app(int console_slot, bool overlay_visible) {
    if (!impl_->session_active) return false;

    const bool is_media = (console_slot == 4);
    const bool is_map   = (console_slot == 5 || console_slot == 6);
    if (!is_media && !is_map) return false;

    // 1) Send Baidu CarLife official HardKey (0x08 MEDIA / 0x0A NAVI)
    bool ok_key = send_hard_key(is_media ? 0x08 : 0x0A);

    // 2) OPPO Car+ (com.oplus.ocar 17.x) ignores 0x08/0x0A over 0x68008, so also tap the left vertical
    //    dock icon directly in stream coordinates when visible (verified on 1280x480 OPPO Car+):
    //      Dock #1 (Map/Nav): (34, 136) -> ~28.3% height
    //      Dock #2 (Music / NetEase Cloud Music): (34, 195) -> ~40.6% height
    bool ok_tap = false;
    if (overlay_visible) {
        uint32_t sw = impl_->stream_w > 0 ? impl_->stream_w : 1280U;
        uint32_t sh = impl_->stream_h > 0 ? impl_->stream_h : 480U;
        int vx = 0;
        int vy = 0;
        if (sw >= 1000U) {
            vx = 34;
            vy = is_map ? static_cast<int>((sh * 136U) / 480U) : static_cast<int>((sh * 195U) / 480U);
        } else {
            // Narrow 800x480 bottom dock fallback
            vx = is_map ? static_cast<int>((sw * 28U) / 100U) : static_cast<int>((sw * 42U) / 100U);
            vy = static_cast<int>(sh) - 24;
        }
        const char* env_x = std::getenv(is_media ? "CARLINK_MEDIA_TAP_X" : "CARLINK_MAP_TAP_X");
        const char* env_y = std::getenv(is_media ? "CARLINK_MEDIA_TAP_Y" : "CARLINK_MAP_TAP_Y");
        if (env_x && *env_x) vx = std::atoi(env_x);
        if (env_y && *env_y) vy = std::atoi(env_y);
        if (vx < 8) vx = 8;
        if (vy < 8) vy = 8;

        std::vector<uint8_t> down_pb, up_pb;
        pb_u32(down_pb, 1, 0); // ACTION_DOWN
        pb_u32(down_pb, 2, static_cast<uint64_t>(vx));
        pb_u32(down_pb, 3, static_cast<uint64_t>(vy));
        pb_u32(up_pb, 1, 1);   // ACTION_UP
        pb_u32(up_pb, 2, static_cast<uint64_t>(vx));
        pb_u32(up_pb, 3, static_cast<uint64_t>(vy));

        bool enc = false;
        bool d_ok = impl_->send_touch_encrypted(kMsgTouchAction, down_pb, &enc);
        ::usleep(45000);
        bool u_ok = impl_->send_touch_encrypted(kMsgTouchAction, up_pb, &enc);
        ok_tap = d_ok && u_ok;
        std::printf("[CARLIFE-APP] Launch %s: HardKey(0x%02X)=%s + DockTap(%d,%d %s)=%s\n",
                    is_media ? "MEDIA" : "MAP/NAV",
                    is_media ? 0x08 : 0x0A, ok_key ? "OK" : "FAIL",
                    vx, vy, enc ? "AES" : "plain", ok_tap ? "OK" : "FAIL");
    }
    return ok_key || ok_tap;
}

bool CarlifeHuServer::send_vr_mic_pcm(const uint8_t* pcm_s16le, size_t byte_len) {
    if (!impl_->session_active || !pcm_s16le || byte_len == 0) return false;
    const uint8_t* wire_ptr = pcm_s16le;
    size_t wire_len         = byte_len;
    std::vector<uint8_t> enc_buf;
#ifdef CARLINK_USE_MBEDTLS
    pthread_mutex_lock(&impl_->crypto_mu);
    bool enc = impl_->cmd_encrypted && !impl_->aes_key.empty();
    std::vector<uint8_t> k = impl_->aes_key;
    pthread_mutex_unlock(&impl_->crypto_mu);
    if (enc && aes_ecb_pkcs5_encrypt(k, pcm_s16le, byte_len, enc_buf) && !enc_buf.empty()) {
        wire_ptr = enc_buf.data();
        wire_len = enc_buf.size();
    }
#endif
    return impl_->send_frame(CL_CH_VR, kMsgVrMicData, wire_ptr, wire_len);
}

bool CarlifeHuServer::send_car_speed(int32_t speed_kmh, uint64_t timestamp_ms) {
    if (!impl_->session_active || !impl_->handshake_done || !impl_->sensor_feed_enabled) return false;
    if (impl_->sock_fds[CL_CH_CMD] < 0) return false;
    if (speed_kmh < 0) speed_kmh = 0;
    std::vector<uint8_t> body;
    pb_u32(body, 1, static_cast<uint64_t>(speed_kmh));
    pb_u32(body, 2, timestamp_ms);
    bool enc = false;
    // Official Baidu CarLife: 0x0001800F (MSG_CMD_CAR_VELOCITY) belongs on CL_CH_CMD (channel 0x1)!
    bool ok = impl_->send_cmd_encrypted_quiet(kMsgCarVelocity, body, &enc);
    if (impl_->speed_tx_logged < 5U || (impl_->speed_tx_logged % 120U) == 0U) {
        std::printf("[CARLIFE-SENSOR] TX CMD 0x1800f Speed=%dkm/h (%s) -> %s\n",
                    speed_kmh, enc ? "AES" : "plain", ok ? "OK" : "FAIL");
    }
    ++impl_->speed_tx_logged;
    impl_->diag_last_speed = speed_kmh;
    impl_->write_sensor_shmem_snapshot(impl_->speed_tx_logged <= 2U);
    return ok;
}

bool CarlifeHuServer::send_car_gps(const CarlifeCarGpsData& gps) {
    if (!impl_->session_active || !impl_->handshake_done || !impl_->sensor_feed_enabled) return false;
    if (impl_->sock_fds[CL_CH_CMD] < 0) return false;

    // Official Baidu CarlifeCarGpsProto.proto (proto2): ALL 24 fields (1..24) are REQUIRED!
    // Omitting ANY required field causes Android protobuf-lite parseFrom() to throw
    // InvalidProtocolBufferException and silently drop the entire GPS packet!
    // Units verified from official Baidu GPSListenersMaker.java:
    //   latitude/longitude: deg * 1,000,000 (int32)
    //   height:             meters * 10 (0.1m, int32)
    //   speed:              m/s * 100 (cm/s, uint32 -> kmh * 1000 / 36)
    //   heading:            deg * 10 (0.1 deg, 0..3599, uint32)
    //   pdop:               horizontal accuracy_m * 10 (0.1m, e.g. 50 = 5.0m)
    uint32_t yr = gps.year, mo = gps.month, dy = gps.day;
    uint32_t hr = gps.hrs, mn = gps.min, sc = gps.sec;
    if (yr < 2000U) {
        std::time_t now_t = std::time(nullptr);
        struct tm utc;
        if (gmtime_r(&now_t, &utc) != nullptr) {
            yr = static_cast<uint32_t>(utc.tm_year + 1900);
            mo = static_cast<uint32_t>(utc.tm_mon + 1);
            dy = static_cast<uint32_t>(utc.tm_mday);
            hr = static_cast<uint32_t>(utc.tm_hour);
            mn = static_cast<uint32_t>(utc.tm_min);
            sc = static_cast<uint32_t>(utc.tm_sec);
        }
    }
    const uint32_t speed_cm_s = (gps.speed_kmh * 1000U + 18U) / 36U;
    const uint32_t heading_x10 = (gps.heading_deg % 360U) * 10U;
    const int32_t  height_dm = gps.height_m * 10;
    const uint32_t sats = (gps.sats_used > 0U) ? gps.sats_used : 8U;
    const uint32_t hdop = (gps.hdop_x10 > 0U) ? gps.hdop_x10 : 10U;
    const uint32_t vdop = (gps.vdop_x10 > 0U) ? gps.vdop_x10 : 10U;
    const uint64_t ts_ms = (gps.timestamp_ms > 0ULL)
        ? gps.timestamp_ms
        : (static_cast<uint64_t>(std::time(nullptr)) * 1000ULL);

    std::vector<uint8_t> body;
    pb_u32(body, 1,  1U);                       // required uint32 antennaState (1=OK)
    pb_u32(body, 2,  3U);                       // required uint32 signalQuality (good)
    pb_i32(body, 3,  gps.lat_e6);               // required int32  latitude  (deg * 1e6)
    pb_i32(body, 4,  gps.lon_e6);               // required int32  longitude (deg * 1e6)
    pb_i32(body, 5,  height_dm);                // required int32  height    (0.1 m)
    pb_u32(body, 6,  speed_cm_s);               // required uint32 speed     (0.01 m/s)
    pb_u32(body, 7,  heading_x10);              // required uint32 heading   (0.1 deg)
    pb_u32(body, 8,  yr);                       // required uint32 year
    pb_u32(body, 9,  mo);                       // required uint32 month
    pb_u32(body, 10, dy);                       // required uint32 day
    pb_u32(body, 11, hr);                       // required uint32 hrs
    pb_u32(body, 12, mn);                       // required uint32 min
    pb_u32(body, 13, sc);                       // required uint32 sec
    pb_u32(body, 14, gps.fix > 0U ? gps.fix : 1U); // required uint32 fix
    pb_u32(body, 15, hdop);                     // required uint32 hdop (0.1)
    pb_u32(body, 16, 50U);                      // required uint32 pdop (accuracy 5.0m in 0.1m)
    pb_u32(body, 17, vdop);                     // required uint32 vdop (0.1)
    pb_u32(body, 18, sats);                     // required uint32 satsUsed
    pb_u32(body, 19, sats);                     // required uint32 satsVisible
    pb_u32(body, 20, 0U);                       // required uint32 horPosError
    pb_u32(body, 21, 0U);                       // required uint32 vertPosError
    pb_i32(body, 22, 0);                        // required int32  northSpeed
    pb_i32(body, 23, 0);                        // required int32  eastSpeed
    pb_i32(body, 24, 0);                        // required int32  vertSpeed
    pb_u32(body, 25, ts_ms);                    // optional uint64 timeStamp (ms)

    bool enc = false;
    // Official Baidu CarLife: 0x00018010 (MSG_CMD_CAR_GPS) belongs on CL_CH_CMD (channel 0x1)!
    bool ok = impl_->send_cmd_encrypted_quiet(kMsgCarGps, body, &enc);
    if (impl_->gps_tx_logged < 5U || (impl_->gps_tx_logged % 60U) == 0U) {
        std::printf("[CARLIFE-SENSOR] TX CMD 0x18010 GPS=(%.6f,%.6f) alt=%dm spd=%ukm/h hdg=%u sats=%u (%s) -> %s\n",
                    gps.lat_e6 / 1000000.0, gps.lon_e6 / 1000000.0, gps.height_m,
                    gps.speed_kmh, gps.heading_deg, sats,
                    enc ? "AES" : "plain", ok ? "OK" : "FAIL");
    }
    ++impl_->gps_tx_logged;
    {
        char gb[128];
        std::snprintf(gb, sizeof(gb), "%.6f,%.6f alt=%dm spd=%ukm/h hdg=%u fix=%u sats=%u",
                      gps.lat_e6 / 1000000.0, gps.lon_e6 / 1000000.0, gps.height_m,
                      gps.speed_kmh, gps.heading_deg, gps.fix > 0U ? gps.fix : 1U, sats);
        impl_->diag_last_gps = gb;
        impl_->write_sensor_shmem_snapshot(impl_->gps_tx_logged <= 2U);
    }
    return ok;
}

bool CarlifeHuServer::send_car_gear(int32_t carlife_gear) {
    if (!impl_->session_active || !impl_->handshake_done || !impl_->sensor_feed_enabled) return false;
    if (impl_->sock_fds[CL_CH_CMD] < 0) return false;
    std::vector<uint8_t> body;
    pb_u32(body, 1, static_cast<uint64_t>(carlife_gear));
    bool enc = false;
    return impl_->send_cmd_encrypted_quiet(kMsgCarGear, body, &enc);
}

bool CarlifeHuServer::send_day_night_mode(bool is_night) {
    impl_->last_night_mode = is_night ? 1 : 0;
    if (!impl_->session_active || !impl_->handshake_done || !impl_->auto_day_night_enabled) return false;
    std::vector<uint8_t> tm;
    pb_u32(tm, 1, is_night ? 1U : 0U);
    return impl_->send_cmd_reply(kMsgThemeChange, tm, is_night ? "THEME_NIGHT(0x18078)" : "THEME_DAY(0x18078)");
}

void CarlifeHuServer::set_car_sensor_feed_enabled(bool enabled) {
    impl_->sensor_feed_enabled = enabled;
}

void CarlifeHuServer::set_auto_day_night_enabled(bool enabled) {
    impl_->auto_day_night_enabled = enabled;
}

bool CarlifeHuServer::self_test_crypto(std::string* out_report) {
#ifdef CARLINK_USE_MBEDTLS
    DaemonConfig dummy;
    std::memset(&dummy, 0, sizeof(dummy));
    CarlifeHuCallbacks cbs;
    Impl tester(dummy, cbs);
    if (!tester.ensure_rsa_keypair()) {
        if (out_report) *out_report = "RSA-2048 keygen failed";
        return false;
    }
    // Roundtrip AES-128-ECB PKCS5 test
    std::vector<uint8_t> key(16, 0x5A);
    const uint8_t msg[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1e};
    std::vector<uint8_t> enc, dec;
    bool ok = aes_ecb_pkcs5_encrypt(key, msg, sizeof(msg), enc) &&
              aes_ecb_pkcs5_decrypt(key, enc.data(), enc.size(), dec) &&
              dec.size() == sizeof(msg) && std::memcmp(dec.data(), msg, sizeof(msg)) == 0;
    if (out_report) {
        *out_report = ok
            ? ("RSA-2048 X.509(b64=" + std::to_string(tester.rsa_pub_b64.size()) + ") + AES-128-ECB/PKCS5 OK")
            : "AES-128-ECB roundtrip failed";
    }
    // Emit live CarLife+ Nav/Assist & 6WA diagnostic snapshots so App diagnostic button surfaces them automatically!
    const char* const diag_files[2] = {
        "/dev/shmem/nbt-carlink-nav-diag",
        "/dev/shmem/nbt-carlink-6wa-diag"
    };
    for (int fi = 0; fi < 2; ++fi) {
        FILE* df = std::fopen(diag_files[fi], "r");
        if (!df) continue;
        char line[320];
        while (std::fgets(line, sizeof(line), df) != nullptr) {
            size_t l = std::strlen(line);
            while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
            if (l > 0) {
                std::printf("CARLIFE_CRYPTO_DIAG: %s\n", line);
            }
        }
        std::fclose(df);
    }
    return ok;
#else
    if (out_report) *out_report = "Built without mbedTLS";
    return false;
#endif
}

} // namespace protocol
} // namespace carlink
