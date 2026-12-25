#include "bmw_input.hpp"
#include "bmw_6wa_hud.hpp"

#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <deque>
#include <vector>

namespace carlink {

namespace {

static const uint16_t    kBmwTouchUdpPort = 30567U;
static const char* const kTouchPeerPath   = "/var/opt/carlink/touch-peer";

// Baidu CarLife CommonParams 0x68008 (CarlifeCarHardKeyCode) keycode enum
// Live-verified on 2019 BMW F35 + OPPO Car+ 17.32.4 (com.baidu.carlife.oppo 8.9.1):
//   0x14 (20) = OK (confirm), 0x15 (21) = LEFT, 0x16 (22) = RIGHT,
//   0x17 (23) = UP,           0x18 (24) = DOWN,
//   0x0E (14) = BACK,         0x01 (1)  = HOME,
//   0x0F (15) = SEEK_SUB,     0x10 (16) = SEEK_ADD,
//   0x1F (31) = MEDIA_START,  0x20 (32) = MEDIA_STOP,
//   0x21 (33) = VR_START
enum CarLifeHardKeyCode {
    CLKEY_HOME        = 0x01,
    CLKEY_MEDIA       = 0x08,
    CLKEY_NAVI        = 0x0A,
    CLKEY_BACK        = 0x0E,
    CLKEY_SEEK_SUB    = 0x0F,
    CLKEY_SEEK_ADD    = 0x10,
    CLKEY_OK          = 0x14,
    CLKEY_MOVE_LEFT   = 0x15,
    CLKEY_MOVE_RIGHT  = 0x16,
    CLKEY_MOVE_UP     = 0x17,
    CLKEY_MOVE_DOWN   = 0x18,
    CLKEY_MEDIA_START = 0x1F,
    CLKEY_MEDIA_STOP  = 0x20,
    CLKEY_VR_START    = 0x21
};

// ============================================================================
// Part 1: BMW ID5/ID6 Touch PDU Reassembler & Parser (UDP :30567, 0xB0048002)
// ============================================================================
enum {
    kTouchMaxContacts = 5,
    kTouchHdrBytes    = 16,
    kTouchRecBytes    = 8,
    kTouchStreamRec   = 4,
    kTouchMaxRecs     = 32,
    kTouchMaxMsgs     = 4
};

struct TouchContact {
    int id;
    int state; // 1=down, 2=move, 3=up
    int x;
    int y;
    int size;
};

struct TouchMsg {
    uint8_t d[kTouchMaxRecs * 4];
    int     recs;
    uint8_t seq0;
    uint8_t seq1;
};

bool is_touch_pdu(const uint8_t* b, size_t n) {
    return b && n >= 4 && b[0] == 0xB0 && b[1] == 0x04 && b[2] == 0x80 && b[3] == 0x02;
}

bool has_touch_marker(const TouchMsg& m) {
    return m.recs > 3 && m.d[3 * 4 + 2] == 0x40;
}

bool is_non_touch_message(const TouchMsg& m) {
    if (has_touch_marker(m)) return false;
    const int base = kTouchStreamRec * 4;
    return (m.recs * 4 - base < 2) || (m.d[base + 1] == 0);
}

int parse_touch_stream(const TouchMsg& m, TouchContact* out, int max_out, int* declared) {
    if (declared) *declared = 0;
    const int base  = kTouchStreamRec * 4;
    const int avail = m.recs * 4 - base;
    if (avail < 2) return -1;
    const uint8_t* s = m.d + base;
    int count = s[1];
    if (declared) *declared = count;
    if (count > kTouchMaxContacts) count = kTouchMaxContacts;
    int k = 0;
    for (int c = 0; c < count && k < max_out; ++c) {
        const int i0 = 2 + 6 * c;
        if (i0 + 5 >= avail) break;
        TouchContact& t = out[k];
        t.x     = (static_cast<int>(s[i0]) << 8) | s[i0 + 1];
        t.y     = (static_cast<int>(s[i0 + 2]) << 8) | s[i0 + 3];
        t.size  = s[i0 + 4];
        t.state = (s[i0 + 5] >> 4) & 0x0F;
        t.id    = s[i0 + 5] & 0x0F;
        if (t.state < 1 || t.state > 3) continue;
        if (t.id < 0 || t.id >= kTouchMaxContacts) continue;
        ++k;
    }
    return k;
}

class TouchReassembler {
public:
    TouchReassembler() : open_(false), last_seq_(0) {
        cur_.recs = 0;
        cur_.seq0 = 0;
        cur_.seq1 = 0;
    }

    void reset() {
        open_     = false;
        last_seq_ = 0;
        cur_.recs = 0;
    }

    int feed(const uint8_t* buf, size_t n, TouchMsg* out, int max_msgs) {
        if (!buf || n < static_cast<size_t>(kTouchHdrBytes + kTouchRecBytes)) return -1;
        if (!is_touch_pdu(buf, n)) return -1;
        const uint32_t len = (static_cast<uint32_t>(buf[4]) << 24) |
                             (static_cast<uint32_t>(buf[5]) << 16) |
                             (static_cast<uint32_t>(buf[6]) << 8) |
                             static_cast<uint32_t>(buf[7]);
        if (len + 8U < n && len + 8U >= static_cast<uint32_t>(kTouchHdrBytes + kTouchRecBytes)) {
            n = len + 8U;
        }
        const size_t recs = (n - kTouchHdrBytes) / kTouchRecBytes;
        int done = 0;
        for (size_t r = 0; r < recs; ++r) {
            const uint8_t* rec = buf + kTouchHdrBytes + kTouchRecBytes * r;
            const uint8_t type = rec[1];
            if (rec[0] != 0x00 || (type & 0xC0U) != 0xC0U) {
                reset();
                return done > 0 ? done : -1;
            }
            const bool start = (type & 0x04U) != 0;
            const bool end   = (type & 0x02U) != 0;
            if (start) {
                open_     = true;
                cur_.recs = 0;
                cur_.seq0 = rec[3];
            } else if (!open_) {
                continue;
            } else if (rec[3] != static_cast<uint8_t>(last_seq_ + 1U)) {
                reset();
                continue;
            }
            last_seq_ = rec[3];
            if (cur_.recs >= kTouchMaxRecs) {
                reset();
                continue;
            }
            for (int i = 0; i < 4; ++i) {
                cur_.d[cur_.recs * 4 + i] = rec[4 + i];
            }
            ++cur_.recs;
            if (end) {
                cur_.seq1 = rec[3];
                if (out && done < max_msgs) {
                    out[done++] = cur_;
                }
                open_     = false;
                cur_.recs = 0;
            }
        }
        return done;
    }

private:
    TouchMsg cur_;
    bool     open_;
    uint8_t  last_seq_;
};

struct TouchPtr {
    int id;
    int x;
    int y;
};

struct TouchEventOut {
    int      action; // 0=DOWN, 1=UP, 2=MOVE, 5=POINTER_DOWN, 6=POINTER_UP
    int      index;
    int      n;
    TouchPtr p[kTouchMaxContacts];
};

void fill_active_pointers(TouchEventOut& e, const bool* active, const int* cx, const int* cy,
                          int ns, int which) {
    e.n      = 0;
    e.index  = 0;
    e.action = 2;
    for (int j = 0; j < ns && e.n < kTouchMaxContacts; ++j) {
        if (active[j]) {
            if (j == which) e.index = e.n;
            e.p[e.n].id = j;
            e.p[e.n].x  = cx[j];
            e.p[e.n].y  = cy[j];
            ++e.n;
        }
    }
}

void emit_finger_up(TouchEventOut& e, bool* active, int* cx, int* cy,
                    int ns, int k, int x, int y) {
    cx[k] = x;
    cy[k] = y;
    int cnt = 0;
    for (int j = 0; j < ns; ++j) {
        if (active[j]) ++cnt;
    }
    fill_active_pointers(e, active, cx, cy, ns, k);
    e.action  = (cnt <= 1) ? 1 : 6;
    active[k] = false;
}

int bind_touch_udp_port(uint16_t port) {
    int s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    int one = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
    ::setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(port);
    if (::bind(s, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(s);
        return -1;
    }
    return s;
}

bool parse_peer_addr(const char* txt, struct sockaddr_in* out) {
    if (!txt || !*txt || !out) return false;
    char ip[32];
    const char* colon = std::strchr(txt, ':');
    size_t len = colon ? static_cast<size_t>(colon - txt) : std::strlen(txt);
    if (len == 0 || len >= sizeof(ip)) return false;
    std::memcpy(ip, txt, len);
    ip[len] = '\0';
    std::memset(out, 0, sizeof(*out));
    out->sin_family = AF_INET;
    if (::inet_pton(AF_INET, ip, &out->sin_addr) != 1) return false;
    uint16_t port = colon ? static_cast<uint16_t>(std::strtoul(colon + 1, nullptr, 10)) : 30501U;
    out->sin_port = htons(port > 0 ? port : 30501U);
    return true;
}

bool load_cached_touch_peer(struct sockaddr_in* out) {
    static const char* const kCandidates[] = {
        kTouchPeerPath,
        "/var/opt/aa/touch-peer"
    };
    for (size_t i = 0; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
        FILE* fp = std::fopen(kCandidates[i], "r");
        if (!fp) continue;
        char line[64] = "";
        bool ok = std::fgets(line, sizeof(line), fp) != nullptr;
        std::fclose(fp);
        if (!ok) continue;
        size_t l = std::strlen(line);
        while (l > 0 && (line[l - 1] == '\r' || line[l - 1] == '\n' || line[l - 1] == ' ')) {
            line[--l] = '\0';
        }
        if (parse_peer_addr(line, out)) return true;
    }
    return false;
}

void save_cached_touch_peer(const struct sockaddr_in& peer) {
    ::mkdir(kRuntimeDir, 0755);
    FILE* fp = std::fopen(kTouchPeerPath, "w");
    if (!fp) return;
    char ip[32] = "";
    ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
    std::fprintf(fp, "%s:%u\n", ip, static_cast<unsigned>(ntohs(peer.sin_port)));
    std::fclose(fp);
}

int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

uint64_t mono_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

int read_live_knob_mode(int fallback_mode) {
    static time_t s_last_check = 0;
    static int    s_cached     = -1;
    time_t now = std::time(nullptr);
    if (s_cached >= 0 && (now - s_last_check) < 2) {
        return s_cached;
    }
    s_last_check = now;
    s_cached     = fallback_mode;
    FILE* fp = std::fopen(kDefaultConfig, "r");
    if (!fp) return s_cached;
    char line[160];
    while (std::fgets(line, sizeof(line), fp)) {
        const char* p = std::strstr(line, "knob_mode");
        if (!p) continue;
        const char* eq = std::strchr(p, '=');
        if (!eq) continue;
        s_cached = (std::atoi(eq + 1) != 0) ? 1 : 0;
        break;
    }
    std::fclose(fp);
    return s_cached;
}

// ============================================================================
// Part 2: Runtime-Loaded Colibry DSI Client for Observe-Only MOST 0xE5 / 0x15
// ============================================================================
typedef void (*FnConnCtor)(void*);
typedef int  (*FnConnAdd)(void*, void*);
typedef void (*FnConnStart)(void*);
typedef void (*FnCliCtor)(void*, const char*, const char*, int, int);
typedef void (*FnSetNotif)(void*, unsigned);
typedef void (*FnStreamCtor)(void*, void*, void*, int, unsigned, unsigned, unsigned,
                             const void*, const void*, int);
typedef void (*FnStreamWrite)(void*, const void*, unsigned);
typedef int  (*FnStreamSend)(void*, int);
typedef void (*FnStreamDtor)(void*);

struct ColibrySyms {
    void*         lib;
    FnConnCtor    conn_ctor;
    FnConnAdd     conn_add;
    FnConnStart   conn_start;
    FnCliCtor     cli_ctor;
    FnSetNotif    set_notif;
    FnStreamCtor  stream_ctor;
    FnStreamWrite stream_write;
    FnStreamSend  stream_send;
    FnStreamDtor  stream_dtor;
    void*         vtable;
    bool          loaded;
};

ColibrySyms     g_dsi_syms = {};
pthread_mutex_t g_dsi_mu   = PTHREAD_MUTEX_INITIALIZER;

bool ensure_colibry_loaded(std::string* out_err = nullptr) {
    pthread_mutex_lock(&g_dsi_mu);
    if (g_dsi_syms.loaded) {
        pthread_mutex_unlock(&g_dsi_mu);
        return true;
    }

    static const char* const kLibPaths[] = {
        "/opt/sys/lib/libsys_dsi_colibry.cpp-ne.so.8",
        "/fs/sda0/opt/sys/lib/libsys_dsi_colibry.cpp-ne.so.8",
        "libsys_dsi_colibry.cpp-ne.so.8"
    };
    void* lib = nullptr;
    for (size_t i = 0; i < sizeof(kLibPaths) / sizeof(kLibPaths[0]); ++i) {
        lib = ::dlopen(kLibPaths[i], RTLD_NOW | RTLD_GLOBAL);
        if (lib) break;
    }
    if (!lib) {
        if (out_err) *out_err = "libsys_dsi_colibry.cpp-ne.so.8 not found";
        pthread_mutex_unlock(&g_dsi_mu);
        return false;
    }

    g_dsi_syms.lib          = lib;
    g_dsi_syms.conn_ctor    = reinterpret_cast<FnConnCtor>(::dlsym(lib, "_ZN14CDSIConnectionC1Ev"));
    g_dsi_syms.conn_add     = reinterpret_cast<FnConnAdd>(::dlsym(lib, "_ZN14CDSIConnection3addER10CDSIClient"));
    g_dsi_syms.conn_start   = reinterpret_cast<FnConnStart>(::dlsym(lib, "_ZN14CDSIConnection5startEv"));
    g_dsi_syms.cli_ctor     = reinterpret_cast<FnCliCtor>(::dlsym(lib, "_ZN10CDSIClientC1EPKcS1_ii"));
    g_dsi_syms.set_notif    = reinterpret_cast<FnSetNotif>(::dlsym(lib, "_ZN10CDSIClient15setNotificationEj"));
    g_dsi_syms.stream_ctor  = reinterpret_cast<FnStreamCtor>(::dlsym(
        lib, "_ZN11CDSIOStreamC1ER11CDSIChannelP13CDSITCPSocketiN3DSI11RequestTypeENS4_7CommandEjRK8SPartyIDS9_i"));
    g_dsi_syms.stream_write = reinterpret_cast<FnStreamWrite>(::dlsym(lib, "_ZN11CDSIOStream5writeEPKvj"));
    g_dsi_syms.stream_send  = reinterpret_cast<FnStreamSend>(::dlsym(lib, "_ZN11CDSIOStream4sendEi"));
    g_dsi_syms.stream_dtor  = reinterpret_cast<FnStreamDtor>(::dlsym(lib, "_ZN11CDSIOStreamD1Ev"));
    g_dsi_syms.vtable       = ::dlsym(lib, "_ZTV10CDSIClient");

    if (!g_dsi_syms.conn_ctor || !g_dsi_syms.conn_add || !g_dsi_syms.conn_start ||
        !g_dsi_syms.cli_ctor || !g_dsi_syms.set_notif || !g_dsi_syms.stream_ctor ||
        !g_dsi_syms.stream_write || !g_dsi_syms.stream_send || !g_dsi_syms.stream_dtor ||
        !g_dsi_syms.vtable) {
        if (out_err) *out_err = "Required CDSIClient/CDSIConnection symbols missing";
        std::memset(&g_dsi_syms, 0, sizeof(g_dsi_syms));
        pthread_mutex_unlock(&g_dsi_mu);
        return false;
    }

    g_dsi_syms.loaded = true;
    pthread_mutex_unlock(&g_dsi_mu);
    return true;
}

uint16_t rd_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void put_le32(std::vector<uint8_t>& v, uint32_t x) {
    while ((v.size() % 4U) != 0U) v.push_back(0);
    v.push_back(static_cast<uint8_t>(x & 0xffU));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xffU));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xffU));
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xffU));
}

void put_le16(std::vector<uint8_t>& v, uint16_t x) {
    while ((v.size() % 2U) != 0U) v.push_back(0);
    v.push_back(static_cast<uint8_t>(x & 0xffU));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xffU));
}

void put_dsi_string(std::vector<uint8_t>& v, const char* s) {
    uint32_t n = static_cast<uint32_t>(std::strlen(s)) + 1U;
    put_le32(v, n);
    v.insert(v.end(), reinterpret_cast<const uint8_t*>(s), reinterpret_cast<const uint8_t*>(s) + n);
    while ((v.size() % 4U) != 0U) v.push_back(0);
}

// MOSTSubSystem.DSYSMOSTServer 4.5 protocol IDs (observe inputs + HUDTerminal FB 82/00 drawing)
static const uint32_t kReqRegisterDevCtrls = 0x1U;
static const uint32_t kReqProcessMessage   = 0x2U;
static const uint32_t kReqRegisterClient   = 0xFU;
static const uint32_t kInfoClientResponse  = 0x80000000U;
static const uint32_t kInfoMessage         = 0x80000001U;
static const uint32_t kAttrCommState       = 0xC0000000U;
static const uint32_t kAttrRegistry        = 0xC0000001U;
static const uint32_t kClientSubscriptions[] = {
    0xC0000002U, 0xC0000003U, 0xC0000001U, 0x80000001U, 0x80000002U,
    0x80000003U, 0x80000004U, 0x80000005U, 0x80000006U, 0x80000007U
};

int tilt_clock_to_dpad(unsigned dir) {
    if (dir == 0 || dir > 12) return 0;
    if (dir == 12 || dir <= 2) return CLKEY_MOVE_UP;
    if (dir <= 5) return CLKEY_MOVE_RIGHT;
    if (dir <= 8) return CLKEY_MOVE_DOWN;
    return CLKEY_MOVE_LEFT;
}

int ccs_bitmask_to_dpad(unsigned dir) {
    switch (dir) {
        case 1: return CLKEY_MOVE_UP;
        case 2: return CLKEY_MOVE_RIGHT;
        case 4: return CLKEY_MOVE_DOWN;
        case 8: return CLKEY_MOVE_LEFT;
        default: return 0;
    }
}

} // namespace

struct BmwInputManager::Impl {
    DaemonConfig      cfg;
    bool              has_touchscreen;
    BmwInputCallbacks cbs;

    volatile bool     running;
    pthread_t         touch_thread;
    bool              touch_thread_started;

    // Colibry DSI MOST client state
    void*             dsi_conn;
    char*             dsi_cli;
    void**            dsi_vtbl;
    volatile bool     dsi_attached;
    int               most_stage;
    uint32_t          most_client_id;
    uint16_t          most_self_addr;
    pthread_mutex_t   dsi_send_mu;

    // BMW F-series 6WA half-LCD instrument cluster HUDTerminal (MOST FB 82/00) state
    pthread_mutex_t   hud_mu;
    uint16_t          hud_host_addr;         // Ring node hosting 82/00 (0x0100..0x0FFF), 0 if none
    uint32_t          hud_tag_seq;
    bool              hud_factory_nav;       // True while BMW factory navigation is using 82/00
    uint64_t          hud_factory_last_ms;
    bool              hud_panel_on;
    uint16_t          hud_visible_buf;       // 5 or 6 (6 is visible at rest)
    int               hud_canvas_w;
    int               hud_canvas_h;
    bool              hud_size_queried;
    bool              hud_allow_unicode;      // Auto-falls back to ASCII if 6WA rejects CJK text on h2
    bool              hud_allow_unicode_dist; // Auto-falls back to ASCII if 6WA rejects CJK on h3
    bool              hud_dist_visible;       // Tracks visibility of giant h3/h4 (hidden in cruise so 续xxxkm uses small h2!)
    bool              hud_buf_clean[2];       // Tracks whether BufA(h5)/BufB(h6) is already cleared (skips redundant RemoveAllItems)
    char              hud_last_err[96];       // Last KOMBI ErrorAck summary for diagnostic snapshot
    uint64_t          hud_last_scene_sig;     // Deduplicates polygon redraws when vector graphics unchanged
    std::string       hud_last_dist_num;
    std::string       hud_last_dist_unit;
    std::string       hud_last_street;
    bool              hud_enabled;           // Live setting: hud_6wa_enable
    bool              hud_streaming;         // True while CarLife+ connected (enables Cruise Mode!)
    bool              hud_nav_active;        // Mode 1: active TBT route (0x10030)
    int32_t           hud_nav_turn;
    int32_t           hud_nav_dist_m;
    int32_t           hud_nav_total_m;       // Remaining route distance (meters, field 4)
    int32_t           hud_nav_time_s;        // Remaining route time (seconds, field 7)
    std::string       hud_nav_road;
    uint64_t          hud_nav_ms;
    bool              hud_assist_active;     // Mode 2 / badge: speed camera / limit (0x10047)
    int32_t           hud_assist_type;
    int32_t           hud_assist_speed;
    int32_t           hud_assist_dist_m;
    uint64_t          hud_assist_ms;
    int               hud_fuel_pct;          // -1=unknown, 0..100 from BMW CDS sensors.fuel
    int               hud_fuel_range_km;     // -1=unknown, km from BMW CDS sensors.fuel
    int               hud_battery_pct;       // -1=unknown, 0..100 from BMW CDS sensors.battery
    int               hud_altitude_m;        // -99999=unknown, meters from MOST CD/01 0x203 or 52/00 0x440
    int               hud_ext_temp_x10;      // -9999=unknown, tenths of deg C (MOST 71/00 0x256 or CDS sensors.temperatureExterior)
    int               hud_car_speed_kmh;     // Latest MOST 05/00 fkt 0x621 speed (km/h)
    uint64_t          hud_speed_redraw_ms;   // Rate-limit cruise speedometer MOST redraws (>= 450ms)
    bool              hud_dirty;             // Deferred refresh waiting for current MOST frame to finish
    uint64_t          hud_last_frame_ms;     // Timestamp when last vector frame was enqueued
    struct RecentHudCall {
        uint16_t fkt;
        uint16_t handle;
        uint64_t ms;
    };
    struct QueuedHudCall {
        uint16_t             fkt;
        std::vector<uint8_t> payload;
        bool                 after_replies; // Barrier: wait until hud_in_flight is empty (F30 panelBeforeText)
    };
    struct InFlightHudCall {
        uint16_t fkt;
        uint16_t handle;
        uint64_t sent_ms;
    };
    RecentHudCall                  hud_recent[64];
    int                            hud_recent_idx;
    std::deque<QueuedHudCall>      hud_queue;
    std::vector<InFlightHudCall>   hud_in_flight;
    uint32_t                       hud_acks_logged;
    uint32_t                       hud_errs_logged;

    // Live runtime flags & MOST shark-fin GPS / Speed / Gear telemetry state
    volatile bool     rvc_auto_yield_enabled;
    volatile bool     car_sensor_feed_enabled;
    uint64_t          last_speed_emit_ms;
    int32_t           last_speed_emitted_kmh;
    int32_t           last_carlife_gear;
    uint32_t          gps_sats_used;
    int               gps_ext_heading_deg;
    uint8_t           gps_last_sec;
    uint64_t          gps_last_emit_ms;

    // CCS35up & CCS rotary / button state
    int               ccs35_inst; // auto-latched front controller instance (e.g. 0x03, 0x10, 0x05)
    int               last_pos;
    int               tilt_key;
    bool              push_down;
    bool              slot_down[7]; // 0=MENU, 1=BACK, 2=OPTIONS, 3=COM, 4=MEDIA, 5=NAV, 6=MAP

    int               ccs_last_pos;
    int               ccs_tilt_key;
    bool              ccs_push_down;
    bool              ccs_slot_down[7];

    // MFL steering-wheel skip, thumb-wheel, Dial/cluster-list guard, & PTT voice button state
    bool              mfl_next_down;
    bool              mfl_prev_down;
    bool              mfl_media_paused;
    bool              car_muted;
    bool              ptt_down;
    bool              ptt_fired;
    uint64_t          ptt_down_ms;
    uint8_t           wheel_last_val;
    uint64_t          wheel_skip_ms;
    uint64_t          mfl_cluster_list_until_ms; // Suspend thumb-wheel skip while cluster Call History / list is open
    uint64_t          last_mute_toggle_ms;       // Deduplicate 0x20 AudioMaster Mute vs 0x15/0C knob press
    uint64_t          media_toggle_override_until_ms; // Short hold after our own toggle before PCM catches up
    bool              media_toggle_target_paused;

    // AudioMaster (0x20 / 0x0C08) amplifier volume deduplication state
    int               last_vol_level;
    int               last_vol_max;
    int               last_vol_min;
    uint64_t          last_vol_ms;

    // Vehicle Reverse-gear / PDC camera safety preemption state (MOST FBlock 0x05 fkt 0x228/0x621)
    bool              in_reverse_gear;
    bool              rvc_yielded;
    uint64_t          rvc_left_rev_ms;

    // Virtual cursor coordinates (used when knob_mode == 1 in Settings)
    int               cursor_x;
    int               cursor_y;

    static Impl*      s_active_instance;

    Impl(const DaemonConfig& c, bool touch, const BmwInputCallbacks& cb)
        : cfg(c),
          has_touchscreen(touch),
          cbs(cb),
          running(false),
          touch_thread_started(false),
          dsi_conn(nullptr),
          dsi_cli(nullptr),
          dsi_vtbl(nullptr),
          dsi_attached(false),
          most_stage(0),
          most_client_id(0xffffffffU),
          most_self_addr(0),
          hud_host_addr(0),
          hud_tag_seq(1),
          hud_factory_nav(false),
          hud_factory_last_ms(0),
          hud_panel_on(false),
          hud_visible_buf(hud6wa::kHandleBufB),
          hud_canvas_w(126),
          hud_canvas_h(77),
          hud_size_queried(false),
          hud_allow_unicode(true),
          hud_allow_unicode_dist(true),
          hud_dist_visible(false),
          hud_last_scene_sig(0),
          hud_enabled(c.hud_6wa_enable != 0),
          hud_streaming(false),
          hud_nav_active(false),
          hud_nav_turn(1),
          hud_nav_dist_m(0),
          hud_nav_total_m(0),
          hud_nav_time_s(0),
          hud_nav_ms(0),
          hud_assist_active(false),
          hud_assist_type(0),
          hud_assist_speed(0),
          hud_assist_dist_m(0),
          hud_assist_ms(0),
          hud_fuel_pct(-1),
          hud_fuel_range_km(-1),
          hud_battery_pct(-1),
          hud_altitude_m(-99999),
          hud_ext_temp_x10(-9999),
          hud_car_speed_kmh(-1),
          hud_speed_redraw_ms(0),
          hud_dirty(false),
          hud_last_frame_ms(0),
          hud_recent_idx(0),
          hud_acks_logged(0),
          hud_errs_logged(0),
          rvc_auto_yield_enabled(c.rvc_auto_yield != 0),
          car_sensor_feed_enabled(c.car_gps_speed_feed != 0),
          last_speed_emit_ms(0),
          last_speed_emitted_kmh(-1),
          last_carlife_gear(-1),
          gps_sats_used(0),
          gps_ext_heading_deg(-1),
          gps_last_sec(255),
          gps_last_emit_ms(0),
          ccs35_inst(-1),
          last_pos(-1),
          tilt_key(0),
          push_down(false),
          ccs_last_pos(-1),
          ccs_tilt_key(0),
          ccs_push_down(false),
          mfl_next_down(false),
          mfl_prev_down(false),
          mfl_media_paused(false),
          car_muted(false),
          ptt_down(false),
          ptt_fired(false),
          ptt_down_ms(0),
          wheel_last_val(0x7FU),
          wheel_skip_ms(0),
          mfl_cluster_list_until_ms(0),
          last_mute_toggle_ms(0),
          media_toggle_override_until_ms(0),
          media_toggle_target_paused(false),
          last_vol_level(-1),
          last_vol_max(-1),
          last_vol_min(-1),
          last_vol_ms(0),
          in_reverse_gear(false),
          rvc_yielded(false),
          rvc_left_rev_ms(0),
          cursor_x(static_cast<int>((c.width > 0 ? c.width : 1280) / 2)),
          cursor_y(static_cast<int>((c.height > 0 ? c.height : 480) / 2)) {
        std::memset(slot_down, 0, sizeof(slot_down));
        std::memset(ccs_slot_down, 0, sizeof(ccs_slot_down));
        std::memset(hud_recent, 0, sizeof(hud_recent));
        hud_buf_clean[0] = false;
        hud_buf_clean[1] = false;
        hud_last_err[0]  = '\0';
        pthread_mutex_init(&dsi_send_mu, nullptr);
        pthread_mutex_init(&hud_mu, nullptr);
    }

    ~Impl() {
        pthread_mutex_destroy(&hud_mu);
        pthread_mutex_destroy(&dsi_send_mu);
    }

    void reset_decoder_state() {
        last_pos      = -1;
        tilt_key      = 0;
        push_down     = false;
        ccs_last_pos  = -1;
        ccs_tilt_key  = 0;
        ccs_push_down = false;
        mfl_next_down             = false;
        mfl_prev_down             = false;
        mfl_media_paused          = false;
        car_muted                 = false;
        ptt_down                  = false;
        ptt_fired                 = false;
        wheel_last_val            = 0x7FU;
        wheel_skip_ms             = 0;
        mfl_cluster_list_until_ms = 0;
        last_mute_toggle_ms       = 0;
        last_vol_level    = -1;
        std::memset(slot_down, 0, sizeof(slot_down));
        std::memset(ccs_slot_down, 0, sizeof(ccs_slot_down));
    }

    // ---- Touch Thread (UDP :30567) ----
    static void* touch_thread_entry(void* arg) {
        static_cast<Impl*>(arg)->touch_loop();
        return nullptr;
    }

    void dispatch_touch_event(const TouchEventOut& e) {
        if (!cbs.on_touch_action || e.n <= 0) return;
        if (e.action == 0) {
            // ACTION_DOWN (1st finger)
            cbs.on_touch_action(0, e.p[0].x, e.p[0].y, -1, -1);
        } else if (e.action == 1) {
            // ACTION_UP (last finger)
            cbs.on_touch_action(1, e.p[0].x, e.p[0].y, -1, -1);
        } else if (e.action == 2) {
            // ACTION_MOVE (1 or 2 fingers)
            if (e.n >= 2) {
                cbs.on_touch_action(2, e.p[0].x, e.p[0].y, e.p[1].x, e.p[1].y);
            } else {
                cbs.on_touch_action(2, e.p[0].x, e.p[0].y, -1, -1);
            }
        } else if (e.action == 5 && e.n >= 2) {
            // ACTION_POINTER_DOWN (2nd finger)
            int idx = (e.index == 0) ? 0 : 1;
            cbs.on_touch_action(5 | (idx << 8), e.p[0].x, e.p[0].y, e.p[1].x, e.p[1].y);
        } else if (e.action == 6 && e.n >= 2) {
            // ACTION_POINTER_UP (one of 2 fingers lifted)
            int idx = (e.index == 0) ? 0 : 1;
            cbs.on_touch_action(6 | (idx << 8), e.p[0].x, e.p[0].y, e.p[1].x, e.p[1].y);
        }
    }

    void touch_loop() {
        int sock = -1;
        int bind_fails = 0;
        const int max_x = static_cast<int>(cfg.width > 0 ? cfg.width : 1280) - 1;
        const int max_y = static_cast<int>(cfg.height > 0 ? cfg.height : 480) - 1;

        bool active[kTouchMaxContacts];
        bool need_down[kTouchMaxContacts];
        int  cx[kTouchMaxContacts];
        int  cy[kTouchMaxContacts];
        for (int j = 0; j < kTouchMaxContacts; ++j) {
            active[j] = need_down[j] = false;
            cx[j] = cy[j] = 0;
        }

        TouchReassembler reasm;
        bool    have_msg  = false;
        uint8_t prev_seq0 = 0;
        uint8_t prev_seq1 = 0;
        bool    first_logged = false;

        struct sockaddr_in peer;
        bool have_peer = load_cached_touch_peer(&peer);
        if (have_peer) {
            char ip[32] = "";
            ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
            std::printf("[BMW-TOUCH] Loaded cached touch controller peer %s:%u\n",
                        ip, static_cast<unsigned>(ntohs(peer.sin_port)));
        }

        struct timeval last_frame;
        ::gettimeofday(&last_frame, nullptr);

        while (running) {
            check_ptt_hold_tick();
            const bool want = cbs.is_overlay_visible && cbs.is_overlay_visible();
            if (!want && sock >= 0) {
                ::close(sock);
                sock = -1;
                for (int j = 0; j < kTouchMaxContacts; ++j) {
                    active[j] = need_down[j] = false;
                }
                reasm.reset();
                have_msg = false;
                std::printf("[BMW-TOUCH] Released UDP %u -> native BMW iDrive gets touch\n", kBmwTouchUdpPort);
            }
            if (want && sock < 0) {
                sock = bind_touch_udp_port(kBmwTouchUdpPort);
                if (sock < 0) {
                    if (++bind_fails <= 5) {
                        std::fprintf(stderr, "[BMW-TOUCH] bind UDP %u failed: %s\n",
                                     kBmwTouchUdpPort, std::strerror(errno));
                    }
                    ::usleep(200000);
                    continue;
                }
                bind_fails = 0;
                ::gettimeofday(&last_frame, nullptr);
                std::printf("[BMW-TOUCH] Acquired UDP %u -> forwarding ID6 multi-touch to CarLife+ (0..%d x 0..%d)\n",
                            kBmwTouchUdpPort, max_x, max_y);
                if (have_peer) {
                    ::connect(sock, reinterpret_cast<const struct sockaddr*>(&peer), sizeof(peer));
                }
            }
            if (sock < 0) {
                ::usleep(80000);
                continue;
            }

            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(sock, &rfds);
            struct timeval tv;
            tv.tv_sec  = 0;
            tv.tv_usec = 80000;
            int sr = ::select(sock + 1, &rfds, nullptr, nullptr, &tv);
            if (sr < 0) {
                if (errno == EINTR) continue;
                ::usleep(80000);
                continue;
            }

            TouchEventOut evs[16];
            int ne = 0;

            struct timeval now;
            ::gettimeofday(&now, nullptr);
            {
                long gap_ms = (now.tv_sec - last_frame.tv_sec) * 1000L +
                              (now.tv_usec - last_frame.tv_usec) / 1000L;
                int cnt = 0;
                for (int j = 0; j < kTouchMaxContacts; ++j) {
                    if (active[j]) ++cnt;
                }
                if (cnt > 0 && gap_ms >= 400L) {
                    for (int k = 0; k < kTouchMaxContacts && ne < 16; ++k) {
                        if (active[k]) {
                            emit_finger_up(evs[ne++], active, cx, cy, kTouchMaxContacts, k, cx[k], cy[k]);
                            need_down[k] = true;
                        }
                    }
                }
            }

            if (sr > 0) {
                uint8_t buf[2048];
                struct sockaddr_in src;
                socklen_t sl = sizeof(src);
                std::memset(&src, 0, sizeof(src));
                ssize_t n = ::recvfrom(sock, buf, sizeof(buf), 0,
                                       reinterpret_cast<struct sockaddr*>(&src), &sl);
                if (n > 0 && is_touch_pdu(buf, static_cast<size_t>(n))) {
                    if (!have_peer && src.sin_family == AF_INET && src.sin_addr.s_addr != 0) {
                        peer      = src;
                        have_peer = true;
                        if (::connect(sock, reinterpret_cast<const struct sockaddr*>(&peer), sizeof(peer)) == 0) {
                            save_cached_touch_peer(peer);
                            char ip[32] = "";
                            ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
                            std::printf("[BMW-TOUCH] Connected UDP socket to touch controller %s:%u (gestures stay on iDrive)\n",
                                        ip, static_cast<unsigned>(ntohs(peer.sin_port)));
                        }
                    }

                    TouchMsg msgs[kTouchMaxMsgs];
                    const int nm = reasm.feed(buf, static_cast<size_t>(n), msgs, kTouchMaxMsgs);
                    if (nm > 0 && !first_logged) {
                        first_logged = true;
                        std::printf("[BMW-TOUCH] First touch PDU received (%d bytes, %s)\n",
                                    static_cast<int>(n),
                                    (n == 112) ? "single-datagram 12-record frame" : "split-datagram frame");
                    }

                    for (int mi = 0; mi < nm; ++mi) {
                        if (have_msg && msgs[mi].seq0 == prev_seq0) continue;
                        const bool contiguous = have_msg &&
                                                msgs[mi].seq0 == static_cast<uint8_t>(prev_seq1 + 1U);
                        have_msg  = true;
                        prev_seq0 = msgs[mi].seq0;
                        prev_seq1 = msgs[mi].seq1;

                        TouchContact c[kTouchMaxContacts];
                        int declared = 0;
                        const int nc = parse_touch_stream(msgs[mi], c, kTouchMaxContacts, &declared);
                        if (nc < 0 || is_non_touch_message(msgs[mi])) continue;

                        last_frame = now;

                        int  nx[kTouchMaxContacts], ny[kTouchMaxContacts], st[kTouchMaxContacts];
                        bool seen[kTouchMaxContacts];
                        for (int j = 0; j < kTouchMaxContacts; ++j) {
                            st[j]   = 0;
                            seen[j] = false;
                            nx[j]   = cx[j];
                            ny[j]   = cy[j];
                        }
                        for (int k = 0; k < nc; ++k) {
                            const int id = c[k].id;
                            seen[id] = true;
                            st[id]   = c[k].state;
                            nx[id]   = clamp_int(c[k].x, 0, max_x);
                            ny[id]   = clamp_int(c[k].y, 0, max_y);
                        }

                        for (int k = 0; k < kTouchMaxContacts; ++k) {
                            if (seen[k] && st[k] == 1 && active[k] && contiguous) {
                                st[k] = 2;
                            }
                            if (seen[k] && st[k] != 2) {
                                need_down[k] = false;
                            }
                        }
                        for (int k = 0; k < kTouchMaxContacts && ne < 16; ++k) {
                            if (active[k] && (!seen[k] || st[k] == 1)) {
                                emit_finger_up(evs[ne++], active, cx, cy, kTouchMaxContacts, k, cx[k], cy[k]);
                                if (!seen[k]) need_down[k] = true;
                            }
                        }
                        for (int k = 0; k < kTouchMaxContacts && ne < 16; ++k) {
                            if (seen[k] && st[k] == 2 && !active[k] && need_down[k] && contiguous) {
                                continue;
                            }
                            if (seen[k] && (st[k] == 1 || (st[k] == 2 && !active[k]))) {
                                int before = 0;
                                for (int j = 0; j < kTouchMaxContacts; ++j) {
                                    if (active[j]) ++before;
                                }
                                active[k]    = true;
                                need_down[k] = false;
                                cx[k]        = nx[k];
                                cy[k]        = ny[k];
                                TouchEventOut& e = evs[ne++];
                                fill_active_pointers(e, active, cx, cy, kTouchMaxContacts, k);
                                e.action = (before == 0) ? 0 : 5;
                            }
                        }
                        bool moved = false;
                        for (int k = 0; k < kTouchMaxContacts; ++k) {
                            if (seen[k] && st[k] == 2 && active[k] && (nx[k] != cx[k] || ny[k] != cy[k])) {
                                cx[k] = nx[k];
                                cy[k] = ny[k];
                                moved = true;
                            }
                        }
                        if (moved && ne < 16) {
                            TouchEventOut& e = evs[ne++];
                            fill_active_pointers(e, active, cx, cy, kTouchMaxContacts, -1);
                            e.action = 2;
                        }
                        for (int k = 0; k < kTouchMaxContacts && ne < 16; ++k) {
                            if (seen[k] && st[k] == 3 && active[k]) {
                                emit_finger_up(evs[ne++], active, cx, cy, kTouchMaxContacts, k, nx[k], ny[k]);
                            }
                        }
                    }
                }
            }

            for (int i = 0; i < ne; ++i) {
                dispatch_touch_event(evs[i]);
            }
        }

        if (sock >= 0) {
            ::close(sock);
        }
    }

    // ---- Colibry DSI MOST Observer (0xE5 iDrive Knob + 0x15 MFL Steering Wheel) ----
    bool dsi_send_request(uint32_t req_id, const std::vector<uint8_t>& payload) {
        if (!dsi_cli || !dsi_attached || !g_dsi_syms.loaded) return false;
        pthread_mutex_lock(&dsi_send_mu);
        uint64_t stream_storage[(0xBC + 64) / 8 + 1];
        char* stream = reinterpret_cast<char*>(stream_storage);
        std::memset(stream_storage, 0, sizeof(stream_storage));
        void* chan  = dsi_cli + 0x130;
        void* tcp   = dsi_cli + 0x138;
        int ipc_fd  = *reinterpret_cast<int*>(dsi_cli + 0x140);
        g_dsi_syms.stream_ctor(stream, chan, tcp, ipc_fd, 0x100U, 7U, req_id,
                               dsi_cli + 0x110, dsi_cli + 0x118, 0);
        if (!payload.empty()) {
            g_dsi_syms.stream_write(stream, payload.data(), static_cast<unsigned>(payload.size()));
        }
        int rc = g_dsi_syms.stream_send(stream, -1);
        g_dsi_syms.stream_dtor(stream);
        pthread_mutex_unlock(&dsi_send_mu);
        return rc == 0;
    }

    void dsi_set_notification(uint32_t attr) {
        if (!dsi_cli || !dsi_attached || !g_dsi_syms.loaded) return;
        pthread_mutex_lock(&dsi_send_mu);
        g_dsi_syms.set_notif(dsi_cli, attr);
        pthread_mutex_unlock(&dsi_send_mu);
    }

    static void* dsi_thread_entry(void* arg) {
        Impl* self = static_cast<Impl*>(arg);
        if (self->dsi_conn && g_dsi_syms.conn_start) {
            g_dsi_syms.conn_start(self->dsi_conn);
        }
        return nullptr;
    }

    static void on_dsi_attached_tramp(void* /*cli*/) {
        Impl* self = s_active_instance;
        if (!self) return;
        self->dsi_attached = true;
        self->most_stage   = 1;
        self->reset_decoder_state();
        std::printf("[BMW-MOST] Attached to MOSTSubSystem.DSYSMOSTServer 4.5 (observe-only)\n");
        std::vector<uint8_t> reg_name;
        put_dsi_string(reg_name, "NbtCarlink");
        self->dsi_send_request(kReqRegisterClient, reg_name);
        for (size_t i = 0; i < sizeof(kClientSubscriptions) / sizeof(kClientSubscriptions[0]); ++i) {
            self->dsi_set_notification(kClientSubscriptions[i]);
        }
    }

    static void on_dsi_detached_tramp(void* /*cli*/) {
        Impl* self = s_active_instance;
        if (!self) return;
        self->dsi_attached   = false;
        self->most_stage     = 0;
        self->most_client_id = 0xffffffffU;
        self->most_self_addr = 0;
        pthread_mutex_lock(&self->hud_mu);
        self->hud_host_addr      = 0;
        self->hud_panel_on       = false;
        self->hud_size_queried   = false;
        self->hud_last_scene_sig = 0;
        self->hud_queue.clear();
        self->hud_in_flight.clear();
        pthread_mutex_unlock(&self->hud_mu);
        self->reset_decoder_state();
        std::printf("[BMW-MOST] Detached from DSYSMOSTServer\n");
    }

    static void on_dsi_data_tramp(void* /*cli*/, void* istream) {
        Impl* self = s_active_instance;
        if (!self || !istream || !self->running) return;
        const char* s     = static_cast<const char*>(istream);
        uint32_t id       = *reinterpret_cast<const uint32_t*>(s + 0x48);
        const uint8_t* pl = *reinterpret_cast<const uint8_t* const*>(s + 0x10);
        uint32_t len      = *reinterpret_cast<const uint32_t*>(s + 0x08);
        self->handle_most_dsi_data(id, pl, len);
    }

    void handle_most_dsi_data(uint32_t id, const uint8_t* p, uint32_t len) {
        if (id == kAttrRegistry && p && len >= 4) {
            uint32_t count = rd_le32(p);
            if (count > 0 && count <= 1024U && 4U + count * 4U <= len) {
                uint16_t found_hud = 0;
                std::string ring_summary;
                int ring_shown = 0;
                for (uint32_t i = 0; i < count; ++i) {
                    const uint8_t* e = p + 4U + i * 4U;
                    uint16_t addr = rd_le16(e);
                    uint16_t key  = rd_le16(e + 2);
                    if (addr >= 0x0100U && addr <= 0x0FFFU) {
                        if (key == 0x8200U && found_hud == 0) {
                            found_hud = addr;
                        }
                        if (ring_shown < 14) {
                            char tmp[24];
                            std::snprintf(tmp, sizeof(tmp), "%s%04X:%04X", ring_shown ? " " : "", addr, key);
                            ring_summary += tmp;
                            ++ring_shown;
                        }
                    }
                }
                pthread_mutex_lock(&hud_mu);
                bool changed = (found_hud != hud_host_addr);
                hud_host_addr = found_hud;
                if (changed) {
                    hud_size_queried   = false;
                    hud_factory_nav    = false;
                    hud_panel_on       = false;
                    hud_visible_buf    = hud6wa::kHandleBufB;
                    hud_last_scene_sig = 0;
                    hud_queue.clear();
                    hud_in_flight.clear();
                }
                pthread_mutex_unlock(&hud_mu);
                if (changed && found_hud != 0) {
                    std::printf("[BMW-6WA] Discovered 6WA/HUDTerminal (FB 82/00) at MOST node 0x%04X (entries=%u)\n",
                                found_hud, count);
                    maybe_probe_hud_size();
                } else if (found_hud == 0) {
                    std::printf("[BMW-6WA] MOST Registry (%u entries) has no FB 82/00 on ring nodes [%s]\n",
                                count, ring_summary.c_str());
                }
            }
            return;
        }

        if (id == kInfoClientResponse && p && len >= 6) {
            uint32_t client_id = rd_le32(p);
            uint16_t dev_id    = rd_le16(p + 4);
            most_client_id     = client_id;
            most_self_addr     = dev_id;
            std::printf("[BMW-MOST] Registered clientId=%u deviceId=0x%04X\n", client_id, dev_id);
            if (client_id == 0xffffffffU) return;
            maybe_probe_hud_size();
            if (most_stage >= 2) return;
            most_stage = 2;
            dsi_set_notification(kAttrCommState);

            // Subscribe to iDrive controllers (0xE5xx), steering wheel MFL (0x1501/0x1502),
            // center console audio panel (0x150C), & AudioMaster (0x2000)
            static const uint16_t kDevKeys[] = {
                0xE510U, 0xE503U, 0xE505U, 0xE512U, 0xE514U, 0xE501U, 0xE502U,
                0x1501U, 0x1502U, 0x150CU, 0x2000U
            };
            std::vector<uint8_t> req;
            put_le32(req, client_id);
            put_le32(req, static_cast<uint32_t>(sizeof(kDevKeys) / sizeof(kDevKeys[0])));
            for (size_t i = 0; i < sizeof(kDevKeys) / sizeof(kDevKeys[0]); ++i) {
                put_le16(req, kDevKeys[i]);
            }
            while ((req.size() % 4U) != 0U) req.push_back(0);
            dsi_send_request(kReqRegisterDevCtrls, req);
            std::printf("[BMW-MOST] Subscribed iDrive (0xE5) + MFL/Panel (0x1501/02/0C) + AudioMaster (0x2000) + 6WA Registry\n");
            return;
        }

        if (id != kInfoMessage || !p || len < 32) return;
        uint32_t var_tag = rd_le32(p + 4);
        uint32_t var_val = rd_le32(p + 8);
        if (var_tag == 2U && var_val >= 4U && var_val <= 9U) return; // Ignore kTxStatus

        uint16_t dst     = rd_le16(p + 12);
        uint16_t src     = rd_le16(p + 14);
        uint8_t  fblock  = p[16];
        uint8_t  inst    = p[17];
        uint16_t fkt     = rd_le16(p + 18);
        uint8_t  op      = p[20];
        uint32_t pay_len = rd_le32(p + 28);
        if (pay_len > len - 32U) return;
        const uint8_t* d = p + 32;

        if (fblock == hud6wa::kHudFBlock && inst == hud6wa::kHudInst) {
            handle_hud82_message(dst, src, fkt, op, d, pay_len);
            return;
        }
        // BMW cluster notifies FBlock 0x52/00 fkt 0xCFF when guidance moves between HUD & 6WA cluster
        if (fblock == 0x52U && inst == 0x00U && fkt == 0xCFFU) {
            bool remeasure = false;
            pthread_mutex_lock(&hud_mu);
            if (hud_host_addr != 0 && src == hud_host_addr) {
                hud_size_queried = false;
                remeasure = true;
            }
            pthread_mutex_unlock(&hud_mu);
            if (remeasure) maybe_probe_hud_size();
            return;
        }

        if (op != 0x0CU) return; // Only observe Status (0xC) messages for inputs/volume

        if (fblock == 0x15U) {
            handle_mfl_status(inst, fkt, d, pay_len);
        } else if (fblock == 0x05U && inst == 0x00U) {
            handle_vehicle_status(fkt, d, pay_len);
        } else if (fblock == 0x52U && inst == 0x00U && fkt == 0x440U) {
            handle_most_gps_raw(d, pay_len);
        } else if (fblock == 0xCDU && inst == 0x01U) {
            handle_most_gps_ext(fkt, d, pay_len);
        } else if (fblock == 0x71U && inst == 0x00U && fkt == 0x256U && pay_len >= 1 && d[0] != 0xFFU) {
            // BMW Climate.TemperatureExterior: deg C = raw * 0.5 - 40 -> tenths of C = raw * 5 - 400
            set_cluster_ext_temp(static_cast<int>(d[0]) * 5 - 400);
        } else if (fblock == 0x20U) {
            if (fkt == 0x0C08U) {
                handle_volume_status(d, pay_len);
            } else {
                handle_audiomaster_extra(inst, fkt, d, pay_len);
            }
        } else if (fblock == 0xE5U) {
            handle_idrive_ccs_status(inst, fkt, d, pay_len);
        }
    }

    void update_cluster_altitude(int32_t alt_m) {
        if (alt_m < -500 || alt_m > 9000) return;
        // Quantize to 5m steps so altitude stays crisp without jittering every second
        const int q = (alt_m >= 0) ? (((alt_m + 2) / 5) * 5) : (-(((-alt_m + 2) / 5) * 5));
        bool need_refresh = false;
        pthread_mutex_lock(&hud_mu);
        if (hud_altitude_m != q) {
            hud_altitude_m = q;
            if (hud_enabled && hud_streaming && !hud_nav_active) {
                need_refresh = true;
            }
        }
        pthread_mutex_unlock(&hud_mu);
        if (need_refresh) {
            refresh_cluster_display();
        }
    }

    // Observe-only BMW Shark-Fin GPS & Dead-Reckoning Heading/Altitude (MOST 52/00 fkt 0x440 & CD/01 fkt 0xC00/0x203)
    void handle_most_gps_ext(uint16_t fkt, const uint8_t* d, size_t n) {
        if (!d) return;
        if (fkt == 0xC00U && n >= 7) {
            gps_sats_used = d[6];
        } else if (fkt == 0x203U && n >= 1) {
            if (d[0] != 0xFFU) {
                // BMW anticlockwise 360/256 deg -> clockwise 0..359 deg from true north
                unsigned cw = ((256U - static_cast<unsigned>(d[0])) & 0xFFU) * 360U / 256U;
                gps_ext_heading_deg = static_cast<int>(cw % 360U);
            }
            if (n >= 3) {
                uint16_t raw_alt = (static_cast<uint16_t>(d[1]) << 8) | d[2];
                if (raw_alt != 0xFFFFU && raw_alt != 0x0000U) {
                    update_cluster_altitude(static_cast<int32_t>(raw_alt) - 32768);
                }
            }
        }
    }

    void handle_most_gps_raw(const uint8_t* d, size_t n) {
        if (!d || n < 8) return;
            if (n >= 13) {
                int16_t spd_cm_s = static_cast<int16_t>((static_cast<uint16_t>(d[11]) << 8) | d[12]);
                if (spd_cm_s >= 0 && spd_cm_s < 10000) {
                    int gps_kmh = (static_cast<int>(spd_cm_s) * 36 + 500) / 1000;
                    // Fallback speed if MOST 05/00 0x621 hasn't arrived yet
                    bool need_spd_refresh = false;
                    pthread_mutex_lock(&hud_mu);
                    if (hud_car_speed_kmh < 0) {
                        hud_car_speed_kmh = gps_kmh;
                        if (hud_enabled && hud_streaming && !hud_nav_active) need_spd_refresh = true;
                    }
                    pthread_mutex_unlock(&hud_mu);
                    if (need_spd_refresh) refresh_cluster_display();
                }
            }
            if (n >= 16) {
                int16_t h10 = static_cast<int16_t>((static_cast<uint16_t>(d[14]) << 8) | d[15]);
            if (h10 != -1 && h10 != 0x7FFF && static_cast<uint16_t>(h10) != 0xFFFFU) {
                // Fallback 10m-resolution altitude if CD/01 0x203 hasn't supplied 1m altitude yet
                pthread_mutex_lock(&hud_mu);
                bool need_alt = (hud_altitude_m < -500);
                pthread_mutex_unlock(&hud_mu);
                if (need_alt) update_cluster_altitude(static_cast<int32_t>(h10) * 10);
            }
        }
        if (!car_sensor_feed_enabled || !cbs.on_car_gps) return;
        uint32_t lon_raw = (static_cast<uint32_t>(d[0]) << 24) | (static_cast<uint32_t>(d[1]) << 16) |
                           (static_cast<uint32_t>(d[2]) << 8)  | static_cast<uint32_t>(d[3]);
        uint32_t lat_raw = (static_cast<uint32_t>(d[4]) << 24) | (static_cast<uint32_t>(d[5]) << 16) |
                           (static_cast<uint32_t>(d[6]) << 8)  | static_cast<uint32_t>(d[7]);
        if (lon_raw == 0xFFFFFFFFU || lat_raw == 0xFFFFFFFFU || (lon_raw == 0 && lat_raw == 0)) return;

        const uint64_t now = mono_ms();
        const uint8_t utc_sec = (n >= 23) ? d[22] : static_cast<uint8_t>((now / 1000ULL) & 0xFFU);
        if (utc_sec == gps_last_sec && (now - gps_last_emit_ms) < 900ULL) return; // Dedupe per-receiver copies
        gps_last_sec     = utc_sec;
        gps_last_emit_ms = now;

        // BMW semi32 (360 / 2^32 deg per unit) -> CarLife degrees * 1e6
        double lon_e6 = static_cast<double>(static_cast<int32_t>(lon_raw)) * (360000000.0 / 4294967296.0);
        double lat_e6 = static_cast<double>(static_cast<int32_t>(lat_raw)) * (360000000.0 / 4294967296.0);
        if (lat_e6 < -90000000.0 || lat_e6 > 90000000.0) return;

        protocol::CarlifeCarGpsData gps;
        std::memset(&gps, 0, sizeof(gps));
        gps.lat_e6       = static_cast<int32_t>(lat_e6 >= 0.0 ? lat_e6 + 0.5 : lat_e6 - 0.5);
        gps.lon_e6       = static_cast<int32_t>(lon_e6 >= 0.0 ? lon_e6 + 0.5 : lon_e6 - 0.5);
        gps.fix          = 1U;
        gps.sats_used    = gps_sats_used;
        gps.timestamp_ms = static_cast<uint64_t>(std::time(nullptr)) * 1000ULL;

        if (n >= 23) {
            gps.fix      = (d[8] > 0) ? 1U : 0U;
            gps.hdop_x10 = d[9];
            gps.vdop_x10 = d[10];
            int16_t spd_cm_s = static_cast<int16_t>((static_cast<uint16_t>(d[11]) << 8) | d[12]);
            if (spd_cm_s > 0) gps.speed_kmh = static_cast<uint32_t>((static_cast<int>(spd_cm_s) * 36 + 500) / 1000);
            unsigned cw_hdg = ((256U - static_cast<unsigned>(d[13])) & 0xFFU) * 360U / 256U;
            gps.heading_deg = (gps_ext_heading_deg >= 0) ? static_cast<uint32_t>(gps_ext_heading_deg) : (cw_hdg % 360U);
            int16_t h10 = static_cast<int16_t>((static_cast<uint16_t>(d[14]) << 8) | d[15]);
            gps.height_m = static_cast<int32_t>(h10) * 10;
            uint16_t yr  = static_cast<uint16_t>((static_cast<uint16_t>(d[16]) << 8) | d[17]);
            if (yr >= 2000U && yr < 2200U && d[18] >= 1 && d[18] <= 12 && d[19] >= 1 && d[19] <= 31) {
                gps.year = yr; gps.month = d[18]; gps.day = d[19];
                gps.hrs  = d[20]; gps.min = d[21]; gps.sec = d[22];
            }
        }
        cbs.on_car_gps(gps);
    }

    // Observe-only BMW Vehicle Signals (MOST FBlock 0x05 inst 0x00, Op Status 0xC):
    //   fkt 0x228 gear:  1=N, 2=R (Reverse!), 3=P (Park), >=4=D (Drive)
    //   fkt 0x621 speed: BE16 in 1/64 km/h (960 = 15 km/h; auto-dismisses PDC after parking)
    void handle_vehicle_status(uint16_t fkt, const uint8_t* d, size_t n) {
        if (!d || n == 0) return;
        const uint64_t now = mono_ms();
        if (fkt == 0x228U && n >= 1) {
            const uint8_t gear = d[0];
            // Feed gear to CarLife+ (CarlifeGearInfo: 1=P, 2=R, 3=N, 4=D)
            if (car_sensor_feed_enabled && cbs.on_car_gear) {
                int32_t cl_gear = -1;
                if (gear == 3U) cl_gear = 1;
                else if (gear == 2U) cl_gear = 2;
                else if (gear == 1U) cl_gear = 3;
                else if (gear >= 4U && gear <= 14U) cl_gear = 4;
                if (cl_gear > 0 && cl_gear != last_carlife_gear) {
                    last_carlife_gear = cl_gear;
                    cbs.on_car_gear(cl_gear);
                }
            }
            if (gear == 2U) {
                in_reverse_gear = true;
                rvc_left_rev_ms = 0;
                if (rvc_auto_yield_enabled && !rvc_yielded) {
                    rvc_yielded = true;
                    std::printf("[BMW-RVC] Reverse gear (R) detected -> yielding CarLife+ for RVC/PDC\n");
                    if (cbs.on_rvc_preempt) cbs.on_rvc_preempt(true);
                }
            } else if (gear == 3U) {
                in_reverse_gear = false;
                if (rvc_yielded) {
                    rvc_yielded     = false;
                    rvc_left_rev_ms = 0;
                    std::printf("[BMW-RVC] Park gear (P) detected -> releasing RVC preemption\n");
                    if (cbs.on_rvc_preempt) cbs.on_rvc_preempt(false);
                }
            } else if (gear == 1U || (gear >= 4U && gear <= 14U)) {
                if (in_reverse_gear) {
                    in_reverse_gear = false;
                    rvc_left_rev_ms = now;
                    std::printf("[BMW-RVC] Left Reverse gear (gear=%u) -> keeping PDC visible until >15km/h or 10s\n", gear);
                }
            }
        } else if (fkt == 0x621U && n >= 2) {
            uint16_t raw = (static_cast<uint16_t>(d[0]) << 8) | d[1];
            if (raw != 0xFFFFU) {
                int32_t kmh = static_cast<int32_t>((static_cast<uint32_t>(raw) + 32U) / 64U);
                static uint32_t s_speed_logs = 0;
                if (s_speed_logs < 6U) {
                    ++s_speed_logs;
                    std::printf("[BMW-SPEED] MOST 05/00 fkt 0x621: raw=%u -> %d km/h\n", raw, static_cast<int>(kmh));
                }
                // Update live 6WA digital speedometer (~4x faster: 60ms gate + strict single-frame serialization!)
                bool cruise_speed_refresh = false;
                pthread_mutex_lock(&hud_mu);
                if (hud_car_speed_kmh != kmh) {
                    hud_car_speed_kmh = kmh;
                    if (hud_enabled && hud_streaming && !hud_nav_active) {
                        hud_dirty = true;
                        if (hud_queue.empty() && hud_in_flight.empty() &&
                            (hud_speed_redraw_ms == 0 || (now - hud_speed_redraw_ms) >= 60ULL)) {
                            hud_speed_redraw_ms  = now;
                            hud_dirty            = false;
                            cruise_speed_refresh = true;
                        }
                    }
                }
                pthread_mutex_unlock(&hud_mu);

                if ((now - last_speed_emit_ms) >= 450ULL) {
                    last_speed_emit_ms = now;
                    if (car_sensor_feed_enabled && cbs.on_car_speed && (kmh != last_speed_emitted_kmh || kmh > 0)) {
                        last_speed_emitted_kmh = kmh;
                        cbs.on_car_speed(kmh, static_cast<uint64_t>(std::time(nullptr)) * 1000ULL);
                    }
                }
                if (cruise_speed_refresh) {
                    refresh_cluster_display();
                }
                if (rvc_yielded && !in_reverse_gear && raw >= 960U) {
                    // Forward speed >= 15 km/h -> BMW auto-closes PDC/RVC camera
                    rvc_yielded     = false;
                    rvc_left_rev_ms = 0;
                    std::printf("[BMW-RVC] Speed >= 15 km/h -> restoring CarLife+ fullscreen\n");
                    if (cbs.on_rvc_preempt) cbs.on_rvc_preempt(false);
                }
            }
        }
    }

    // Unified ground-truth media play/pause controller:
    // Uses real BmwAudioEngine::is_media_playing() PCM activity so thumb-wheel & console mute NEVER drift out of sync!
    void toggle_media_play_pause(const char* source, int force_pause /* -1=auto toggle, 1=pause, 0=play */) {
        const uint64_t now = mono_ms();
        const bool streaming = cbs.is_streaming && cbs.is_streaming();
        if (!streaming || !cbs.on_hard_key) return;

        bool want_pause = false;
        if (force_pause >= 0) {
            want_pause = (force_pause != 0);
        } else if (media_toggle_override_until_ms > 0 && now < media_toggle_override_until_ms) {
            // Rapid double-press within 1.5s before PCM stops/starts -> invert our previous target
            want_pause = !media_toggle_target_paused;
        } else if (cbs.is_media_playing) {
            want_pause = cbs.is_media_playing();
        } else {
            want_pause = !mfl_media_paused;
        }

        mfl_media_paused               = want_pause;
        media_toggle_target_paused     = want_pause;
        media_toggle_override_until_ms = now + 1500ULL;

        const int key = want_pause ? CLKEY_MEDIA_STOP : CLKEY_MEDIA_START;
        std::printf("[BMW-MEDIA] %s -> %s (%d)\n",
                    source, want_pause ? "PAUSE (CLKEY_MEDIA_STOP)" : "PLAY (CLKEY_MEDIA_START)", key);
        cbs.on_hard_key(key);
    }

    void trigger_mute_pause(bool muted, const char* source, bool from_button = false) {
        const uint64_t now = mono_ms();
        // 600ms deduplication window so console button (15/0C / 0xC01) and AudioMaster (0x20) NEVER fight each other!
        if (last_mute_toggle_ms > 0 && (now - last_mute_toggle_ms) < 600ULL) {
            if (!from_button) {
                car_muted = muted; // Still sync authoritative amp mute state silently
            }
            return;
        }
        last_mute_toggle_ms = now;
        if (from_button) {
            // Physical mute button press: trust ground-truth music playback state so it NEVER needs 2 presses!
            toggle_media_play_pause(source, -1);
            car_muted = mfl_media_paused;
        } else {
            car_muted = muted;
            toggle_media_play_pause(source, muted ? 1 : 0);
        }
    }

    void handle_audiomaster_extra(uint8_t inst, uint16_t fkt, const uint8_t* d, size_t n) {
        if (!d || n == 0) return;
        // Deduplicate & log changed AudioMaster (0x20) status frames (e.g. Mute 0x0113 / 0x0C09 / 0x0C0A / 0x0C0B)
        static uint16_t am_fkt[24];
        static uint8_t  am_last[24][4];
        static uint8_t  am_len[24];
        static int      am_n = 0;
        const uint8_t clen = static_cast<uint8_t>(n > 4U ? 4U : n);
        int slot = -1;
        for (int i = 0; i < am_n; ++i) {
            if (am_fkt[i] == fkt) { slot = i; break; }
        }
        bool had_prev = (slot >= 0);
        bool changed  = false;
        uint8_t prev_b[4] = {0, 0, 0, 0};
        uint8_t prev_len  = 0;
        if (slot < 0 && am_n < 24) {
            slot = am_n++;
            am_fkt[slot] = fkt;
            am_len[slot] = clen;
            std::memcpy(am_last[slot], d, clen);
            changed = true;
        } else if (slot >= 0) {
            prev_len = am_len[slot];
            std::memcpy(prev_b, am_last[slot], prev_len);
            if (am_len[slot] != clen || std::memcmp(am_last[slot], d, clen) != 0) {
                am_len[slot] = clen;
                std::memcpy(am_last[slot], d, clen);
                changed = true;
            }
        }
        if (!changed) return;
        std::printf("[BMW-AM] 20/%02X fkt=0x%03X len=%u data=%02X %02X %02X %02X\n",
                    inst, fkt, static_cast<unsigned>(n),
                    d[0], n > 1 ? d[1] : 0, n > 2 ? d[2] : 0, n > 3 ? d[3] : 0);

        // Only react to Mute transitions after baseline is established
        if (!had_prev) return;
        if (fkt == 0x0113U || fkt == 0x0C09U || fkt == 0x0C0AU || fkt == 0x0C0BU ||
            fkt == 0x0C06U || fkt == 0x0C07U) {
            const uint8_t prev_m = (prev_len > 0) ? prev_b[prev_len - 1] : 0;
            const uint8_t cur_m  = d[clen - 1];
            if ((prev_m == 0) != (cur_m == 0)) {
                trigger_mute_pause(cur_m != 0, "AudioMaster Mute");
            }
        }
    }

    void handle_volume_status(const uint8_t* d, size_t n) {
        if (!d || n < 5) return;
        int level = d[2];
        int vmin  = d[3];
        int vmax  = d[4];
        if (vmax <= 0 || level > vmax) return;
        uint64_t now = mono_ms();
        if (level == last_vol_level && vmax == last_vol_max && vmin == last_vol_min &&
            (now - last_vol_ms) < 40ULL) {
            return;
        }
        const bool level_changed = (last_vol_level >= 0 && level != last_vol_level);
        last_vol_level = level;
        last_vol_max   = vmax;
        last_vol_min   = vmin;
        last_vol_ms    = now;

        // Turning the volume knob while muted unmutes BMW's amp -> resume playback automatically!
        if (car_muted && level_changed && level > 0) {
            trigger_mute_pause(false, "Volume knob turned while muted");
        }

        int pct = (level * 100) / vmax;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        std::printf("[BMW-VOL] AudioMaster amplifier volume: %d/%d (%d%%, min=%d)\n",
                    level, vmax, pct, vmin);
        if (cbs.on_volume_changed) {
            cbs.on_volume_changed(pct);
        }
    }

    void handle_mfl_status(uint8_t inst, uint16_t fkt, const uint8_t* d, size_t n) {
        if (!d || n < 1) return;
        const bool streaming = cbs.is_streaming && cbs.is_streaming();
        const bool visible   = cbs.is_overlay_visible && cbs.is_overlay_visible();
        uint8_t v = d[0];

        // Steering-wheel Voice Assistant (PTT) button: MOST 0x15 fkt 0x512 (1=pressed, 0=released, 3=cancel)
        if (fkt == 0x512U) {
            uint64_t now = mono_ms();
            if (v == 0x01U) {
                ptt_down    = true;
                ptt_fired   = false;
                ptt_down_ms = now;
                std::printf("[BMW-PTT] Steering-wheel voice button PRESSED (15/%02X fkt=0x512)\n", inst);
            } else if (v == 0x03U) {
                ptt_down  = false;
                ptt_fired = false;
                std::printf("[BMW-PTT] Steering-wheel voice button CANCELLED\n");
            } else if (v == 0x00U) {
                bool was_down = ptt_down;
                bool already  = ptt_fired;
                uint64_t held = (was_down && now >= ptt_down_ms) ? (now - ptt_down_ms) : 0ULL;
                ptt_down      = false;
                ptt_fired     = false;
                if (was_down && !already) {
                    bool is_long = (held >= 750ULL);
                    std::printf("[BMW-PTT] Steering-wheel voice button RELEASED (%llu ms, %s)\n",
                                static_cast<unsigned long long>(held), is_long ? "long" : "short");
                    // Match BMW factory CarPlay behavior:
                    // - Short press (<750ms) belongs to BMW's native HmiMain3D voice dialog (never double-trigger Xiaobu).
                    // - Long press (>=750ms) wakes OPPO Xiaobu ONLY without waking BMW's native voice assistant!
                    if (is_long && streaming && cbs.on_voice_button) {
                        cbs.on_voice_button(true);
                    }
                }
            }
            return;
        }

        if (fkt != 0x511U && fkt != 0xC07U) {
            handle_mfl_extra(inst, fkt, d, n, visible, streaming);
            return;
        }
        const bool a2i_owned = cbs.is_a2i_audio_active && cbs.is_a2i_audio_active();
        if (v == 0x02U && !mfl_next_down) {
            mfl_next_down = true;
            if (streaming && a2i_owned && cbs.on_hard_key) {
                std::printf("[BMW-MFL] Next track button (fkt=0x%03X) -> CLKEY_SEEK_ADD (16)\n", fkt);
                cbs.on_hard_key(CLKEY_SEEK_ADD);
            }
        } else if (v == 0x01U && !mfl_prev_down) {
            mfl_prev_down = true;
            if (streaming && a2i_owned && cbs.on_hard_key) {
                std::printf("[BMW-MFL] Prev track button (fkt=0x%03X) -> CLKEY_SEEK_SUB (15)\n", fkt);
                cbs.on_hard_key(CLKEY_SEEK_SUB);
            }
        } else if (v == 0x00U) {
            mfl_next_down = false;
            mfl_prev_down = false;
        }
    }

    // Steering-wheel thumb wheel (C30 rotate / C31 press), Dial/cluster-list guard, & Console Volume-Knob Mute:
    // 1) Continuous thumb wheel (0xC30): handled BEFORE value-change deduplication so repeated 0x7E/0x80
    //    notches during continuous scrolling all fire (filtering only <150ms MOST bus duplicates).
    // 2) Dial / cluster-list guard: ANY non-volume/non-media/non-PTT button press on steering wheel (15/01, 15/02,
    //    such as Telephone/Dial 0x510 / 0x503 / 0x504 / 0x513..0x516 / 0xC32 or MODE) arms an 8s guard that
    //    auto-extends by 6s on every thumb-wheel scroll (matching BMW's cluster list timeout) so scrolling
    //    Call History NEVER skips CarLife+ tracks!
    // 3) Center console Volume-Knob Mute press (15/0C panel or 0xC01 press byte): toggles CLKEY_MEDIA_STOP/START
    //    deduplicated against AudioMaster (0x20) Mute so pressing the volume knob pauses & resumes music!
    void handle_mfl_extra(uint8_t inst, uint16_t fkt, const uint8_t* d, size_t n, bool visible, bool streaming) {
        if (!d || n == 0) return;
        const uint8_t v = d[0];
        if (fkt == 0x401U || fkt == 0x501U || fkt == 0x502U) return; // steering vol / periodic noise
        if (inst == 0x0CU && fkt == 0xC02U) return;                  // 8-byte BMW favourite memory keys

        const uint64_t now = mono_ms();
        const bool a2i_owned = cbs.is_a2i_audio_active && cbs.is_a2i_audio_active();

        // 1) Handle thumb wheel 0xC30 BEFORE seen_val filtering so continuous scrolling (repeated 0x7E / 0x80) works!
        if (fkt == 0xC30U) {
            if (v == 0x7FU) {
                wheel_last_val = 0x7FU;
                return;
            }
            // If steering-wheel Dial / cluster list is open, extend the guard window and stay hands-off!
            if (mfl_cluster_list_until_ms > 0 && now < mfl_cluster_list_until_ms) {
                mfl_cluster_list_until_ms = now + 6000ULL;
                wheel_last_val = v;
                return;
            }
            if (!streaming || !a2i_owned || !cbs.on_hard_key) {
                wheel_last_val = v;
                return;
            }
            // Filter 1-10ms MOST bus echo of the same notch (<150ms same value, <50ms after returning to 0x7F)
            const uint64_t min_gap = (v == wheel_last_val) ? 150ULL : 50ULL;
            if (wheel_skip_ms > 0 && (now - wheel_skip_ms) < min_gap) {
                return;
            }
            wheel_last_val = v;
            wheel_skip_ms  = now;
            if (v < 0x7FU) {
                std::printf("[BMW-MFL] Thumb wheel DOWN (0x%02X, A2I mode) -> CLKEY_SEEK_ADD (16 Next)\n", v);
                cbs.on_hard_key(CLKEY_SEEK_ADD);
            } else {
                std::printf("[BMW-MFL] Thumb wheel UP (0x%02X, A2I mode) -> CLKEY_SEEK_SUB (15 Prev)\n", v);
                cbs.on_hard_key(CLKEY_SEEK_SUB);
            }
            return;
        }

        // Track up to 4 payload bytes per (inst, fkt) so multi-byte button frames are caught cleanly
        static uint32_t seen_key[32];
        static uint8_t  seen_bytes[32][4];
        static uint8_t  seen_len[32];
        static int      seen_n = 0;
        const uint32_t key_id = (static_cast<uint32_t>(inst) << 16) | fkt;
        const uint8_t clen    = static_cast<uint8_t>(n > 4U ? 4U : n);
        int slot = -1;
        for (int i = 0; i < seen_n; ++i) {
            if (seen_key[i] == key_id) { slot = i; break; }
        }
        bool had_prev = (slot >= 0);
        bool changed  = false;
        uint8_t prev_b[4] = {0, 0, 0, 0};
        uint8_t prev_len  = 0;
        if (slot < 0 && seen_n < 32) {
            slot = seen_n++;
            seen_key[slot] = key_id;
            seen_len[slot] = clen;
            std::memcpy(seen_bytes[slot], d, clen);
            changed = true;
        } else if (slot >= 0) {
            prev_len = seen_len[slot];
            std::memcpy(prev_b, seen_bytes[slot], prev_len);
            if (seen_len[slot] != clen || std::memcmp(seen_bytes[slot], d, clen) != 0) {
                seen_len[slot] = clen;
                std::memcpy(seen_bytes[slot], d, clen);
                changed = true;
            }
        }
        if (!changed) return;

        std::printf("[BMW-MFL] 15/%02X fkt=0x%03X len=%u data=%02X %02X %02X %02X\n",
                    inst, fkt, static_cast<unsigned>(n),
                    d[0], n > 1 ? d[1] : 0, n > 2 ? d[2] : 0, n > 3 ? d[3] : 0);

        auto any_nonzero = [](const uint8_t* b, uint8_t l) -> bool {
            for (uint8_t i = 0; i < l; ++i) if (b[i] != 0) return true;
            return false;
        };
        const bool was_nz = had_prev ? any_nonzero(prev_b, prev_len) : false;
        const bool now_nz = any_nonzero(d, clen);

        // 2) Thumb-wheel PRESS (0xC31) — fire even on very first press after boot (!had_prev && v != 0)!
        if (fkt == 0xC31U) {
            if (v != 0 && (!had_prev || prev_b[0] == 0)) {
                if (mfl_cluster_list_until_ms > 0 && now < mfl_cluster_list_until_ms) {
                    // Driver confirmed a contact/item in BMW's cluster list -> shorten guard to 2s, do NOT toggle music!
                    mfl_cluster_list_until_ms = now + 2000ULL;
                    std::printf("[BMW-MFL] Thumb wheel PRESS while cluster list active -> hands-off\n");
                    return;
                }
                if (streaming && (a2i_owned || visible) && cbs.on_hard_key) {
                    toggle_media_play_pause("Thumb wheel PRESS (0xC31)", -1);
                }
            }
            return;
        }

        // 3) Center console Volume knob (fkt 0xC01): d[2]==1/2 is vol down/up; d[2]>=3 is mute/power push!
        //    Check prev_b[2] < 3 (NOT == 0) so pressing mute right after adjusting volume ALWAYS triggers!
        if (fkt == 0xC01U) {
            if (n >= 3 && d[2] >= 0x03U && (!had_prev || prev_len < 3 || prev_b[2] < 0x03U)) {
                trigger_mute_pause(!car_muted, "Console volume knob push (0xC01)", true);
            }
            return;
        }

        // 4) Center console Audio Panel (15/0C) mute / power button press (fire even on first press!)
        if (inst == 0x0CU) {
            if (!was_nz && now_nz && (fkt == 0xC03U || fkt == 0xC04U || fkt == 0xC05U ||
                                      fkt == 0xC06U || fkt == 0xC08U || fkt == 0x402U || fkt == 0x513U)) {
                trigger_mute_pause(!car_muted, "Console panel mute button (15/0C)", true);
            }
            return;
        }

        // 5) Steering wheel (15/01, 15/02): Telephone / Dial / Mode buttons open BMW's cluster list ->
        //    suspend thumb-wheel skip for 10s so scrolling Call History NEVER skips CarLife+ tracks!
        //    Fire on BOTH first press (!had_prev && now_nz) and subsequent presses (!was_nz && now_nz),
        //    matching any clean momentary button press (n <= 2, value 1..3) so F35 Dial/TEL fkt is NEVER missed!
        if ((inst == 0x01U || inst == 0x02U) && now_nz && (!had_prev || !was_nz) &&
            n <= 2U && v >= 0x01U && v <= 0x03U) {
            mfl_cluster_list_until_ms = now + 10000ULL;
            std::printf("[BMW-MFL] Steering Dial/List button pressed (15/%02X fkt=0x%03X v=%u) -> suspending thumb-wheel skip for 10s\n",
                        inst, fkt, v);
        }
    }

    void check_ptt_hold_tick() {
        if (!ptt_down || ptt_fired) return;
        uint64_t now = mono_ms();
        if (now >= ptt_down_ms && (now - ptt_down_ms) >= 750ULL) {
            ptt_fired = true;
            const bool streaming = cbs.is_streaming && cbs.is_streaming();
            std::printf("[BMW-PTT] Steering-wheel voice button LONG-PRESS >=750ms -> waking OPPO Xiaobu!\n");
            if (streaming && cbs.on_voice_button) {
                cbs.on_voice_button(true);
            }
        }
    }

    void on_rotary_detents(int delta) {
        if (delta == 0) return;
        const bool vis = cbs.is_overlay_visible && cbs.is_overlay_visible();
        if (!vis) return;

        const int mode = read_live_knob_mode(cfg.knob_mode);
        if (mode == 1 && cbs.on_touch_action) {
            const int pw = static_cast<int>(cfg.width > 0 ? cfg.width : 1280);
            const int ph = static_cast<int>(cfg.height > 0 ? cfg.height : 480);
            cursor_x += delta * 64;
            while (cursor_x >= pw) { cursor_x -= pw; cursor_y = (cursor_y + 96) % ph; }
            while (cursor_x < 0)   { cursor_x += pw; cursor_y = (cursor_y - 96 + ph) % ph; }
            std::printf("[BMW-KNOB] Virtual cursor rotary (%+d) -> (%d,%d)\n", delta, cursor_x, cursor_y);
            return;
        }

        if (!cbs.on_hard_key) return;
        int steps = (delta > 0) ? delta : -delta;
        if (steps > 4) steps = 4;
        int key = (delta > 0) ? CLKEY_MOVE_RIGHT : CLKEY_MOVE_LEFT;
        std::printf("[BMW-KNOB] Rotary %+d -> CarLife HardKey %d x%d\n", delta, key, steps);
        for (int i = 0; i < steps; ++i) {
            cbs.on_hard_key(key);
        }
    }

    void on_tilt_press(int cl_dir_key) {
        if (cl_dir_key <= 0) return;
        const bool vis = cbs.is_overlay_visible && cbs.is_overlay_visible();
        if (!vis) return;

        const int mode = read_live_knob_mode(cfg.knob_mode);
        if (mode == 1 && cbs.on_touch_action) {
            const int pw = static_cast<int>(cfg.width > 0 ? cfg.width : 1280);
            const int ph = static_cast<int>(cfg.height > 0 ? cfg.height : 480);
            if (cl_dir_key == CLKEY_MOVE_UP)    cursor_y = clamp_int(cursor_y - 72, 16, ph - 16);
            if (cl_dir_key == CLKEY_MOVE_DOWN)  cursor_y = clamp_int(cursor_y + 72, 16, ph - 16);
            if (cl_dir_key == CLKEY_MOVE_LEFT)  cursor_x = clamp_int(cursor_x - 96, 16, pw - 16);
            if (cl_dir_key == CLKEY_MOVE_RIGHT) cursor_x = clamp_int(cursor_x + 96, 16, pw - 16);
            std::printf("[BMW-KNOB] Virtual cursor tilt (%d) -> (%d,%d)\n", cl_dir_key, cursor_x, cursor_y);
            return;
        }

        if (cbs.on_hard_key) {
            std::printf("[BMW-KNOB] Tilt -> CarLife HardKey %d\n", cl_dir_key);
            cbs.on_hard_key(cl_dir_key);
        }
    }

    void on_center_push() {
        const bool vis = cbs.is_overlay_visible && cbs.is_overlay_visible();
        if (!vis) return;

        const int mode = read_live_knob_mode(cfg.knob_mode);
        if (mode == 1 && cbs.on_touch_action) {
            std::printf("[BMW-KNOB] Virtual cursor tap at (%d,%d)\n", cursor_x, cursor_y);
            cbs.on_touch_action(0, cursor_x, cursor_y, -1, -1);
            ::usleep(35000);
            cbs.on_touch_action(1, cursor_x, cursor_y, -1, -1);
            return;
        }

        if (cbs.on_hard_key) {
            // Live-verified on BMW F35 + OPPO Car+ 17.32.4: Baidu CarLife 0x68008 KEYCODE_OK = 0x14 (20)!
            std::printf("[BMW-KNOB] Center PUSH -> CLKEY_OK (20)\n");
            cbs.on_hard_key(CLKEY_OK);
        }
    }

    void on_console_slot_press(int slot) {
        const bool vis = cbs.is_overlay_visible && cbs.is_overlay_visible();
        if (!vis) return;

        // Slots: 0=MENU, 1=BACK, 2=OPTIONS, 3=COM, 4=MEDIA, 5=NAV, 6=MAP
        switch (slot) {
            case 0: // MENU -> Exit CarLife+ overlay back to native BMW ID6 Main Menu (matches factory CarPlay)
                std::printf("[BMW-KNOB] Console MENU pressed -> exiting fullscreen overlay to BMW ID6\n");
                if (cbs.on_exit_to_idrive) cbs.on_exit_to_idrive();
                break;
            case 1: // BACK -> Navigate back inside OPPO Car+ (Baidu CarLife KEYCODE_BACK = 0x0E = 14)
                std::printf("[BMW-KNOB] Console BACK pressed -> CLKEY_BACK (14)\n");
                if (cbs.on_hard_key) cbs.on_hard_key(CLKEY_BACK);
                break;
            case 2: // OPTIONS -> Return to OPPO Car+ Home Dashboard (Baidu CarLife KEYCODE_HOME = 0x01 = 1)
                std::printf("[BMW-KNOB] Console OPTIONS pressed -> CLKEY_HOME (1)\n");
                if (cbs.on_hard_key) cbs.on_hard_key(CLKEY_HOME);
                break;
            case 4: // MEDIA -> Open Music App (e.g. NetEase Cloud Music) inside OPPO Car+
                std::printf("[BMW-KNOB] Console MEDIA pressed -> launch Music App [keep CarLife+ visible]\n");
                if (cbs.on_console_app_key) cbs.on_console_app_key(4);
                break;
            case 5: // NAV -> Open Navigation / Map App inside OPPO Car+
            case 6: // MAP -> Open Navigation / Map App inside OPPO Car+
                std::printf("[BMW-KNOB] Console %s pressed -> launch Map App [keep CarLife+ visible]\n",
                            slot == 5 ? "NAV" : "MAP");
                if (cbs.on_console_app_key) cbs.on_console_app_key(slot);
                break;
            default:
                break;
        }
    }

    void handle_idrive_ccs_status(uint8_t inst, uint16_t fkt, const uint8_t* d, size_t n) {
        if (!d || n == 0) return;

        // Protocol B: Older CCS controller (e.g. G30 ID6, inst == 0x01, fkt 0xC10 / 0xC20)
        if ((fkt == 0xC10U || fkt == 0xC20U) && inst == 0x01U) {
            if (fkt == 0xC10U && n >= 7) {
                int pos = (static_cast<int>(d[3]) << 8) | d[4];
                uint8_t clus = d[5], ovf = d[6];
                if (d[2] == 0xFFU || clus != 0x1EU) {
                    ccs_last_pos = -1;
                    return;
                }
                if (ovf != 0 || ccs_last_pos < 0) {
                    ccs_last_pos = pos;
                    return;
                }
                int delta = static_cast<int>(static_cast<int16_t>(static_cast<uint16_t>(pos - ccs_last_pos)));
                ccs_last_pos = pos;
                if (delta != 0) on_rotary_detents(delta);
            } else if (fkt == 0xC20U && n >= 7) {
                if (d[2] == 0xFFU) return;
                uint8_t st = d[3], dir = d[4], clus = d[5], sens = d[6];
                if (st > 2U) return;
                bool down = (st != 0U);
                if (clus == 0x1EU && sens == 1U) {
                    if (down != ccs_push_down) {
                        ccs_push_down = down;
                        if (down) on_center_push();
                    }
                } else if (clus == 0x1DU) {
                    int tk = (down && dir) ? ccs_bitmask_to_dpad(dir) : 0;
                    if (tk != ccs_tilt_key) {
                        ccs_tilt_key = tk;
                        if (tk > 0) on_tilt_press(tk);
                    }
                } else if (clus == 0x00U) {
                    for (int b = 0; b < 7; ++b) {
                        if (sens == (1U << b) && down != ccs_slot_down[b]) {
                            ccs_slot_down[b] = down;
                            if (down) on_console_slot_press(b);
                        }
                    }
                }
            }
            return;
        }

        // Protocol A: CCS35up controller (F30/F35/F20/J29 ID5/ID6, fkt 0xC46 / 0xC47 / 0xC4F)
        if (fkt != 0xC46U && fkt != 0xC47U && fkt != 0xC4FU) return;
        if (fkt == 0xC46U) {
            if (ccs35_inst < 0) {
                ccs35_inst = inst;
                std::printf("[BMW-KNOB] Auto-latched iDrive CCS35up controller instance 0x%02X (via 0xC46)\n", inst);
            } else if (static_cast<int>(inst) != ccs35_inst) {
                return;
            }
        } else {
            const int expected = (ccs35_inst >= 0) ? ccs35_inst : 0x03;
            if (static_cast<int>(inst) != expected) return;
        }

        if (fkt == 0xC46U && n >= 5) {
            int pos = (static_cast<int>(d[1]) << 8) | d[2];
            if (last_pos >= 0 && pos != last_pos) {
                int delta = static_cast<int>(static_cast<int16_t>(static_cast<uint16_t>(pos - last_pos)));
                last_pos  = pos;
                if (delta != 0) on_rotary_detents(delta);
            } else {
                last_pos = pos;
            }

            int tk = tilt_clock_to_dpad(d[4]);
            if (tk != tilt_key) {
                tilt_key = tk;
                if (tk > 0) on_tilt_press(tk);
            }

            bool push = (d[3] != 0);
            if (push != push_down) {
                push_down = push;
                if (push) on_center_push();
            }
        } else if ((fkt == 0xC47U || fkt == 0xC4FU) && n >= 1) {
            for (size_t i = 0; i < n && i < 7U; ++i) {
                bool p = (d[i] != 0);
                if (p != slot_down[i]) {
                    slot_down[i] = p;
                    if (p) on_console_slot_press(static_cast<int>(i));
                }
            }
        }
    }

    // ---- BMW F-Series 6WA Half-LCD Cluster HUDTerminal (MOST FB 82/00) ----
    bool hud_is_recent_copy_locked(uint16_t fkt, uint16_t handle, uint64_t now) const {
        for (int i = 0; i < 64; ++i) {
            if (hud_recent[i].ms > 0 && hud_recent[i].fkt == fkt && hud_recent[i].handle == handle &&
                now >= hud_recent[i].ms && (now - hud_recent[i].ms) <= 1800ULL) {
                return true;
            }
        }
        for (size_t i = 0; i < hud_in_flight.size(); ++i) {
            if (hud_in_flight[i].fkt == fkt && hud_in_flight[i].handle == handle) {
                return true;
            }
        }
        return false;
    }

    void enqueue_hud_call_locked(uint16_t fkt, const std::vector<uint8_t>& payload, bool after_replies = false) {
        if (payload.size() < 2) return;
        uint16_t h = hud6wa::rd_be16(payload.data());
        if (!hud6wa::is_allowed_handle(h)) return;
        if (fkt == hud6wa::kFktSwitchVisibility) {
            if (payload.size() < 4 || !hud6wa::is_allowed_handle(hud6wa::rd_be16(payload.data() + 2))) return;
        }
        if (hud_queue.size() >= 128U) {
            // Keep queue bounded if KOMBI stops replying
            hud_queue.pop_front();
        }
        QueuedHudCall q;
        q.fkt           = fkt;
        q.payload       = payload;
        q.after_replies = after_replies;
        hud_queue.push_back(q);
    }

    // Pop up to max_in_flight=4 ready calls under hud_mu, then send via DSI outside hud_mu (deadlock-free)
    void drain_hud_queue() {
        struct PendingTx {
            uint16_t             fkt;
            std::vector<uint8_t> payload;
            uint32_t             client_id;
            uint16_t             host_addr;
            uint16_t             self_addr;
            uint32_t             tag;
        };
        std::vector<PendingTx> to_send;

        const uint64_t now = mono_ms();
        pthread_mutex_lock(&hud_mu);
        // Expire any stale in-flight entry (>1500ms) so one lost MOST reply never stalls guidance
        for (size_t i = 0; i < hud_in_flight.size();) {
            if (now >= hud_in_flight[i].sent_ms && (now - hud_in_flight[i].sent_ms) > 1500ULL) {
                std::printf("[BMW-6WA] Reply timeout for fkt=0x%03X h=%u (continuing)\n",
                            hud_in_flight[i].fkt, hud_in_flight[i].handle);
                hud_in_flight.erase(hud_in_flight.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        const bool link_ready = dsi_attached && most_client_id != 0xffffffffU &&
                                most_self_addr >= 0x2000U && most_self_addr <= 0x2FFFU &&
                                hud_host_addr >= 0x0100U && hud_host_addr <= 0x0FFFU && !hud_factory_nav;
        if (link_ready) {
            static const size_t kMaxInFlight = 4U;
            while (!hud_queue.empty() && hud_in_flight.size() < kMaxInFlight) {
                const QueuedHudCall& front = hud_queue.front();
                if (front.after_replies && !hud_in_flight.empty()) {
                    break; // Respect F30 panelBeforeText barrier: wait for prior frame-on/off replies
                }
                PendingTx tx;
                tx.fkt       = front.fkt;
                tx.payload   = front.payload;
                tx.client_id = most_client_id;
                tx.host_addr = hud_host_addr;
                tx.self_addr = most_self_addr;
                tx.tag       = hud_tag_seq++;

                uint16_t h = hud6wa::rd_be16(tx.payload.data());
                hud_recent[hud_recent_idx].fkt    = tx.fkt;
                hud_recent[hud_recent_idx].handle = h;
                hud_recent[hud_recent_idx].ms     = now;
                hud_recent_idx = (hud_recent_idx + 1) % 64;

                InFlightHudCall inf;
                inf.fkt     = tx.fkt;
                inf.handle  = h;
                inf.sent_ms = now;
                hud_in_flight.push_back(inf);

                hud_queue.pop_front();
                to_send.push_back(tx);
            }
        }
        pthread_mutex_unlock(&hud_mu);

        for (size_t i = 0; i < to_send.size(); ++i) {
            const PendingTx& tx = to_send[i];
            std::vector<uint8_t> req;
            put_le32(req, tx.client_id);
            put_le32(req, 0U);                 // txType = 0
            put_le32(req, 1U);                 // varTag = 1 (TXControl)
            put_le32(req, 0U);                 // varVal = 0
            put_le16(req, tx.host_addr);       // dst = 6WA KOMBI MOST node
            put_le16(req, tx.self_addr);       // src = our registered MOST app deviceId
            req.push_back(hud6wa::kHudFBlock); // fblock = 0x82
            req.push_back(hud6wa::kHudInst);   // inst   = 0x00
            put_le16(req, tx.fkt);
            req.push_back(0x06U);              // opType = StartResultAck (6)
            req.push_back(0); req.push_back(0); req.push_back(0); // pad[3]
            put_le32(req, tx.tag);             // hdrTag
            put_le32(req, static_cast<uint32_t>(tx.payload.size()));
            req.insert(req.end(), tx.payload.begin(), tx.payload.end());
            if (!dsi_send_request(kReqProcessMessage, req)) {
                std::printf("[BMW-6WA] dsi_send_request FAILED for fkt=0x%03X\n", tx.fkt);
            }
        }
    }

    void maybe_probe_hud_size() {
        bool queued = false;
        pthread_mutex_lock(&hud_mu);
        if (!hud_size_queried && !hud_factory_nav &&
            most_self_addr >= 0x2000U && most_self_addr <= 0x2FFFU &&
            hud_host_addr >= 0x0100U && hud_host_addr <= 0x0FFFU) {
            hud_size_queried = true;
            enqueue_hud_call_locked(hud6wa::kFktGetSize, hud6wa::pl_get_size(hud6wa::kHandleBufA), false);
            queued = true;
        }
        pthread_mutex_unlock(&hud_mu);
        if (queued) {
            std::printf("[BMW-6WA] Probing cluster buffer size (ImageGetSize h=5)...\n");
            drain_hud_queue();
        }
    }

    void handle_hud82_message(uint16_t dst, uint16_t src, uint16_t fkt, uint8_t op,
                              const uint8_t* d, size_t n) {
        const uint64_t now = mono_ms();
        bool should_drain = false;
        pthread_mutex_lock(&hud_mu);
        const uint16_t host = hud_host_addr;
        const uint16_t self = most_self_addr;
        if (host == 0 || (src != host && dst != host)) {
            pthread_mutex_unlock(&hud_mu);
            return;
        }
        // Answer directly to us (ResultAck 0x0D, Status 0x0C, ProcessingAck 0x0B, ErrorAck 0x09, Error 0x0F)
        if (self != 0 && dst == self) {
            if (op == 0x0AU || op == 0x0BU) { // Processing / ProcessingAck -> still running
                pthread_mutex_unlock(&hud_mu);
                return;
            }
            const bool by_handle = (op != 0x0FU && n >= 2);
            const uint16_t h = by_handle ? hud6wa::rd_be16(d) : 0U;
            // Remove matching in-flight slot
            for (size_t i = 0; i < hud_in_flight.size(); ++i) {
                if (hud_in_flight[i].fkt == fkt && (!by_handle || hud_in_flight[i].handle == h)) {
                    hud_in_flight.erase(hud_in_flight.begin() + static_cast<ptrdiff_t>(i));
                    break;
                }
            }
            if (by_handle) {
                hud_recent[hud_recent_idx].fkt    = fkt;
                hud_recent[hud_recent_idx].handle = h;
                hud_recent[hud_recent_idx].ms     = now;
                hud_recent_idx = (hud_recent_idx + 1) % 64;
            }

            if ((op == 0x0DU || op == 0x0CU) && fkt == hud6wa::kFktGetSize && (n == 6 || n == 7)) {
                const uint8_t* sz = d + (n == 7 ? 3 : 2); // 6WA=6B, 6WB=7B with 0x01 prefix
                int w = static_cast<int>(hud6wa::rd_be16(sz));
                int hpx = static_cast<int>(hud6wa::rd_be16(sz + 2));
                if (w >= 24 && hpx >= 24 && w <= 1023 && hpx <= 1023) {
                    bool sz_changed = (hud_canvas_w != w || hud_canvas_h != hpx);
                    hud_canvas_w = w;
                    hud_canvas_h = hpx;
                    if (sz_changed) hud_last_scene_sig = 0;
                    hud6wa::Rect gb = hud6wa::fit_glyph_box(w, hpx);
                    std::printf("[BMW-6WA] Cluster ImageGetSize -> %dx%d (glyph=%d,%d..%d,%d)\n",
                                w, hpx, gb.x0, gb.y0, gb.x1, gb.y1);
                }
            } else if (op == 0x09U || op == 0x0FU) {
                std::snprintf(hud_last_err, sizeof(hud_last_err), "%s(0x%X) fkt=0x%03X h=%u d=%02X%02X",
                              op == 0x09U ? "ErrAck" : "Err", op, fkt, h,
                              n > 0 ? d[0] : 0, n > 1 ? d[1] : 0);
                if (hud_errs_logged < 24U) {
                    ++hud_errs_logged;
                    std::printf("[BMW-6WA] Cluster %s(0x%X) on fkt=0x%03X h=%u len=%u data=%02X %02X %02X %02X\n",
                                op == 0x09U ? "ErrorAck" : "Error", op, fkt, h, static_cast<unsigned>(n),
                                n > 0 ? d[0] : 0, n > 1 ? d[1] : 0, n > 2 ? d[2] : 0, n > 3 ? d[3] : 0);
                }
                if (fkt == hud6wa::kFktTextareaSetText && h == hud6wa::kHandleStreet && hud_allow_unicode) {
                    hud_allow_unicode = false;
                    hud_last_street.clear();
                    hud_dirty = true;
                    std::printf("[BMW-6WA] Cluster rejected Unicode street on h2 -> falling back to ASCII\n");
                } else if (fkt == hud6wa::kFktTextareaSetText && h == hud6wa::kHandleDistance && hud_allow_unicode_dist) {
                    hud_allow_unicode_dist = false;
                    hud_last_dist_num.clear();
                    hud_dirty = true;
                    std::printf("[BMW-6WA] Cluster rejected Unicode prefix on h3 -> falling back to numeric ASCII\n");
                } else if (fkt == hud6wa::kFktRemoveAllItems || fkt == hud6wa::kFktAddPolygon ||
                           fkt == hud6wa::kFktSwitchVisibility) {
                    hud_buf_clean[0] = false;
                    hud_buf_clean[1] = false;
                }
            } else if (op == 0x0DU && hud_acks_logged < 8U) {
                ++hud_acks_logged;
                std::printf("[BMW-6WA] ResultAck OK: fkt=0x%03X h=%u len=%u\n", fkt, h, static_cast<unsigned>(n));
            }
            should_drain = !hud_queue.empty();
            bool flush_dirty = (!should_drain && hud_in_flight.empty() && hud_dirty &&
                                (hud_nav_active || hud_last_frame_ms == 0 || (now - hud_last_frame_ms) >= 60ULL));
            if (flush_dirty) hud_dirty = false;
            pthread_mutex_unlock(&hud_mu);
            if (should_drain) drain_hud_queue();
            else if (flush_dirty) refresh_cluster_display();
            return;
        }

        // Ignore KOMBI's echo copy of our own recent call to BMW factory nav's address
        if (src == host && n >= 2 && hud_is_recent_copy_locked(fkt, hud6wa::rd_be16(d), now)) {
            pthread_mutex_unlock(&hud_mu);
            return;
        }

        // Otherwise, BMW factory navigation is actively using FB 82/00 -> yield immediately!
        if (fkt == hud6wa::kFktSetVisibility && n >= 3 && hud6wa::rd_be16(d) == hud6wa::kHandleFrame && d[2] == 0) {
            hud_factory_last_ms = now;
        } else if (fkt == hud6wa::kFktSetVisibility || fkt == hud6wa::kFktSwitchVisibility ||
                   fkt == hud6wa::kFktAddPolygon || fkt == hud6wa::kFktTextareaSetText) {
            if (!hud_factory_nav) {
                std::printf("[BMW-6WA] Factory BMW navigation detected on FB 82/00 (%04X->%04X fkt=0x%03X op=0x%X) -> yielding cluster\n",
                            src, dst, fkt, op);
            }
            hud_factory_nav     = true;
            hud_panel_on        = false;
            hud_buf_clean[0]    = false;
            hud_buf_clean[1]    = false;
            hud_factory_last_ms = now;
            hud_queue.clear();
            hud_in_flight.clear();
        }
        pthread_mutex_unlock(&hud_mu);
    }

    static std::string assist_type_label(int32_t assist_type, int32_t cam_speed, bool allow_cjk) {
        char buf[48];
        if (!allow_cjk) {
            if (cam_speed > 0) {
                std::snprintf(buf, sizeof(buf), "LIMIT %d", static_cast<int>(cam_speed));
                return buf;
            }
            return "CAMERA";
        }
        if (assist_type == 3) {
            if (cam_speed > 0) { std::snprintf(buf, sizeof(buf), "区间限速%d", static_cast<int>(cam_speed)); return buf; }
            return "区间测速";
        }
        if (assist_type == 2) return "闯红灯拍照";
        if (cam_speed > 0) {
            std::snprintf(buf, sizeof(buf), "限速%d", static_cast<int>(cam_speed));
            return buf;
        }
        return "电子眼";
    }

    static std::string utf8_truncate_chars(const std::string& s, size_t max_chars) {
        size_t i = 0, cnt = 0;
        const size_t n = s.size();
        while (i < n && cnt < max_chars) {
            unsigned char c = static_cast<unsigned char>(s[i]);
            size_t k = (c < 0x80U) ? 1U : ((c & 0xE0U) == 0xC0U) ? 2U : ((c & 0xF0U) == 0xE0U) ? 3U : 4U;
            if (i + k > n) break;
            i += k;
            ++cnt;
        }
        return s.substr(0, i);
    }

    static std::string format_trip_remain(int32_t total_m, int32_t time_s, bool allow_unicode) {
        std::string res;
        if (total_m > 0) {
            char db[24];
            if (total_m < 1000) {
                std::snprintf(db, sizeof(db), "%dm", static_cast<int>(total_m));
            } else if (total_m < 100000) {
                int tenths = (static_cast<int>(total_m) + 50) / 100;
                if ((tenths % 10) == 0) {
                    std::snprintf(db, sizeof(db), "%dkm", tenths / 10);
                } else {
                    std::snprintf(db, sizeof(db), "%d.%dkm", tenths / 10, tenths % 10);
                }
            } else {
                std::snprintf(db, sizeof(db), "%dkm", (static_cast<int>(total_m) + 500) / 1000);
            }
            res = db;
        }
        if (time_s > 0) {
            int mins = (static_cast<int>(time_s) + 30) / 60;
            if (mins < 1) mins = 1;
            char tb[24];
            if (mins < 60) {
                std::snprintf(tb, sizeof(tb), allow_unicode ? "%d分" : "%dm", mins);
            } else {
                int hrs = mins / 60;
                int rem = mins % 60;
                if (rem == 0) {
                    std::snprintf(tb, sizeof(tb), allow_unicode ? "%d时" : "%dh", hrs);
                } else {
                    std::snprintf(tb, sizeof(tb), allow_unicode ? "%d时%d分" : "%dh%dm", hrs, rem);
                }
            }
            if (!res.empty()) res += " ";
            res += tb;

            // Compute ETA clock (HH:MM). BMW CN-spec QNX runs UTC with TZ unset -> apply UTC+8 when TZ is unset!
            std::time_t now_ts = std::time(nullptr);
            if (now_ts > 1000000000L) {
                std::time_t eta_ts = now_ts + static_cast<std::time_t>(time_s);
                struct tm eta_tm;
                std::memset(&eta_tm, 0, sizeof(eta_tm));
                if (std::getenv("TZ") != nullptr) {
                    ::localtime_r(&eta_ts, &eta_tm);
                } else {
                    eta_ts += 8 * 3600; // Beijing / CST (UTC+8) on QNX hu-omap
                    ::gmtime_r(&eta_ts, &eta_tm);
                }
                char eb[12];
                std::snprintf(eb, sizeof(eb), "%02d:%02d", eta_tm.tm_hour, eta_tm.tm_min);
                if (!res.empty()) res += " ";
                res += eb;
            }
        }
        return res;
    }

    static size_t utf8_char_count(const std::string& s) {
        size_t i = 0, cnt = 0;
        const size_t n = s.size();
        while (i < n) {
            unsigned char c = static_cast<unsigned char>(s[i]);
            size_t k = (c < 0x80U) ? 1U : ((c & 0xE0U) == 0xC0U) ? 2U : ((c & 0xF0U) == 0xE0U) ? 3U : 4U;
            if (i + k > n) break;
            i += k;
            ++cnt;
        }
        return cnt;
    }

    // Unified 2-mode 6WA renderer (v1.2.4: Mode 1=Navigation Plan-A, Mode 2=Ultra-Fast Cruise)
    void refresh_cluster_display() {
        bool need_clear = false;
        bool need_drain = false;
        pthread_mutex_lock(&hud_mu);
        if (!hud_enabled || (!hud_streaming && !hud_nav_active && !hud_assist_active)) {
            need_clear = hud_panel_on;
            pthread_mutex_unlock(&hud_mu);
            if (need_clear) clear_cluster_nav();
            return;
        }
        if (hud_host_addr == 0 || hud_factory_nav) {
            static bool s_warned_no_hud = false;
            if (!s_warned_no_hud && (hud_nav_active || hud_assist_active)) {
                s_warned_no_hud = true;
                std::printf("[BMW-6WA] Skipping 6WA render: host=0x%04X factory_nav=%d\n",
                            hud_host_addr, hud_factory_nav ? 1 : 0);
            }
            pthread_mutex_unlock(&hud_mu);
            return;
        }

        if (!hud_size_queried) {
            hud_size_queried = true;
            enqueue_hud_call_locked(hud6wa::kFktGetSize, hud6wa::pl_get_size(hud6wa::kHandleBufA), false);
        }

        const bool nav_on    = hud_nav_active;
        const bool assist_on = hud_assist_active && (hud_assist_speed > 0 || hud_assist_dist_m > 0);
        const int  mode      = nav_on ? 1 : 2; // Strictly 2 modes: 1=Nav, 2=Cruise

        // Prepare clean vehicle status tags (Fuel % removed per user request; Range moved to h3/h4 as 续[xxx]km;
        // Exterior Temperature separated from canvas into h2 for ~4x faster speedometer updates!)
        std::string dist_num, dist_unit, line2;
        char temp_tag[20]  = "";
        char range_tag[28] = "";
        char batt_tag[24]  = "";
        char alt_tag[24]   = "";
        const bool has_temp = (hud_ext_temp_x10 >= -400 && hud_ext_temp_x10 <= 850);
        if (has_temp) {
            const int temp_c = (hud_ext_temp_x10 >= 0)
                ? ((hud_ext_temp_x10 + 5) / 10)
                : (-((-hud_ext_temp_x10 + 5) / 10));
            if (hud_allow_unicode) std::snprintf(temp_tag, sizeof(temp_tag), "%d°C", temp_c);
            else                   std::snprintf(temp_tag, sizeof(temp_tag), "%dC", temp_c);
        }
        if (hud_fuel_range_km > 0) {
            std::snprintf(range_tag, sizeof(range_tag), "%dkm", hud_fuel_range_km);
        }
        if (hud_battery_pct >= 0 && hud_battery_pct <= 100) {
            if (hud_allow_unicode) std::snprintf(batt_tag, sizeof(batt_tag), "电%d%%", hud_battery_pct);
            else                   std::snprintf(batt_tag, sizeof(batt_tag), "B%d%%", hud_battery_pct);
        }
        if (hud_altitude_m >= -500 && hud_altitude_m <= 9000) {
            if (hud_allow_unicode) std::snprintf(alt_tag, sizeof(alt_tag), "海拔%dm", hud_altitude_m);
            else                   std::snprintf(alt_tag, sizeof(alt_tag), "%dm", hud_altitude_m);
        }

        if (mode == 1) {
            // Mode 1 (Navigation - Plan A):
            //   Canvas (h5/h6): Top-left Speed-Limit Sign (when provided) + Large Main Turn Arrow
            //   h3/h4:          Next-turn remaining distance (e.g. "350 m" / "1.2 km")
            //   h2:             Road name + Destination remaining distance/time/ETA (only if phone provides real
            //                   trip totals distinct from next-turn distance; OPPO Car+ currently mirrors next-turn
            //                   into field 4 and omits field 7, so show road name + vehicle temp/range cleanly!)
            hud6wa::format_distance(hud_nav_dist_m, &dist_num, &dist_unit);
            const bool has_real_trip = (hud_nav_time_s > 0) ||
                                       (hud_nav_total_m > 0 && hud_nav_total_m > hud_nav_dist_m + 100);
            std::string trip_remain = has_real_trip
                ? format_trip_remain(hud_nav_total_m, hud_nav_time_s, hud_allow_unicode)
                : std::string();
            if (!trip_remain.empty()) {
                if (!hud_nav_road.empty()) {
                    const size_t trip_chars = utf8_char_count(trip_remain);
                    size_t road_cap = (trip_chars + 2U < 24U) ? (24U - trip_chars - 1U) : 4U;
                    if (road_cap > 5U) road_cap = 5U;
                    line2 = utf8_truncate_chars(hud_nav_road, road_cap) + " " + trip_remain;
                } else {
                    line2 = trip_remain;
                }
            } else if (!hud_nav_road.empty()) {
                line2 = utf8_truncate_chars(hud_nav_road, 16U);
                if (temp_tag[0])  { line2 += " "; line2 += temp_tag; }
                if (range_tag[0]) { line2 += " "; line2 += range_tag; }
            } else if (assist_on && hud_assist_speed > 0) {
                line2 = assist_type_label(hud_assist_type, hud_assist_speed, hud_allow_unicode);
            } else if (temp_tag[0]) {
                line2 = temp_tag;
            }
        } else {
            // Mode 2 (Cruise):
            //   Canvas (h5/h6): Speed-ONLY huge 7-seg speedometer (+ left Speed-Limit Sign when active) -> ~4x faster!
            //   h3/h4 (giant):  Pure numeric range e.g. "243 km" (NO "续" character -> clean OEM alignment!)
            //                   (or camera countdown distance if speed-camera distance active)
            //   h2 (small):     "5°C 电74% 海拔520m" (temperature separated from canvas!)
            auto append_part = [](std::string& dst, const char* part) {
                if (!part || !part[0]) return;
                if (!dst.empty()) dst += " ";
                dst += part;
            };
            if (assist_on && hud_assist_dist_m > 0) {
                hud6wa::format_distance(hud_assist_dist_m, &dist_num, &dist_unit);
                if (hud_assist_speed <= 0) {
                    std::string al = assist_type_label(hud_assist_type, 0, hud_allow_unicode);
                    append_part(line2, al.c_str());
                }
                append_part(line2, range_tag);
                append_part(line2, temp_tag);
                append_part(line2, batt_tag);
                if (line2.empty()) {
                    std::string al = assist_type_label(hud_assist_type, hud_assist_speed, hud_allow_unicode);
                    append_part(line2, al.c_str());
                }
            } else if (hud_fuel_range_km > 0) {
                char rb[16];
                std::snprintf(rb, sizeof(rb), "%d", hud_fuel_range_km);
                dist_num  = rb;
                dist_unit = "km";
                append_part(line2, temp_tag);
                append_part(line2, batt_tag);
                append_part(line2, alt_tag);
            } else {
                dist_num  = "";
                dist_unit = "";
                append_part(line2, temp_tag);
                append_part(line2, batt_tag);
                append_part(line2, alt_tag);
            }
        }

        // Compute compact scene signature so polygons redraw ONLY when vector artwork actually changes
        // (Temperature is now in h2 text, NOT in scene_sig -> temp changes never redraw vector canvas!)
        const int spd_sig  = (mode == 2) ? ((hud_car_speed_kmh >= 0) ? hud_car_speed_kmh : 0) : 0;
        uint64_t scene_sig = 1469598103934665603ULL;
        auto mix = [&scene_sig](uint64_t v) { scene_sig = (scene_sig ^ v) * 1099511628211ULL; };
        mix(static_cast<uint64_t>(mode));
        mix(static_cast<uint64_t>(mode == 1 ? hud_nav_turn : 0));
        mix(static_cast<uint64_t>(assist_on ? hud_assist_speed : 0));
        mix(static_cast<uint64_t>(spd_sig));
        mix(static_cast<uint64_t>(hud_canvas_w));
        mix(static_cast<uint64_t>(hud_canvas_h));

        const bool first_show       = !hud_panel_on;
        const bool want_dist_vis    = (!dist_num.empty() || !dist_unit.empty());
        const bool dist_vis_changed = first_show || (want_dist_vis != hud_dist_visible);
        const bool scene_changed    = first_show || (scene_sig != hud_last_scene_sig);
        const bool num_changed      = first_show || (want_dist_vis && dist_num != hud_last_dist_num);
        const bool unit_changed     = first_show || (want_dist_vis && dist_unit != hud_last_dist_unit);
        const bool road_changed     = first_show || (line2 != hud_last_street);

        if (!scene_changed && !dist_vis_changed && !num_changed && !unit_changed && !road_changed) {
            pthread_mutex_unlock(&hud_mu);
            return;
        }

        // STRICT SINGLE-FRAME DOUBLE-BUFFER GATE:
        // Never enqueue a new vector frame while the previous frame is still drawing on MOST!
        // Prevents BufA/BufB race & queue truncation that caused garbled overlapping 7-segment digits.
        if (!hud_queue.empty() || !hud_in_flight.empty()) {
            hud_dirty = true;
            pthread_mutex_unlock(&hud_mu);
            return;
        }

        const uint64_t now_draw = mono_ms();
        if (scene_changed) {
            const uint16_t shown      = hud_visible_buf;
            const uint16_t hidden     = (shown == hud6wa::kHandleBufB) ? hud6wa::kHandleBufA : hud6wa::kHandleBufB;
            const int      shown_idx  = (shown == hud6wa::kHandleBufB) ? 1 : 0;
            const int      hidden_idx = (hidden == hud6wa::kHandleBufB) ? 1 : 0;
            const auto polys = hud6wa::build_6wa_scene(
                nav_on, hud_nav_turn, assist_on, hud_assist_speed,
                hud_car_speed_kmh, hud_canvas_w, hud_canvas_h);

            // Step 1: Only clear hidden buffer if not ALREADY cleared at end of previous frame!
            // Skipping redundant RemoveAllItems saves 1 full serial MOST round-trip on every speed update!
            bool wait_clear = false;
            if (!hud_buf_clean[hidden_idx]) {
                enqueue_hud_call_locked(hud6wa::kFktRemoveAllItems, hud6wa::pl_remove_all(hidden), true);
                wait_clear = true;
            }
            int cur_color = -1;
            for (size_t i = 0; i < polys.size(); ++i) {
                if (static_cast<int>(polys[i].color) != cur_color) {
                    cur_color = static_cast<int>(polys[i].color);
                    enqueue_hud_call_locked(hud6wa::kFktSetFillColor,
                                            hud6wa::pl_handle_u8(hidden, polys[i].color), wait_clear);
                    wait_clear = false;
                }
                enqueue_hud_call_locked(hud6wa::kFktAddPolygon,
                                        hud6wa::pl_add_polygon(hidden, static_cast<uint16_t>(i), polys[i].pts),
                                        wait_clear);
                wait_clear = false;
            }
            // Step 2: Wait for ALL AddPolygon(hidden) replies BEFORE atomically swapping hidden onto screen!
            enqueue_hud_call_locked(hud6wa::kFktSwitchVisibility,
                                    hud6wa::pl_switch_visibility(shown, hidden), true);
            // Step 3: Wait for SwitchVisibility BEFORE clearing the now-hidden old buffer (so next frame starts clean!)
            enqueue_hud_call_locked(hud6wa::kFktRemoveAllItems,
                                    hud6wa::pl_remove_all(shown), true);
            hud_buf_clean[hidden_idx] = false;
            hud_buf_clean[shown_idx]  = true;
            hud_visible_buf           = hidden;
            hud_last_scene_sig        = scene_sig;
            hud_last_frame_ms         = now_draw;
            hud_speed_redraw_ms       = now_draw;
        }

        bool need_text_barrier = false;
        if (first_show) {
            enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleFrame, true), false);
            enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleStreet, true), false);
            enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleDistance, want_dist_vis), false);
            enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleUnit, want_dist_vis), false);
            hud_panel_on      = true;
            hud_dist_visible  = want_dist_vis;
            need_text_barrier = true;
            std::printf("[BMW-6WA] Cluster ON (mode=%d node=0x%04X buf=%dx%d h2='%s' h3='%s' h4='%s' range=%dkm)\n",
                        mode, hud_host_addr, hud_canvas_w, hud_canvas_h, line2.c_str(),
                        dist_num.c_str(), dist_unit.c_str(), hud_fuel_range_km);
        } else if (dist_vis_changed) {
            enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleDistance, want_dist_vis), false);
            enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleUnit, want_dist_vis), false);
            hud_dist_visible  = want_dist_vis;
            need_text_barrier = want_dist_vis;
        }

        if (road_changed) {
            enqueue_hud_call_locked(hud6wa::kFktTextareaSetText,
                                    hud6wa::pl_set_text(hud6wa::kHandleStreet, line2, hud_allow_unicode, 28),
                                    need_text_barrier);
            need_text_barrier = false;
            hud_last_street   = line2;
        }
        if (want_dist_vis && (num_changed || dist_vis_changed)) {
            enqueue_hud_call_locked(hud6wa::kFktTextareaSetText,
                                    hud6wa::pl_set_text(hud6wa::kHandleDistance, dist_num, hud_allow_unicode_dist, 8),
                                    need_text_barrier);
            need_text_barrier = false;
            hud_last_dist_num = dist_num;
        } else if (!want_dist_vis) {
            hud_last_dist_num.clear();
        }
        if (want_dist_vis && (unit_changed || dist_vis_changed)) {
            enqueue_hud_call_locked(hud6wa::kFktTextareaSetText,
                                    hud6wa::pl_set_text(hud6wa::kHandleUnit, dist_unit, false, 6),
                                    need_text_barrier);
            hud_last_dist_unit = dist_unit;
        } else if (!want_dist_vis) {
            hud_last_dist_unit.clear();
        }

        if (first_show || road_changed || dist_vis_changed || num_changed) {
            FILE* df = std::fopen("/dev/shmem/nbt-carlink-6wa-diag", "w");
            if (df) {
                std::fprintf(df, "6WA mode=%d buf=%dx%d uni=%d/%d h2='%s' h3='%s' h4='%s' navTotal=%dm navTime=%ds assist=%d@%dm errs=%u lastErr='%s'\n",
                             mode, hud_canvas_w, hud_canvas_h, hud_allow_unicode ? 1 : 0, hud_allow_unicode_dist ? 1 : 0,
                             line2.c_str(), dist_num.c_str(), dist_unit.c_str(),
                             static_cast<int>(hud_nav_total_m), static_cast<int>(hud_nav_time_s),
                             static_cast<int>(hud_assist_speed), static_cast<int>(hud_assist_dist_m),
                             hud_errs_logged, hud_last_err);
                std::fclose(df);
            }
        }
        need_drain = true;
        pthread_mutex_unlock(&hud_mu);
        if (need_drain) drain_hud_queue();
    }

    void update_cluster_nav(bool active, int32_t next_turn, int32_t remain_dist_m,
                            int32_t total_dist_m, int32_t remain_time_s, const std::string& road_name) {
        const uint64_t now = mono_ms();
        pthread_mutex_lock(&hud_mu);
        hud_nav_active = active;
        if (active) {
            hud_nav_turn    = next_turn;
            hud_nav_dist_m  = remain_dist_m;
            hud_nav_total_m = total_dist_m;
            hud_nav_time_s  = remain_time_s;
            hud_nav_road    = road_name;
            hud_nav_ms      = now;
        } else {
            hud_nav_total_m = 0;
            hud_nav_time_s  = 0;
            hud_nav_road.clear();
            hud_nav_ms = 0;
        }
        pthread_mutex_unlock(&hud_mu);
        refresh_cluster_display();
    }

    void update_cluster_assist(bool active, int32_t assistant_type, int32_t camera_speed, int32_t remain_dist_m) {
        const uint64_t now = mono_ms();
        pthread_mutex_lock(&hud_mu);
        hud_assist_active = active;
        if (active) {
            hud_assist_type   = assistant_type;
            hud_assist_speed  = camera_speed;
            hud_assist_dist_m = remain_dist_m;
            hud_assist_ms     = now;
        } else {
            hud_assist_speed  = 0;
            hud_assist_dist_m = 0;
            hud_assist_ms     = 0;
        }
        pthread_mutex_unlock(&hud_mu);
        refresh_cluster_display();
    }

    void set_cluster_fuel(int fuel_pct, int range_km) {
        pthread_mutex_lock(&hud_mu);
        bool changed = (hud_fuel_pct != fuel_pct || hud_fuel_range_km != range_km);
        hud_fuel_pct      = fuel_pct;
        hud_fuel_range_km = range_km;
        pthread_mutex_unlock(&hud_mu);
        if (changed) {
            std::printf("[BMW-6WA] Fuel updated: %d%% (range=%dkm)\n", fuel_pct, range_km);
            refresh_cluster_display();
        }
    }

    void set_cluster_battery(int battery_pct) {
        if (battery_pct < 0 || battery_pct > 100) return;
        pthread_mutex_lock(&hud_mu);
        bool changed = (hud_battery_pct != battery_pct);
        hud_battery_pct = battery_pct;
        pthread_mutex_unlock(&hud_mu);
        if (changed) {
            std::printf("[BMW-6WA] Battery SOC updated: %d%%\n", battery_pct);
            refresh_cluster_display();
        }
    }

    void set_cluster_ext_temp(int temp_c_x10) {
        if (temp_c_x10 < -400 || temp_c_x10 > 850) return;
        const int new_c = (temp_c_x10 >= 0) ? ((temp_c_x10 + 5) / 10) : (-((-temp_c_x10 + 5) / 10));
        bool need_refresh = false;
        bool log_it = false;
        pthread_mutex_lock(&hud_mu);
        const bool had = (hud_ext_temp_x10 >= -400 && hud_ext_temp_x10 <= 850);
        const int old_c = had
            ? ((hud_ext_temp_x10 >= 0) ? ((hud_ext_temp_x10 + 5) / 10) : (-((-hud_ext_temp_x10 + 5) / 10)))
            : -999;
        if (!had || old_c != new_c) {
            log_it = true;
            if (hud_enabled && hud_streaming && !hud_nav_active) need_refresh = true;
        }
        hud_ext_temp_x10 = temp_c_x10;
        pthread_mutex_unlock(&hud_mu);
        if (log_it) {
            std::printf("[BMW-6WA] Exterior temperature updated: %d.%d C (-> %d C)\n",
                        temp_c_x10 / 10, (temp_c_x10 < 0 ? -temp_c_x10 : temp_c_x10) % 10, new_c);
        }
        if (need_refresh) {
            refresh_cluster_display();
        }
    }

    void set_cluster_streaming(bool streaming) {
        pthread_mutex_lock(&hud_mu);
        hud_streaming = streaming;
        if (!streaming) {
            hud_nav_active    = false;
            hud_assist_active = false;
            hud_nav_road.clear();
        }
        pthread_mutex_unlock(&hud_mu);
        refresh_cluster_display();
    }

    void set_cluster_enabled(bool enabled) {
        pthread_mutex_lock(&hud_mu);
        hud_enabled = enabled;
        pthread_mutex_unlock(&hud_mu);
        std::printf("[BMW-6WA] 6WA display setting -> %s\n", enabled ? "ON" : "OFF");
        refresh_cluster_display();
    }

    void clear_cluster_nav() {
        bool queued = false;
        pthread_mutex_lock(&hud_mu);
        if (hud_host_addr == 0 || !hud_panel_on || hud_factory_nav) {
            hud_panel_on       = false;
            hud_last_scene_sig = 0;
            hud_queue.clear();
            pthread_mutex_unlock(&hud_mu);
            return;
        }
        hud_queue.clear();
        enqueue_hud_call_locked(hud6wa::kFktRemoveAllItems, hud6wa::pl_remove_all(hud6wa::kHandleBufA), false);
        enqueue_hud_call_locked(hud6wa::kFktRemoveAllItems, hud6wa::pl_remove_all(hud6wa::kHandleBufB), false);
        enqueue_hud_call_locked(hud6wa::kFktSwitchVisibility,
                                hud6wa::pl_switch_visibility(hud6wa::kHandleBufA, hud6wa::kHandleBufB), false);
        enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleStreet, false), false);
        enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleDistance, false), false);
        enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleUnit, false), false);
        enqueue_hud_call_locked(hud6wa::kFktSetVisibility, hud6wa::pl_set_visibility(hud6wa::kHandleFrame, false), true);
        hud_panel_on       = false;
        hud_dist_visible   = false;
        hud_buf_clean[0]   = false;
        hud_buf_clean[1]   = false;
        hud_visible_buf    = hud6wa::kHandleBufB;
        hud_last_scene_sig = 0;
        hud_last_dist_num.clear();
        hud_last_dist_unit.clear();
        hud_last_street.clear();
        queued = true;
        std::printf("[BMW-6WA] Cluster guidance cleared cleanly\n");
        pthread_mutex_unlock(&hud_mu);
        if (queued) drain_hud_queue();
    }

    void check_hud_timeout_tick() {
        const uint64_t now = mono_ms();
        bool need_refresh = false;
        bool has_pending  = false;
        pthread_mutex_lock(&hud_mu);
        if (hud_factory_nav && hud_factory_last_ms > 0 && (now - hud_factory_last_ms) > 8000ULL) {
            hud_factory_nav = false;
            need_refresh    = true;
            std::printf("[BMW-6WA] Factory BMW navigation quiet >8s -> cluster available again\n");
        }
        if (hud_assist_active && hud_assist_ms > 0 && (now - hud_assist_ms) > 12000ULL) {
            hud_assist_active = false;
            hud_assist_speed  = 0;
            hud_assist_dist_m = 0;
            need_refresh      = true;
        }
        if (hud_nav_active && hud_nav_ms > 0 && (now - hud_nav_ms) > 45000ULL) {
            hud_nav_active = false;
            hud_nav_road.clear();
            need_refresh   = true;
        }
        has_pending = (!hud_queue.empty() || !hud_in_flight.empty());
        if (!has_pending && hud_dirty &&
            (hud_nav_active || hud_last_frame_ms == 0 || (now - hud_last_frame_ms) >= 80ULL)) {
            hud_dirty    = false;
            need_refresh = true;
        }
        pthread_mutex_unlock(&hud_mu);
        if (need_refresh) {
            refresh_cluster_display();
        } else if (has_pending) {
            drain_hud_queue();
        }
        // Auto-release RVC preemption 10s after leaving Reverse gear if car stays below 15 km/h
        if (rvc_yielded && !in_reverse_gear && rvc_left_rev_ms > 0 && (now - rvc_left_rev_ms) >= 10000ULL) {
            rvc_yielded     = false;
            rvc_left_rev_ms = 0;
            std::printf("[BMW-RVC] 10s after leaving Reverse -> restoring CarLife+ fullscreen\n");
            if (cbs.on_rvc_preempt) cbs.on_rvc_preempt(false);
        }
    }

    bool start_most_observer() {
#ifdef __QNX_NBT_EVO__
        std::string err;
        if (!ensure_colibry_loaded(&err)) {
            std::fprintf(stderr, "[BMW-MOST] Colibry DSI unavailable (%s); knob relies on RHMI IPC\n", err.c_str());
            return false;
        }
        dsi_conn = std::calloc(1, 0x8c + 64);
        dsi_cli  = static_cast<char*>(std::calloc(1, 0x14c + 64));
        dsi_vtbl = static_cast<void**>(std::calloc(32, sizeof(void*)));
        if (!dsi_conn || !dsi_cli || !dsi_vtbl) return false;

        g_dsi_syms.conn_ctor(dsi_conn);
        g_dsi_syms.cli_ctor(dsi_cli, "DSYSMOSTServer", "MOSTSubSystem", 4, 5);

        std::memcpy(dsi_vtbl, static_cast<char*>(g_dsi_syms.vtable) + 8, 32 * sizeof(void*));
        dsi_vtbl[3] = reinterpret_cast<void*>(&Impl::on_dsi_attached_tramp);
        dsi_vtbl[4] = reinterpret_cast<void*>(&Impl::on_dsi_detached_tramp);
        dsi_vtbl[7] = reinterpret_cast<void*>(&Impl::on_dsi_data_tramp);
        *reinterpret_cast<void***>(dsi_cli) = dsi_vtbl;

        s_active_instance = this;
        int add_rc = g_dsi_syms.conn_add(dsi_conn, dsi_cli);

        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_t tid;
        bool ok = (pthread_create(&tid, &at, &Impl::dsi_thread_entry, this) == 0);
        pthread_attr_destroy(&at);
        std::printf("[BMW-MOST] Observer started (connAdd=%d, thread=%s)\n", add_rc, ok ? "OK" : "FAIL");
        return ok;
#else
        return false;
#endif
    }
};

BmwInputManager::Impl* BmwInputManager::Impl::s_active_instance = nullptr;

BmwInputManager::BmwInputManager(const DaemonConfig& cfg, bool has_touchscreen, const BmwInputCallbacks& cbs)
    : impl_(new Impl(cfg, has_touchscreen, cbs)) {}

BmwInputManager::~BmwInputManager() {
    stop();
    delete impl_;
}

bool BmwInputManager::start() {
    if (impl_->running) return true;
    impl_->running = true;

    // Always start the UDP 30567 listener (even on retrofitted touch CIDs where carplay.ini lacked touch_screen;
    // it binds ONLY while CarLife+ surface 1283 is visible and stays idle at 0% CPU if no touch packets arrive!)
    if (pthread_create(&impl_->touch_thread, nullptr, &Impl::touch_thread_entry, impl_) == 0) {
        impl_->touch_thread_started = true;
    }

    impl_->start_most_observer();
    return true;
}

void BmwInputManager::stop() {
    if (!impl_->running) return;
    impl_->clear_cluster_nav();
    impl_->running = false;
    if (Impl::s_active_instance == impl_) {
        Impl::s_active_instance = nullptr;
    }
    if (impl_->touch_thread_started) {
        pthread_join(impl_->touch_thread, nullptr);
        impl_->touch_thread_started = false;
    }
}

void BmwInputManager::on_timer_tick() {
    if (impl_ && impl_->running) {
        impl_->check_ptt_hold_tick();
        impl_->check_hud_timeout_tick();
    }
}

void BmwInputManager::update_cluster_nav(bool active, int32_t next_turn, int32_t remain_dist_m,
                                         int32_t total_dist_m, int32_t remain_time_s,
                                         const std::string& road_name) {
    if (impl_ && impl_->running) {
        impl_->update_cluster_nav(active, next_turn, remain_dist_m, total_dist_m, remain_time_s, road_name);
    }
}

void BmwInputManager::update_cluster_assist(bool active, int32_t assistant_type, int32_t camera_speed,
                                            int32_t remain_dist_m) {
    if (impl_ && impl_->running) {
        impl_->update_cluster_assist(active, assistant_type, camera_speed, remain_dist_m);
    }
}

void BmwInputManager::set_cluster_fuel(int fuel_pct, int range_km) {
    if (impl_) {
        impl_->set_cluster_fuel(fuel_pct, range_km);
    }
}

void BmwInputManager::set_cluster_battery(int battery_pct) {
    if (impl_) {
        impl_->set_cluster_battery(battery_pct);
    }
}

void BmwInputManager::set_cluster_ext_temp(int temp_c_x10) {
    if (impl_) {
        impl_->set_cluster_ext_temp(temp_c_x10);
    }
}

void BmwInputManager::set_cluster_streaming(bool streaming) {
    if (impl_) {
        impl_->set_cluster_streaming(streaming);
    }
}

void BmwInputManager::set_cluster_enabled(bool enabled) {
    if (impl_) {
        impl_->set_cluster_enabled(enabled);
    }
}

void BmwInputManager::set_rvc_auto_yield_enabled(bool enabled) {
    if (impl_) {
        impl_->rvc_auto_yield_enabled = enabled;
        std::printf("[BMW-RVC] Auto-yield setting -> %s\n", enabled ? "ON" : "OFF");
    }
}

void BmwInputManager::set_car_sensor_feed_enabled(bool enabled) {
    if (impl_) {
        impl_->car_sensor_feed_enabled = enabled;
        std::printf("[BMW-SENSOR] Car Speed+GPS feed setting -> %s\n", enabled ? "ON" : "OFF");
    }
}

void BmwInputManager::clear_cluster_nav() {
    if (impl_) {
        impl_->clear_cluster_nav();
    }
}

bool BmwInputManager::is_cluster_hud_ready(uint16_t* out_host_addr) const {
    if (!impl_) return false;
    pthread_mutex_lock(&impl_->hud_mu);
    uint16_t h = impl_->hud_host_addr;
    bool ok = (h >= 0x0100U && h <= 0x0FFFU &&
               impl_->most_self_addr >= 0x2000U && impl_->most_self_addr <= 0x2FFFU &&
               !impl_->hud_factory_nav);
    pthread_mutex_unlock(&impl_->hud_mu);
    if (out_host_addr) *out_host_addr = h;
    return ok;
}

bool BmwInputManager::probe_input(std::string* out_report) {
    std::string dsi_err;
    bool dsi_ok = ensure_colibry_loaded(&dsi_err);
    int touch_sock = bind_touch_udp_port(kBmwTouchUdpPort);
    bool touch_ok = (touch_sock >= 0);
    if (touch_sock >= 0) ::close(touch_sock);

    if (out_report) {
        *out_report = std::string("UDP30567=") + (touch_ok ? "OK" : "FAIL") +
                      " MOST_DSI=" + (dsi_ok ? "OK(libsys_dsi_colibry.cpp-ne.so.8)" : dsi_err);
    }
    return touch_ok && dsi_ok;
}

} // namespace carlink
