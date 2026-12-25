#include "mmr_video_sink.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>

#ifdef __QNX_NBT_EVO__
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#endif

namespace carlink {
namespace media {

namespace {

// Runtime-loaded QNX mm-renderer & libstrm ABI (matches BMW NBT EVO CarPlay / NBT-AAD)
typedef void* (*fn_mmr_connect_t)(const char*);
typedef void  (*fn_mmr_disconnect_t)(void*);
typedef void* (*fn_mmr_context_create_t)(void*, const char*, unsigned, mode_t);
typedef void* (*fn_mmr_context_open_t)(void*, const char*);
typedef int   (*fn_mmr_context_close_t)(void*);
typedef int   (*fn_mmr_context_destroy_t)(void*);
typedef int   (*fn_mmr_context_parameters_t)(void*, void*);
typedef int   (*fn_mmr_output_attach_t)(void*, const char*, const char*);
typedef int   (*fn_mmr_output_parameters_t)(void*, int, void*);
typedef int   (*fn_mmr_input_attach_t)(void*, const char*, const char*);
typedef int   (*fn_mmr_input_parameters_t)(void*, void*);
typedef int   (*fn_mmr_speed_set_t)(void*, int);
typedef int   (*fn_mmr_play_t)(void*);
typedef int   (*fn_mmr_stop_t)(void*);
typedef const void* (*fn_mmr_error_info_t)(void*);

typedef void* (*fn_strm_dict_new_t)(void);
typedef void* (*fn_strm_dict_set_t)(void*, const char*, const char*);

// Runtime-loaded QNX Screen API (exact BMW NBT EVO libscreen.so property IDs verified on hu-omap)
enum {
    kScreenAppContext      = 0,
    kScreenAppWindow       = 0,
    kScreenPropDisplay     = 11,
    kScreenPropFormat      = 14,
    kScreenPropIdString    = 20,
    kScreenPropPosition    = 35,
    kScreenPropRenderBufs  = 37,
    kScreenPropSourceSize  = 40,
    kScreenPropVisible     = 43,
    kScreenPropUsage       = 48,
    kScreenPropZorder      = 54,
    kScreenPropDispCount   = 59,
    kScreenPropDisplays    = 60,
    kScreenFormatRgba8888  = 8,
    kScreenUsageVideo      = (1 << 3),
    kScreenZorderActive    = 2000,
    kScreenZorderHidden    = -1000
};

typedef int (*fn_screen_create_context_t)(void**, int);
typedef int (*fn_screen_destroy_context_t)(void*);
typedef int (*fn_screen_create_window_type_t)(void**, void*, int);
typedef int (*fn_screen_destroy_window_t)(void*);
typedef int (*fn_screen_create_window_group_t)(void*, const char*);
typedef int (*fn_screen_create_window_buffers_t)(void*, int);
typedef int (*fn_screen_get_context_property_iv_t)(void*, int, int*);
typedef int (*fn_screen_get_context_property_pv_t)(void*, int, void**);
typedef int (*fn_screen_set_window_property_iv_t)(void*, int, const int*);
typedef int (*fn_screen_set_window_property_cv_t)(void*, int, int, const char*);
typedef int (*fn_screen_set_window_property_pv_t)(void*, int, void**);
typedef int (*fn_screen_get_window_property_pv_t)(void*, int, void**);
typedef int (*fn_screen_fill_t)(void*, void*, const int*);
typedef int (*fn_screen_post_window_t)(void*, void*, int, const int*, int);

struct MdevHeader {
    uint32_t rsvd0, rsvd1, rsvd2, rsvd3;
    uint32_t msg_code;
    uint32_t payload_len;
};

struct MdevFormatPayload {
    uint32_t magic;  // 2
    uint32_t fourcc; // 'H264' (0x48323634)
    uint32_t width;
    uint32_t height;
    uint32_t depth;  // 16
    uint32_t fps;
    uint32_t rsvd0;
    uint32_t rsvd1;
};

void write_overlay_shmem(bool visible) {
    FILE* fp = std::fopen(kShmemOverlayFile, "w");
    if (fp) {
        std::fputs(visible ? "STREAMING\n" : "HIDDEN\n", fp);
        std::fclose(fp);
    }
}

bool parse_xy_pair(const char* line, int* out_x, int* out_y) {
    if (!line) return false;
    const char* xp = std::strstr(line, "x=");
    const char* yp = xp ? std::strstr(xp, "y=") : nullptr;
    if (!xp || !yp) return false;
    if (out_x) *out_x = std::atoi(xp + 2);
    if (out_y) *out_y = std::atoi(yp + 2);
    return true;
}

bool parse_region_quad(const char* line, int* out_x, int* out_y, int* out_w, int* out_h) {
    if (!line) return false;
    const char* xp = std::strstr(line, "x=");
    const char* yp = xp ? std::strstr(xp, "y=") : nullptr;
    const char* wp = yp ? std::strstr(yp, "w=") : nullptr;
    const char* hp = wp ? std::strstr(wp, "h=") : nullptr;
    if (!xp || !yp || !wp || !hp) return false;
    if (out_x) *out_x = std::atoi(xp + 2);
    if (out_y) *out_y = std::atoi(yp + 2);
    if (out_w) *out_w = std::atoi(wp + 2);
    if (out_h) *out_h = std::atoi(hp + 2);
    return true;
}

bool is_high_profile(uint32_t p) {
    switch (p) {
        case 100: case 110: case 122: case 244: case 44:
        case 83:  case 86:  case 118: case 128: case 138:
        case 139: case 134: case 135:
            return true;
        default:
            return false;
    }
}

struct SpsBitReader {
    const uint8_t* data;
    size_t         bits;
    size_t         pos;
    bool           ok;

    SpsBitReader(const uint8_t* d, size_t len)
        : data(d), bits(len * 8), pos(0), ok(true) {}

    uint32_t bit() {
        if (!ok || pos >= bits) {
            ok = false;
            return 0;
        }
        uint32_t b = (static_cast<uint32_t>(data[pos >> 3]) >> (7 - (pos & 7))) & 1U;
        ++pos;
        return b;
    }

    uint32_t u(unsigned n) {
        uint32_t v = 0;
        for (unsigned i = 0; i < n; ++i) {
            v = (v << 1) | bit();
        }
        return v;
    }

    uint32_t ue() {
        unsigned lz = 0;
        while (ok && bit() == 0) {
            ++lz;
            if (lz > 31) {
                ok = false;
                return 0;
            }
        }
        if (!ok) return 0;
        if (lz == 0) return 0;
        return ((1U << lz) - 1U) + u(lz);
    }

    int32_t se() {
        uint32_t k = ue();
        if ((k & 1U) != 0) return static_cast<int32_t>((k + 1U) >> 1);
        return -static_cast<int32_t>(k >> 1);
    }

    void skip_scaling_list(unsigned sz) {
        int32_t last = 8;
        int32_t next = 8;
        for (unsigned j = 0; j < sz && ok; ++j) {
            if (next != 0) {
                int32_t delta = se();
                next = (last + delta + 256) % 256;
                if (next < 0) next += 256;
            }
            last = (next == 0) ? last : next;
        }
    }
};

#ifdef __QNX_NBT_EVO__
static const char* const kMmrExePath    = "/opt/conn/bin/carplay/mm-renderer";
static const char* const kMmrMarkerFile = "/dev/shmem/nbt-carlink-mmr.pid";

bool is_mmr_process_running() {
    FILE* p = ::popen("unset LD_PRELOAD; pidin -F '%a %A' 2>/dev/null", "r");
    if (!p) return false;
    char line[512];
    bool found = false;
    while (std::fgets(line, sizeof(line), p)) {
        if (std::strstr(line, "/carplay/mm-renderer") != nullptr) {
            found = true;
            break;
        }
    }
    ::pclose(p);
    return found;
}

// Launch stock BMW /opt/conn/bin/carplay/mm-renderer using exact Connectivity.cfg environment
// when CarPlay is inactive / not coded, so IVA-HD hardware decoding works on ALL ID5/ID6 cars!
bool ensure_mmr_service_spawned() {
    struct stat st;
    if (::stat(kMmrExePath, &st) != 0) {
        std::fprintf(stderr, "[MMR-LAUNCH] %s not found on host\n", kMmrExePath);
        return false;
    }
    if (is_mmr_process_running()) {
        return true;
    }

    int null_fd = ::open("/dev/null", O_RDWR);
    if (null_fd < 0) return false;
    int fd_map[3] = { null_fd, null_fd, null_fd };

    struct inheritance inh;
    std::memset(&inh, 0, sizeof(inh));
    inh.flags = SPAWN_SETSID | SPAWN_SETSIGDEF | SPAWN_SETSIGMASK | SPAWN_NOZOMBIE | SPAWN_EXPLICIT_SCHED;
    sigfillset(&inh.sigdefault);
    sigemptyset(&inh.sigmask);
    inh.policy = SCHED_RR;
    inh.param.sched_priority = 10;

    char* const argv[] = {
        const_cast<char*>(kMmrExePath),
        const_cast<char*>("-f"),
        const_cast<char*>("-vvvvvv"),
        const_cast<char*>("-r"),
        const_cast<char*>("/pps/services/multimedia/renderer"),
        nullptr
    };

    const char* cur_path = std::getenv("PATH");
    char path_env[512];
    std::snprintf(path_env, sizeof(path_env), "PATH=%s",
                  (cur_path && *cur_path) ? cur_path : "/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin");

    char* const envp[] = {
        const_cast<char*>("LD_LIBRARY_PATH=/opt/conn/lib/carplay:/opt/conn/lib/carplay/mmedia:/boot/lib:/lib:/usr/lib:/opt/os/lib:/opt/sys/lib:/opt/core/lib:/opt/car/lib:/lib/graphics/omap5430"),
        const_cast<char*>("MM_RENDERER_CONFIG=/opt/conn/etc/carplay/mm-renderer.conf"),
        const_cast<char*>("MM_PLAYLIST_CONFIG=/opt/conn/etc/carplay/mm-playlist.conf"),
        const_cast<char*>("MM_INIT=/opt/conn/lib/carplay/mm"),
        path_env,
        nullptr
    };

    pid_t pid = spawn(kMmrExePath, 3, fd_map, &inh, argv, envp);
    int err = errno;
    ::close(null_fd);
    if (pid < 0) {
        std::fprintf(stderr, "[MMR-LAUNCH] spawn(%s) failed: errno=%d (%s)\n",
                     kMmrExePath, err, std::strerror(err));
        return false;
    }

    FILE* mf = std::fopen(kMmrMarkerFile, "w");
    if (mf) {
        std::fprintf(mf, "%d\n", static_cast<int>(pid));
        std::fclose(mf);
    }
    std::printf("[MMR-LAUNCH] Started stock BMW IVA-HD mm-renderer (CarPlay-independent): pid=%d\n",
                static_cast<int>(pid));
    return true;
}

int mdev_send_timed(int coid, const iov_t* iov, int parts) {
    uint64_t timeout_ns = 1000000000ULL; // 1 s
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, nullptr, &timeout_ns, nullptr);
    return MsgSendvs_r(coid, iov, parts, nullptr, 0);
}

bool send_mdev_sync(int fd) {
    if (fd < 0) return false;
    MdevHeader hdr;
    std::memset(&hdr, 0, sizeof(hdr));
    hdr.msg_code    = 5; // Message 5: Sync / Reset
    hdr.payload_len = 4;
    uint32_t val    = 1;

    iov_t iov[2];
    SETIOV(&iov[0], &hdr, sizeof(hdr));
    SETIOV(&iov[1], &val, sizeof(val));

    for (int retry = 0; retry < 35; ++retry) {
        int rc = mdev_send_timed(fd, iov, 2);
        if (rc == 0) return true;
        if (rc == -ETIMEDOUT) break;
        ::usleep(15000);
    }
    return false;
}

bool send_mdev_format(int fd, uint32_t w, uint32_t h, uint32_t fps) {
    if (fd < 0) return false;
    MdevHeader hdr;
    std::memset(&hdr, 0, sizeof(hdr));
    hdr.msg_code    = 2; // Message 2: Format / Geometry
    hdr.payload_len = sizeof(MdevFormatPayload);

    MdevFormatPayload fmt;
    std::memset(&fmt, 0, sizeof(fmt));
    fmt.magic  = 2;
    fmt.fourcc = 0x48323634U; // 'H264'
    fmt.width  = w;
    fmt.height = h;
    fmt.depth  = 16;
    fmt.fps    = fps > 0 ? fps : 30;

    iov_t iov[2];
    SETIOV(&iov[0], &hdr, sizeof(hdr));
    SETIOV(&iov[1], &fmt, sizeof(fmt));

    for (int retry = 0; retry < 35; ++retry) {
        int rc = mdev_send_timed(fd, iov, 2);
        if (rc == 0) return true;
        if (rc == -ETIMEDOUT) break;
        ::usleep(15000);
    }
    return false;
}

bool send_mdev_config(int fd, const uint8_t* data, size_t len) {
    if (fd < 0 || !data || len == 0) return false;
    MdevHeader hdr;
    std::memset(&hdr, 0, sizeof(hdr));
    hdr.msg_code    = 4; // Message 4: SPS/PPS Codec Config
    hdr.payload_len = static_cast<uint32_t>(len);

    iov_t iov[2];
    SETIOV(&iov[0], &hdr, sizeof(hdr));
    SETIOV(&iov[1], const_cast<uint8_t*>(data), len);

    for (int retry = 0; retry < 25; ++retry) {
        int rc = mdev_send_timed(fd, iov, 2);
        if (rc == 0) return true;
        if (rc == -ETIMEDOUT) break;
        ::usleep(15000);
    }
    return false;
}

bool send_mdev_frame(int fd, const uint8_t* cfg, size_t cfg_len, const uint8_t* data, size_t len) {
    if (fd < 0 || !data || len == 0) return false;
    MdevHeader hdr;
    std::memset(&hdr, 0, sizeof(hdr));
    hdr.msg_code    = 3; // Message 3: Video Frame Data
    hdr.payload_len = static_cast<uint32_t>(cfg_len + len + 8);

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t pts_us = static_cast<uint64_t>(ts.tv_sec) * 1000000ULL +
                      static_cast<uint64_t>(ts.tv_nsec) / 1000ULL;

    iov_t iov[4];
    SETIOV(&iov[0], &hdr, sizeof(hdr));
    SETIOV(&iov[1], &pts_us, sizeof(pts_us));
    int parts = 3;
    if (cfg && cfg_len > 0) {
        SETIOV(&iov[2], const_cast<uint8_t*>(cfg), cfg_len);
        SETIOV(&iov[3], const_cast<uint8_t*>(data), len);
        parts = 4;
    } else {
        SETIOV(&iov[2], const_cast<uint8_t*>(data), len);
    }
    return mdev_send_timed(fd, iov, parts) == 0;
}
#endif

} // namespace

struct MmrVideoSink::Impl {
    pthread_mutex_t mu;
    void* dl_handle;
    void* strm_handle;
    void* screen_handle;
    void* conn;
    void* ctxt;
    int   video_out_id;
    int   video_in_id;
    int   mdev_fd;
    uint32_t ctx_seq;
    int   mdev_consec_fails;

    // QNX Screen parent window ("1283") + window group ("clvideogrp<pid>")
    void*       screen_ctx;
    void*       screen_win;
    void*       screen_buf;
    uint32_t    win_w;
    uint32_t    win_h;
    std::string grp_name;

    fn_mmr_connect_t            mmr_connect;
    fn_mmr_disconnect_t         mmr_disconnect;
    fn_mmr_context_create_t     mmr_context_create;
    fn_mmr_context_open_t       mmr_context_open;
    fn_mmr_context_close_t      mmr_context_close;
    fn_mmr_context_destroy_t    mmr_context_destroy;
    fn_mmr_context_parameters_t mmr_context_parameters;
    fn_mmr_output_attach_t      mmr_output_attach;
    fn_mmr_output_parameters_t  mmr_output_parameters;
    fn_mmr_input_attach_t       mmr_input_attach;
    fn_mmr_input_parameters_t   mmr_input_parameters;
    fn_mmr_speed_set_t          mmr_speed_set;
    fn_mmr_play_t               mmr_play;
    fn_mmr_stop_t               mmr_stop;
    fn_mmr_error_info_t         mmr_error_info;
    fn_strm_dict_new_t          strm_dict_new;
    fn_strm_dict_set_t          strm_dict_set;

    fn_screen_create_context_t          scr_create_ctx;
    fn_screen_destroy_context_t         scr_destroy_ctx;
    fn_screen_create_window_type_t      scr_create_win;
    fn_screen_destroy_window_t          scr_destroy_win;
    fn_screen_create_window_group_t     scr_create_grp;
    fn_screen_create_window_buffers_t   scr_create_bufs;
    fn_screen_get_context_property_iv_t scr_get_ctx_iv;
    fn_screen_get_context_property_pv_t scr_get_ctx_pv;
    fn_screen_set_window_property_iv_t  scr_set_win_iv;
    fn_screen_set_window_property_cv_t  scr_set_win_cv;
    fn_screen_set_window_property_pv_t  scr_set_win_pv;
    fn_screen_get_window_property_pv_t  scr_get_win_pv;
    fn_screen_fill_t                    scr_fill;
    fn_screen_post_window_t             scr_post_win;

    std::string loaded_mmr_path;
    std::string loaded_strm_path;

    Impl()
        : dl_handle(nullptr),
          strm_handle(nullptr),
          screen_handle(nullptr),
          conn(nullptr),
          ctxt(nullptr),
          video_out_id(-1),
          video_in_id(-1),
          mdev_fd(-1),
          ctx_seq(0),
          mdev_consec_fails(0),
          screen_ctx(nullptr),
          screen_win(nullptr),
          screen_buf(nullptr),
          win_w(0),
          win_h(0),
          mmr_connect(nullptr),
          mmr_disconnect(nullptr),
          mmr_context_create(nullptr),
          mmr_context_open(nullptr),
          mmr_context_close(nullptr),
          mmr_context_destroy(nullptr),
          mmr_context_parameters(nullptr),
          mmr_output_attach(nullptr),
          mmr_output_parameters(nullptr),
          mmr_input_attach(nullptr),
          mmr_input_parameters(nullptr),
          mmr_speed_set(nullptr),
          mmr_play(nullptr),
          mmr_stop(nullptr),
          mmr_error_info(nullptr),
          strm_dict_new(nullptr),
          strm_dict_set(nullptr),
          scr_create_ctx(nullptr),
          scr_destroy_ctx(nullptr),
          scr_create_win(nullptr),
          scr_destroy_win(nullptr),
          scr_create_grp(nullptr),
          scr_create_bufs(nullptr),
          scr_get_ctx_iv(nullptr),
          scr_get_ctx_pv(nullptr),
          scr_set_win_iv(nullptr),
          scr_set_win_cv(nullptr),
          scr_set_win_pv(nullptr),
          scr_get_win_pv(nullptr),
          scr_fill(nullptr),
          scr_post_win(nullptr) {
        pthread_mutex_init(&mu, nullptr);
    }

    ~Impl() {
        destroy_screen_window();
        pthread_mutex_destroy(&mu);
    }

    bool load_screen_library() {
        if (screen_handle) return true;
        static const char* const kScreenPaths[] = {
            "libscreen.so.1",
            "libscreen.so",
            "/usr/lib/libscreen.so.1",
            "/lib/libscreen.so.1",
            "/fs/sda0/usr/lib/libscreen.so.1"
        };
        for (size_t i = 0; i < sizeof(kScreenPaths) / sizeof(kScreenPaths[0]); ++i) {
            screen_handle = ::dlopen(kScreenPaths[i], RTLD_NOW);
            if (screen_handle) break;
        }
        if (!screen_handle) return false;

        scr_create_ctx  = reinterpret_cast<fn_screen_create_context_t>(::dlsym(screen_handle, "screen_create_context"));
        scr_destroy_ctx = reinterpret_cast<fn_screen_destroy_context_t>(::dlsym(screen_handle, "screen_destroy_context"));
        scr_create_win  = reinterpret_cast<fn_screen_create_window_type_t>(::dlsym(screen_handle, "screen_create_window_type"));
        scr_destroy_win = reinterpret_cast<fn_screen_destroy_window_t>(::dlsym(screen_handle, "screen_destroy_window"));
        scr_create_grp  = reinterpret_cast<fn_screen_create_window_group_t>(::dlsym(screen_handle, "screen_create_window_group"));
        scr_create_bufs = reinterpret_cast<fn_screen_create_window_buffers_t>(::dlsym(screen_handle, "screen_create_window_buffers"));
        scr_get_ctx_iv  = reinterpret_cast<fn_screen_get_context_property_iv_t>(::dlsym(screen_handle, "screen_get_context_property_iv"));
        scr_get_ctx_pv  = reinterpret_cast<fn_screen_get_context_property_pv_t>(::dlsym(screen_handle, "screen_get_context_property_pv"));
        scr_set_win_iv  = reinterpret_cast<fn_screen_set_window_property_iv_t>(::dlsym(screen_handle, "screen_set_window_property_iv"));
        scr_set_win_cv  = reinterpret_cast<fn_screen_set_window_property_cv_t>(::dlsym(screen_handle, "screen_set_window_property_cv"));
        scr_set_win_pv  = reinterpret_cast<fn_screen_set_window_property_pv_t>(::dlsym(screen_handle, "screen_set_window_property_pv"));
        scr_get_win_pv  = reinterpret_cast<fn_screen_get_window_property_pv_t>(::dlsym(screen_handle, "screen_get_window_property_pv"));
        scr_fill        = reinterpret_cast<fn_screen_fill_t>(::dlsym(screen_handle, "screen_fill"));
        scr_post_win    = reinterpret_cast<fn_screen_post_window_t>(::dlsym(screen_handle, "screen_post_window"));

        if (!scr_create_ctx || !scr_destroy_ctx || !scr_create_win || !scr_destroy_win ||
            !scr_create_grp || !scr_create_bufs || !scr_set_win_iv || !scr_set_win_cv ||
            !scr_get_win_pv || !scr_fill || !scr_post_win) {
            ::dlclose(screen_handle);
            screen_handle = nullptr;
            return false;
        }
        return true;
    }

    bool ensure_screen_window(uint32_t panel_w, uint32_t panel_h) {
#ifdef __QNX_NBT_EVO__
        if (screen_win && win_w == panel_w && win_h == panel_h) {
            return true;
        }
        destroy_screen_window();
        if (!load_screen_library()) {
            std::printf("[MMR-SINK] libscreen.so unavailable; using top-level mm-renderer window\n");
            return false;
        }
        if (scr_create_ctx(&screen_ctx, kScreenAppContext) != 0 || !screen_ctx) {
            screen_ctx = nullptr;
            return false;
        }
        if (scr_create_win(&screen_win, screen_ctx, kScreenAppWindow) != 0 || !screen_win) {
            scr_destroy_ctx(screen_ctx);
            screen_ctx = nullptr;
            screen_win = nullptr;
            return false;
        }

        // Bind window explicitly to Display 0 (prevents screen_writer errno=2 on headless attach)
        if (scr_get_ctx_iv && scr_get_ctx_pv && scr_set_win_pv) {
            int num_disp = 0;
            if (scr_get_ctx_iv(screen_ctx, kScreenPropDispCount, &num_disp) == 0 && num_disp > 0 && num_disp <= 16) {
                void* disps[16] = {};
                if (scr_get_ctx_pv(screen_ctx, kScreenPropDisplays, disps) == 0 && disps[0]) {
                    void* d0 = disps[0];
                    scr_set_win_pv(screen_win, kScreenPropDisplay, &d0);
                }
            }
        }

        char grp[64];
        std::snprintf(grp, sizeof(grp), "clvideogrp%d", static_cast<int>(::getpid()));
        grp_name = grp;
        scr_create_grp(screen_win, grp_name.c_str());

        int usage = kScreenUsageVideo;
        scr_set_win_iv(screen_win, kScreenPropUsage, &usage);

        static const char* const kWinId = "1283";
        scr_set_win_cv(screen_win, kScreenPropIdString, 4, kWinId);

        int sz[2] = { static_cast<int>(panel_w), static_cast<int>(panel_h) };
        scr_set_win_iv(screen_win, kScreenPropSourceSize, sz);
        int pos[2] = { 0, 0 };
        scr_set_win_iv(screen_win, kScreenPropPosition, pos);

        int fmt = kScreenFormatRgba8888;
        scr_set_win_iv(screen_win, kScreenPropFormat, &fmt);

        if (scr_create_bufs(screen_win, 1) != 0) {
            destroy_screen_window();
            return false;
        }
        scr_get_win_pv(screen_win, kScreenPropRenderBufs, &screen_buf);
        if (screen_buf) {
            // Fill parent buffer with opaque black (matches factory CarPlay / NBT-AAD)
            int fill_attribs[3] = { 0x0c, 0x01000000, 0 };
            scr_fill(screen_ctx, screen_buf, fill_attribs);
            int rect[4] = { 0, 0, 0, 0 };
            scr_post_win(screen_win, screen_buf, 1, rect, 0);
        }

        int vis = 0;
        int z   = kScreenZorderHidden;
        scr_set_win_iv(screen_win, kScreenPropVisible, &vis);
        scr_set_win_iv(screen_win, kScreenPropZorder, &z);

        std::system("unset LD_PRELOAD; "
                    "/opt/sys/bin/LayerManagerControl set surface 1283 visibility 0 2>/dev/null; "
                    "/opt/sys/bin/LayerManagerControl set surface 1283 opacity 1.0 2>/dev/null; "
                    "/opt/sys/bin/LayerManagerControl set surface 1283 zorder 2000 2>/dev/null");

        win_w = panel_w;
        win_h = panel_h;
        std::printf("[MMR-SINK] Created QNX Screen parent window '1283' (%ux%u, group=%s, black-filled)\n",
                    panel_w, panel_h, grp_name.c_str());
        return true;
#else
        (void)panel_w;
        (void)panel_h;
        return false;
#endif
    }

    void set_screen_window_visible(bool visible) {
        if (!screen_win || !scr_set_win_iv) return;
        int z   = visible ? kScreenZorderActive : kScreenZorderHidden;
        int vis = visible ? 1 : 0;
        scr_set_win_iv(screen_win, kScreenPropZorder, &z);
        scr_set_win_iv(screen_win, kScreenPropVisible, &vis);
    }

    void destroy_screen_window() {
        if (screen_win && scr_destroy_win) {
            scr_destroy_win(screen_win);
        }
        if (screen_ctx && scr_destroy_ctx) {
            scr_destroy_ctx(screen_ctx);
        }
        screen_win = nullptr;
        screen_ctx = nullptr;
        screen_buf = nullptr;
        win_w      = 0;
        win_h      = 0;
        grp_name.clear();
    }

    bool load_library() {
        if (dl_handle) return true;

        static const char* kStrmCandidates[] = {
            "/opt/conn/lib/carplay/libstrm.so.1",
            "/opt/conn/lib/carplay/libstrm.so",
            "/fs/sda0/opt/conn/lib/carplay/libstrm.so.1",
            "/opt/mm/lib/libstrm.so.1",
            "/opt/mm/lib/libstrm.so",
            "libstrm.so.1",
            "/usr/lib/libstrm.so.1"
        };
        for (size_t i = 0; i < sizeof(kStrmCandidates) / sizeof(kStrmCandidates[0]); ++i) {
            strm_handle = ::dlopen(kStrmCandidates[i], RTLD_NOW | RTLD_GLOBAL);
            if (strm_handle) {
                loaded_strm_path = kStrmCandidates[i];
                break;
            }
        }
        if (strm_handle) {
            strm_dict_new = reinterpret_cast<fn_strm_dict_new_t>(::dlsym(strm_handle, "strm_dict_new"));
            strm_dict_set = reinterpret_cast<fn_strm_dict_set_t>(::dlsym(strm_handle, "strm_dict_set"));
        }

        static const char* kCandidates[] = {
            "/opt/conn/lib/carplay/libmmrndclient.so.1",
            "/opt/conn/lib/carplay/libmmrndclient.so",
            "/fs/sda0/opt/conn/lib/carplay/libmmrndclient.so.1",
            "/opt/conn/lib/libmmrndclient.so.1",
            "/opt/mm/lib/libmmrndclient.so.1",
            "libmmrndclient.so.1",
            "/usr/lib/libmmrndclient.so.1"
        };
        for (size_t i = 0; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
            dl_handle = ::dlopen(kCandidates[i], RTLD_NOW);
            if (dl_handle) {
                loaded_mmr_path = kCandidates[i];
                break;
            }
        }
        if (!dl_handle) return false;

        mmr_connect            = reinterpret_cast<fn_mmr_connect_t>(::dlsym(dl_handle, "mmr_connect"));
        mmr_disconnect         = reinterpret_cast<fn_mmr_disconnect_t>(::dlsym(dl_handle, "mmr_disconnect"));
        mmr_context_create     = reinterpret_cast<fn_mmr_context_create_t>(::dlsym(dl_handle, "mmr_context_create"));
        mmr_context_open       = reinterpret_cast<fn_mmr_context_open_t>(::dlsym(dl_handle, "mmr_context_open"));
        mmr_context_close      = reinterpret_cast<fn_mmr_context_close_t>(::dlsym(dl_handle, "mmr_context_close"));
        mmr_context_destroy    = reinterpret_cast<fn_mmr_context_destroy_t>(::dlsym(dl_handle, "mmr_context_destroy"));
        mmr_context_parameters = reinterpret_cast<fn_mmr_context_parameters_t>(::dlsym(dl_handle, "mmr_context_parameters"));
        mmr_output_attach      = reinterpret_cast<fn_mmr_output_attach_t>(::dlsym(dl_handle, "mmr_output_attach"));
        mmr_output_parameters  = reinterpret_cast<fn_mmr_output_parameters_t>(::dlsym(dl_handle, "mmr_output_parameters"));
        mmr_input_attach       = reinterpret_cast<fn_mmr_input_attach_t>(::dlsym(dl_handle, "mmr_input_attach"));
        mmr_input_parameters   = reinterpret_cast<fn_mmr_input_parameters_t>(::dlsym(dl_handle, "mmr_input_parameters"));
        mmr_speed_set          = reinterpret_cast<fn_mmr_speed_set_t>(::dlsym(dl_handle, "mmr_speed_set"));
        mmr_play               = reinterpret_cast<fn_mmr_play_t>(::dlsym(dl_handle, "mmr_play"));
        mmr_stop               = reinterpret_cast<fn_mmr_stop_t>(::dlsym(dl_handle, "mmr_stop"));
        mmr_error_info         = reinterpret_cast<fn_mmr_error_info_t>(::dlsym(dl_handle, "mmr_error_info"));

        if (!mmr_connect || !mmr_disconnect || !mmr_context_create || !mmr_context_destroy ||
            !mmr_output_attach || !mmr_input_attach || !mmr_play || !mmr_stop) {
            ::dlclose(dl_handle);
            dl_handle = nullptr;
            loaded_mmr_path.clear();
            return false;
        }
        return true;
    }

    void purge_stale_contexts(bool include_carplay) {
        if (!conn || !mmr_context_open) return;
        DIR* dir = ::opendir("/pps/services/multimedia/renderer/context");
        if (!dir) return;
        struct dirent* de;
        while ((de = ::readdir(dir)) != nullptr) {
            if (de->d_name[0] == '.') continue;
            bool ours = (std::strncmp(de->d_name, "clvideoctx", 10) == 0) ||
                        (std::strncmp(de->d_name, "nbt_carlink", 11) == 0);
            bool cp   = include_carplay && (std::strncmp(de->d_name, "cpvideoctx", 10) == 0);
            if (!ours && !cp) continue;
            std::printf("[MMR-SINK] Reclaiming MM-Renderer context holding mdev: %s\n", de->d_name);
            void* old = mmr_context_open(conn, de->d_name);
            if (old) {
                if (mmr_stop) mmr_stop(old);
                if (mmr_context_destroy) mmr_context_destroy(old);
                else if (mmr_context_close) mmr_context_close(old);
            }
        }
        ::closedir(dir);
        ::usleep(50000);
    }

    void* connect_with_autolaunch(const char** used_endpoint = nullptr) {
        if (!mmr_connect) return nullptr;
        void* c = mmr_connect(nullptr);
        if (c) {
            if (used_endpoint) *used_endpoint = "(default NULL)";
            return c;
        }
        c = mmr_connect("/pps/services/multimedia/renderer");
        if (c) {
            if (used_endpoint) *used_endpoint = "/pps/services/multimedia/renderer";
            return c;
        }
#ifdef __QNX_NBT_EVO__
        if (ensure_mmr_service_spawned()) {
            for (int i = 0; i < 24; ++i) {
                ::usleep(250000);
                c = mmr_connect(nullptr);
                if (c) {
                    if (used_endpoint) *used_endpoint = "(auto-spawned NULL)";
                    return c;
                }
                c = mmr_connect("/pps/services/multimedia/renderer");
                if (c) {
                    if (used_endpoint) *used_endpoint = "(auto-spawned /pps)";
                    return c;
                }
            }
        }
#endif
        return nullptr;
    }

    bool open_pipeline(uint32_t panel_w, uint32_t panel_h,
                       uint32_t stream_w, uint32_t stream_h,
                       uint32_t fps, bool reclaim_carplay, bool create_win, std::string* err_out) {
        if (!load_library()) {
            if (err_out) *err_out = "libmmrndclient.so not available";
            return false;
        }
        if (create_win) {
            ensure_screen_window(panel_w, panel_h);
        }
        if (!conn) {
            conn = connect_with_autolaunch(nullptr);
        }
        if (!conn) {
            if (err_out) *err_out = "mmr_connect failed (even after auto-launching mm-renderer)";
            return false;
        }

        purge_stale_contexts(reclaim_carplay);

        char ctx_name[64];
        std::snprintf(ctx_name, sizeof(ctx_name), "clvideoctx%d_%u",
                      static_cast<int>(::getpid()), ++ctx_seq);
        ctxt = mmr_context_create(conn, ctx_name, 0, 0x1ff);
        if (!ctxt) {
            if (err_out) *err_out = "mmr_context_create failed";
            return false;
        }

        // Pre-attach context params: disable prefetch so mdev_streamer drains live H.264 immediately
        if (mmr_context_parameters && strm_dict_new && strm_dict_set) {
            void* d = strm_dict_new();
            d = strm_dict_set(d, "prefetch_mode", "-1");
            d = strm_dict_set(d, "VideoDecoderLowLatencyMode", "1");
            d = strm_dict_set(d, "ColorSpaceMode", "1");
            if (d) mmr_context_parameters(ctxt, d);
        }

        // Output: attach to QNX Screen window "1283" in our parent window group (matching factory CarPlay & NBT-AAD)
        // so screen_writer composites inside our black-filled 1280x480 parent window without NV12 padding borders!
        char out_url[256];
        if (!grp_name.empty()) {
            std::snprintf(out_url, sizeof(out_url),
                          "screen:/any?winid=1283&nodstviewport=0&dstx=0&dsty=0&dstw=%u&dsth=%u&wingrp=%s",
                          panel_w, panel_h, grp_name.c_str());
        } else {
            std::snprintf(out_url, sizeof(out_url),
                          "screen:/any?winid=1283&nodstviewport=0&dstx=0&dsty=0&dstw=%u&dsth=%u",
                          panel_w, panel_h);
        }
        video_out_id = mmr_output_attach(ctxt, out_url, "video");
        if (video_out_id < 0) {
            if (err_out) *err_out = std::string("mmr_output_attach failed: ") + out_url;
            close_pipeline();
            return false;
        }

        if (mmr_output_parameters && strm_dict_new && strm_dict_set) {
            void* od = strm_dict_new();
            od = strm_dict_set(od, "mmf.SCREEN_WRITER_DISABLE_CADENCE", "1");
            od = strm_dict_set(od, "mmf.SCREEN_WRITER_DISABLE_MEDIACLOCK", "1");
            od = strm_dict_set(od, "mmf.SCREEN_WRITER_POST_BUFFER_NOSYNC", "1");
            if (od) mmr_output_parameters(ctxt, video_out_id, od);
        }

        if (mmr_input_parameters && strm_dict_new && strm_dict_set) {
            void* id = strm_dict_new();
            id = strm_dict_set(id, "VideoDecoderLowLatencyMode", "1");
            id = strm_dict_set(id, "ColorSpaceMode", "1");
            if (id) mmr_input_parameters(ctxt, id);
        }

        // Seed speed=1000 BEFORE input_attach so mmr-track-engine starts in playing state
        if (mmr_speed_set) mmr_speed_set(ctxt, 1000);

        char in_url[256];
        std::snprintf(in_url, sizeof(in_url),
                      "mdevpush:/dev/name/local/mdev?fourcc=H264&queue_capacity=60&video.frame_rate=%u&video.depth=16&video.width=%u&video.height=%u",
                      fps > 0 ? fps : 30, stream_w, stream_h);
        video_in_id = mmr_input_attach(ctxt, in_url, "track");
        if (video_in_id < 0) {
            std::string reason = "mmr_input_attach(mdevpush) failed";
            if (mmr_error_info) {
                const void* ei = mmr_error_info(ctxt);
                if (ei) reason += std::string(" [") + (static_cast<const char*>(ei) + 0x20) + "]";
            }
            if (err_out) *err_out = reason;
            close_pipeline();
            return false;
        }

        // Re-apply context & input params AFTER track engine creation
        if (mmr_context_parameters && strm_dict_new && strm_dict_set) {
            void* d = strm_dict_new();
            d = strm_dict_set(d, "prefetch_mode", "-1");
            d = strm_dict_set(d, "VideoDecoderLowLatencyMode", "1");
            d = strm_dict_set(d, "ColorSpaceMode", "1");
            if (d) mmr_context_parameters(ctxt, d);
        }
        if (mmr_input_parameters && strm_dict_new && strm_dict_set) {
            void* id = strm_dict_new();
            id = strm_dict_set(id, "VideoDecoderLowLatencyMode", "1");
            id = strm_dict_set(id, "ColorSpaceMode", "1");
            if (id) mmr_input_parameters(ctxt, id);
        }

        if (mmr_speed_set) mmr_speed_set(ctxt, 1000);
        int play_rc = mmr_play(ctxt);
        if (mmr_speed_set) mmr_speed_set(ctxt, 1000);

        if (play_rc != 0) {
            std::string reason = "mmr_play(mdevpush) failed";
            if (mmr_error_info) {
                const void* ei = mmr_error_info(ctxt);
                if (ei) reason += std::string(" [") + (static_cast<const char*>(ei) + 0x20) + "]";
            }
            if (err_out) *err_out = reason;
            close_pipeline();
            return false;
        }

#ifdef __QNX_NBT_EVO__
        // Wait briefly for mdev_streamer to register /dev/name/local/mdev
        for (int tries = 0; tries < 25; ++tries) {
            mdev_fd = name_open("/dev/name/local/mdev", 0);
            if (mdev_fd >= 0) break;
            ::usleep(20000);
        }
        if (mdev_fd < 0) {
            if (err_out) *err_out = "name_open(/dev/name/local/mdev) failed";
            close_pipeline();
            return false;
        }
#endif
        std::printf("[MMR-SINK] IVA-HD hardware H.264 pipeline ACTIVE (ctx=%s out=%d in=%d mdev_fd=%d stream=%ux%u -> panel=%ux%u@%ufps surface=1283 grp=%s)\n",
                    ctx_name, video_out_id, video_in_id, mdev_fd, stream_w, stream_h, panel_w, panel_h, fps,
                    grp_name.empty() ? "none" : grp_name.c_str());
        return true;
    }

    void close_pipeline() {
#ifdef __QNX_NBT_EVO__
        if (mdev_fd >= 0) {
            name_close(mdev_fd);
            mdev_fd = -1;
        }
#endif
        if (ctxt) {
            if (mmr_stop) mmr_stop(ctxt);
            if (mmr_context_destroy) mmr_context_destroy(ctxt);
            else if (mmr_context_close) mmr_context_close(ctxt);
            ctxt = nullptr;
        }
        video_out_id = -1;
        video_in_id  = -1;
    }
};

MmrVideoSink::MmrVideoSink()
    : initialized_(false),
      mmr_ready_(false),
      mdev_handshake_done_(false),
      visible_(false),
      surface_verified_(false),
      frames_skipped_while_hidden_(false),
      wait_for_idr_(true),
      width_(1280),
      height_(480),
      stream_width_(1280),
      stream_height_(480),
      fps_(30),
      overlay_surface_(0),
      src_crop_x_(0),
      src_crop_y_(0),
      src_crop_w_(1280),
      src_crop_h_(480),
      submitted_frames_(0),
      impl_(new Impl()) {}

MmrVideoSink::~MmrVideoSink() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool MmrVideoSink::init(uint32_t panel_width, uint32_t panel_height, uint32_t fps) {
    shutdown();
    pthread_mutex_lock(&impl_->mu);
    width_                       = panel_width > 0 ? panel_width : 1280;
    height_                      = panel_height > 0 ? panel_height : 480;
    stream_width_                = width_;
    stream_height_               = height_;
    fps_                         = fps > 0 ? fps : 30;
    src_crop_x_                  = 0;
    src_crop_y_                  = 0;
    src_crop_w_                  = width_;
    src_crop_h_                  = height_;
    wait_for_idr_                = true;
    visible_                     = false;
    surface_verified_            = false;
    frames_skipped_while_hidden_ = false;
    mdev_handshake_done_         = false;
    submitted_frames_            = 0;
    initialized_                 = true;
    pthread_mutex_unlock(&impl_->mu);

    write_overlay_shmem(false);
    // Do NOT steal /dev/name/local/mdev at idle boot so factory CarPlay works until CarLife+ streams!
    std::printf("[MMR-SINK] Ready (lazy IVA-HD mdevpush + QNX Screen wingrp on surface 1283, panel=%ux%u@%ufps)\n",
                width_, height_, fps_);
    return true;
}

void MmrVideoSink::set_overlay_surface(uint32_t surface_id) {
    bool reapply = false;
    pthread_mutex_lock(&impl_->mu);
    if (overlay_surface_ != surface_id) {
        overlay_surface_  = surface_id;
        surface_verified_ = false;
        reapply           = initialized_ && visible_;
    }
    pthread_mutex_unlock(&impl_->mu);
    if (reapply) {
        apply_layer_visibility(true);
    }
}

void MmrVideoSink::set_stream_dimensions(uint32_t sw, uint32_t sh) {
    if (sw < 320 || sh < 240 || sw > 8192 || sh > 8192) return;
    pthread_mutex_lock(&impl_->mu);
    if (sw == stream_width_ && sh == stream_height_) {
        pthread_mutex_unlock(&impl_->mu);
        return;
    }
    std::printf("[MMR-SINK] Stream geometry updated: %ux%u -> %ux%u (output panel=%ux%u)\n",
                stream_width_, stream_height_, sw, sh, width_, height_);
    stream_width_     = sw;
    stream_height_    = sh;
    surface_verified_ = false;
    if (mmr_ready_) {
        impl_->close_pipeline();
        mmr_ready_           = false;
        mdev_handshake_done_ = false;
        wait_for_idr_        = true;
    }
    pthread_mutex_unlock(&impl_->mu);
}

bool MmrVideoSink::ensure_mmr_connected() {
    pthread_mutex_lock(&impl_->mu);
    if (!initialized_) {
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }
    if (mmr_ready_) {
        pthread_mutex_unlock(&impl_->mu);
        return true;
    }
#ifdef CARLINK_USE_MMR
    std::string err;
    if (!impl_->open_pipeline(width_, height_, stream_width_, stream_height_, fps_, true, true, &err)) {
        std::fprintf(stderr, "[MMR-SINK] open_pipeline failed (%s) -> resetting MMR connection & retrying once...\n",
                     err.c_str());
        // Recover from wedged mm-renderer after an abnormal disconnect without requiring a car reboot!
        impl_->close_pipeline();
        if (impl_->conn && impl_->mmr_disconnect) {
            impl_->mmr_disconnect(impl_->conn);
            impl_->conn = nullptr;
        }
#ifdef __QNX_NBT_EVO__
        // If we spawned our own mm-renderer (marker file present), restart it cleanly if it wedged
        FILE* mf = std::fopen(kMmrMarkerFile, "r");
        if (mf) {
            int mpid = 0;
            if (std::fscanf(mf, "%d", &mpid) == 1 && mpid > 1) {
                std::printf("[MMR-SINK] Restarting wedged carlink-owned mm-renderer pid=%d\n", mpid);
                ::kill(static_cast<pid_t>(mpid), SIGTERM);
                ::usleep(350000);
                if (::kill(static_cast<pid_t>(mpid), 0) == 0) {
                    ::kill(static_cast<pid_t>(mpid), SIGKILL);
                    ::usleep(150000);
                }
            }
            std::fclose(mf);
            ::unlink(kMmrMarkerFile);
        }
#endif
        err.clear();
        if (!impl_->open_pipeline(width_, height_, stream_width_, stream_height_, fps_, true, true, &err)) {
            std::fprintf(stderr, "[MMR-SINK] open_pipeline retry failed: %s\n", err.c_str());
            pthread_mutex_unlock(&impl_->mu);
            return false;
        }
    }
    if (visible_) {
        impl_->set_screen_window_visible(true);
    }
    impl_->mdev_consec_fails = 0;
    mmr_ready_               = true;
    surface_verified_        = false;
    mdev_handshake_done_     = false;
    wait_for_idr_            = true;
    pthread_mutex_unlock(&impl_->mu);
    return true;
#else
    mmr_ready_ = true;
    pthread_mutex_unlock(&impl_->mu);
    return true;
#endif
}

void MmrVideoSink::release_session() {
    // 1) Instantly hide surface 1283 & restore BMW ID6 surface 256 FIRST so car screen NEVER freezes
    //    even if mmr_stop() takes a moment to flush a truncated H.264 frame after abnormal Wi-Fi drop!
    write_overlay_shmem(false);

    pthread_mutex_lock(&impl_->mu);
    visible_                     = false;
    surface_verified_            = false;
    frames_skipped_while_hidden_ = false;
    mmr_ready_                   = false;
    mdev_handshake_done_         = false;
    wait_for_idr_                = true;
    submitted_frames_            = 0;
    impl_->mdev_consec_fails     = 0;
    stream_width_                = width_;
    stream_height_               = height_;
    src_crop_x_                  = 0;
    src_crop_y_                  = 0;
    src_crop_w_                  = width_;
    src_crop_h_                  = height_;
    cached_sps_pps_.clear();
    impl_->set_screen_window_visible(false);
    pthread_mutex_unlock(&impl_->mu);

    // ALWAYS restore LayerManager render order 0x100 + surface 256 visible (even if visible_ was already false!)
    apply_layer_visibility(false);

    // 2) Now safely tear down IVA-HD mdevpush context and reset mmr_conn so next session starts 100% fresh!
    pthread_mutex_lock(&impl_->mu);
    impl_->close_pipeline();
    if (impl_->conn && impl_->mmr_disconnect) {
        impl_->mmr_disconnect(impl_->conn);
        impl_->conn = nullptr;
    }
    pthread_mutex_unlock(&impl_->mu);

    std::printf("[MMR-SINK] Decoder session released & BMW ID6 restored (surface 1283 hidden)\n");
}

void MmrVideoSink::shutdown() {
    release_session();
    pthread_mutex_lock(&impl_->mu);
    impl_->destroy_screen_window();
    if (impl_->conn && impl_->mmr_disconnect) {
        impl_->mmr_disconnect(impl_->conn);
        impl_->conn = nullptr;
    }
    initialized_ = false;
    pthread_mutex_unlock(&impl_->mu);
}

void MmrVideoSink::apply_layer_visibility(bool visible) {
    write_overlay_shmem(visible);
#ifdef __QNX_NBT_EVO__
    pthread_mutex_lock(&impl_->mu);
    impl_->set_screen_window_visible(visible);
    const uint32_t pw   = width_;
    const uint32_t ph   = height_;
    const uint32_t ovl  = overlay_surface_;
    const int      sx   = src_crop_x_;
    const int      sy   = src_crop_y_;
    const uint32_t sw   = src_crop_w_ > 0 ? src_crop_w_ : pw;
    const uint32_t sh   = src_crop_h_ > 0 ? src_crop_h_ : ph;
    pthread_mutex_unlock(&impl_->mu);

    const char* L = "/opt/sys/bin/LayerManagerControl";
    char order[64];
    if (ovl > 0) {
        std::snprintf(order, sizeof(order), "%u,1283", ovl);
    } else {
        std::snprintf(order, sizeof(order), "1283");
    }

    char cmd[640];
    if (visible) {
        std::snprintf(cmd, sizeof(cmd),
                      "unset LD_PRELOAD; "
                      "%s set layer 0x80000000 render order %s 2>/dev/null; "
                      "%s set surface 1283 source region %d %d %u %u 2>/dev/null; "
                      "%s set surface 1283 destination region 0 0 %u %u 2>/dev/null; "
                      "%s set surface 256 visibility 0 2>/dev/null; "
                      "%s set surface 1283 visibility 1 2>/dev/null",
                      L, order, L, sx, sy, sw, sh, L, pw, ph, L, L);
    } else {
        std::snprintf(cmd, sizeof(cmd),
                      "unset LD_PRELOAD; "
                      "%s set layer 0x80000000 render order 0x100 2>/dev/null; "
                      "%s set surface 256 visibility 1 2>/dev/null; "
                      "%s set surface 1283 visibility 0 2>/dev/null",
                      L, L, L);
    }
    int rc = std::system(cmd);
    (void)rc;
#endif
}

void MmrVideoSink::set_visible(bool visible) {
    pthread_mutex_lock(&impl_->mu);
    if (!initialized_ || visible_ == visible) {
        pthread_mutex_unlock(&impl_->mu);
        return;
    }
    visible_          = visible;
    surface_verified_ = false;
    if (visible_ && frames_skipped_while_hidden_) {
        wait_for_idr_                = true;
        frames_skipped_while_hidden_ = false;
    }
    pthread_mutex_unlock(&impl_->mu);

    apply_layer_visibility(visible);
    std::printf("[MMR-SINK] LayerManager surface 1283 -> %s (%ux%u)\n",
                visible ? "VISIBLE (full-screen)" : "HIDDEN (iDrive/RVC)", width_, height_);
}

void MmrVideoSink::on_timer_tick() {
    pthread_mutex_lock(&impl_->mu);
    bool check      = initialized_ && visible_ && (!surface_verified_ || submitted_frames_ < 90) && submitted_frames_ > 0;
    uint32_t pw     = width_;
    uint32_t ph     = height_;
    uint32_t strm_w = stream_width_;
    uint32_t strm_h = stream_height_;
    pthread_mutex_unlock(&impl_->mu);
    if (!check) return;

#ifdef __QNX_NBT_EVO__
    FILE* p = ::popen("unset LD_PRELOAD; /opt/sys/bin/LayerManagerControl get surface 1283 2>&1", "r");
    if (!p) return;
    long long native_id = -1;
    int orig_w = 0, orig_h = 0;
    int src_x = 0, src_y = 0, src_w = 0, src_h = 0;
    int dst_x = 0, dst_y = 0, dst_w = 0, dst_h = 0;
    int vis = 0;
    char line[256];
    while (std::fgets(line, sizeof(line), p)) {
        const char* ns = std::strstr(line, "native surface:");
        if (ns) {
            native_id = std::strtoll(ns + 15, nullptr, 10);
        }
        const char* os = std::strstr(line, "original size:");
        if (os) {
            parse_xy_pair(os, &orig_w, &orig_h);
        }
        const char* sr = std::strstr(line, "source region:");
        if (sr) {
            parse_region_quad(sr, &src_x, &src_y, &src_w, &src_h);
        }
        const char* dr = std::strstr(line, "destination region:");
        if (dr) {
            parse_region_quad(dr, &dst_x, &dst_y, &dst_w, &dst_h);
        }
        const char* vp = std::strstr(line, "visibility:");
        if (vp) {
            vis = std::atoi(vp + 11);
        }
    }
    ::pclose(p);

    if (native_id > 0 && native_id != 4294967295LL) {
        // Compute exact active source crop for surface 1283:
        //  - Case A: Bound to our 1280x480 RGBA8888 parent window (orig 1280x480) -> (0, 0, 1280, 480)
        //  - Case B: Bound directly to TI OMAP5432 IVA-HD VIDDEC3 NV12 buffer with PADX=32, PADY=24
        //            (e.g. orig 1344x528 or 1344x544 for 1280x480, or orig_w == strm_w+64) -> (32, 24, strm_w, strm_h)
        //  - Case C: Unpadded non-panel stream size (orig == strm_w x strm_h) -> (0, 0, orig_w, orig_h)
        int want_sx = 0;
        int want_sy = 0;
        uint32_t want_sw = pw;
        uint32_t want_sh = ph;

        const uint32_t aligned_strm_w = (strm_w + 15U) & ~15U;
        const uint32_t aligned_strm_h = (strm_h + 15U) & ~15U;
        const uint32_t aligned_pw     = (pw + 15U) & ~15U;
        const uint32_t aligned_ph     = (ph + 15U) & ~15U;

        if (orig_w >= static_cast<int>(aligned_strm_w + 64U) &&
            orig_h >= static_cast<int>(aligned_strm_h + 48U)) {
            want_sx = 32;
            want_sy = 24;
            want_sw = strm_w;
            want_sh = strm_h;
        } else if (orig_w >= static_cast<int>(aligned_pw + 64U) &&
                   orig_h >= static_cast<int>(aligned_ph + 48U)) {
            want_sx = 32;
            want_sy = 24;
            want_sw = pw;
            want_sh = ph;
        } else if (orig_w > 0 && orig_h > 0) {
            want_sx = 0;
            want_sy = 0;
            want_sw = static_cast<uint32_t>(orig_w);
            want_sh = static_cast<uint32_t>(orig_h);
        }

        // Allow optional manual fine-tune override via environment if ever needed
        const char* env_cx = std::getenv("CARLINK_CROP_X");
        const char* env_cy = std::getenv("CARLINK_CROP_Y");
        if (env_cx && *env_cx) want_sx = std::atoi(env_cx);
        if (env_cy && *env_cy) want_sy = std::atoi(env_cy);

        pthread_mutex_lock(&impl_->mu);
        src_crop_x_ = want_sx;
        src_crop_y_ = want_sy;
        src_crop_w_ = want_sw;
        src_crop_h_ = want_sh;
        pthread_mutex_unlock(&impl_->mu);

        const bool geom_ok = (src_x == want_sx && src_y == want_sy &&
                              src_w == static_cast<int>(want_sw) && src_h == static_cast<int>(want_sh) &&
                              dst_x == 0 && dst_y == 0 &&
                              dst_w == static_cast<int>(pw) && dst_h == static_cast<int>(ph) &&
                              vis != 0);
        if (geom_ok) {
            pthread_mutex_lock(&impl_->mu);
            bool already = surface_verified_;
            surface_verified_ = true;
            pthread_mutex_unlock(&impl_->mu);
            if (!already) {
                std::printf("[MMR-SINK] Verified surface 1283 FULLSCREEN: orig=%dx%d src=(%d,%d %ux%u) -> dst=(0,0 %ux%u) native=%lld\n",
                            orig_w, orig_h, want_sx, want_sy, want_sw, want_sh, pw, ph, native_id);
            }
        } else {
            apply_layer_visibility(true);
            std::printf("[MMR-SINK] Aligned surface 1283 FULLSCREEN: orig=%dx%d src=(%d,%d %dx%d -> %d,%d %ux%u) dst=(%d,%d %dx%d -> 0,0 %ux%u)\n",
                        orig_w, orig_h, src_x, src_y, src_w, src_h, want_sx, want_sy, want_sw, want_sh,
                        dst_x, dst_y, dst_w, dst_h, pw, ph);
        }
    }
#else
    (void)pw;
    (void)ph;
    (void)strm_w;
    (void)strm_h;
    pthread_mutex_lock(&impl_->mu);
    surface_verified_ = true;
    pthread_mutex_unlock(&impl_->mu);
#endif
}

bool MmrVideoSink::parse_h264_sps_dimensions(const uint8_t* nal, size_t nal_len,
                                             uint32_t* out_w, uint32_t* out_h) {
    if (!nal || nal_len < 8 || (nal[0] & 0x1FU) != 7U) return false;

    // RBSP unescape (remove 0x03 emulation prevention bytes after 0x00 0x00)
    std::vector<uint8_t> rbsp;
    rbsp.reserve(nal_len);
    int zeros = 0;
    for (size_t i = 1; i < nal_len; ++i) {
        uint8_t b = nal[i];
        if (zeros >= 2 && b == 0x03U) {
            zeros = 0;
            continue;
        }
        rbsp.push_back(b);
        if (b == 0x00U) ++zeros;
        else zeros = 0;
    }
    if (rbsp.size() < 4) return false;

    SpsBitReader r(rbsp.data(), rbsp.size());
    uint32_t profile = r.u(8);
    r.u(8); // constraint flags
    r.u(8); // level_idc
    r.ue(); // seq_parameter_set_id

    uint32_t chroma_format_idc = 1;
    if (is_high_profile(profile)) {
        chroma_format_idc = r.ue();
        if (chroma_format_idc == 3) {
            r.u(1); // separate_colour_plane_flag
        }
        r.ue(); // bit_depth_luma_minus8
        r.ue(); // bit_depth_chroma_minus8
        r.u(1); // qpprime_y_zero_transform_bypass_flag
        if (r.u(1) == 1U) { // seq_scaling_matrix_present_flag
            unsigned lists = (chroma_format_idc != 3) ? 8U : 12U;
            for (unsigned i = 0; i < lists && r.ok; ++i) {
                if (r.u(1) == 1U) {
                    r.skip_scaling_list(i < 6U ? 16U : 64U);
                }
            }
        }
    }

    r.ue(); // log2_max_frame_num_minus4
    uint32_t poc_type = r.ue();
    if (poc_type == 0) {
        r.ue(); // log2_max_pic_order_cnt_lsb_minus4
    } else if (poc_type == 1) {
        r.u(1); // delta_pic_order_always_zero_flag
        r.se(); // offset_for_non_ref_pic
        r.se(); // offset_for_top_to_bottom_field
        uint32_t cycle = r.ue();
        if (cycle > 256U) return false;
        for (uint32_t i = 0; i < cycle && r.ok; ++i) {
            r.se();
        }
    }
    r.ue(); // max_num_ref_frames
    r.u(1); // gaps_in_frame_num_value_allowed_flag

    uint32_t w_mbs       = r.ue() + 1U;
    uint32_t h_map_units = r.ue() + 1U;
    uint32_t frame_mbs_only = r.u(1);
    if (frame_mbs_only == 0U) {
        r.u(1); // mb_adaptive_frame_field_flag
    }
    r.u(1); // direct_8x8_inference_flag

    uint32_t crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
    if (r.u(1) == 1U) {
        crop_l = r.ue();
        crop_r = r.ue();
        crop_t = r.ue();
        crop_b = r.ue();
    }
    if (!r.ok) return false;

    int64_t width  = static_cast<int64_t>(w_mbs) * 16;
    int64_t height = static_cast<int64_t>(2U - frame_mbs_only) * static_cast<int64_t>(h_map_units) * 16;

    int64_t unit_x = 1;
    int64_t unit_y = 2U - frame_mbs_only;
    if (chroma_format_idc == 1) {
        unit_x = 2;
        unit_y = 2 * static_cast<int64_t>(2U - frame_mbs_only);
    } else if (chroma_format_idc == 2) {
        unit_x = 2;
        unit_y = 2U - frame_mbs_only;
    }
    width  -= unit_x * static_cast<int64_t>(crop_l + crop_r);
    height -= unit_y * static_cast<int64_t>(crop_t + crop_b);

    if (width < 320 || height < 240 || width > 8192 || height > 8192) return false;
    if (out_w) *out_w = static_cast<uint32_t>(width);
    if (out_h) *out_h = static_cast<uint32_t>(height);
    return true;
}

bool MmrVideoSink::cache_sps_pps_if_present(const uint8_t* data, size_t len,
                                            uint32_t* new_sps_w, uint32_t* new_sps_h) {
    if (new_sps_w) *new_sps_w = 0;
    if (new_sps_h) *new_sps_h = 0;

    for (size_t i = 0; i + 4 < len; ++i) {
        if (data[i] == 0x00 && data[i + 1] == 0x00) {
            size_t nal_off = 0;
            if (data[i + 2] == 0x01) nal_off = i + 3;
            else if (data[i + 2] == 0x00 && data[i + 3] == 0x01) nal_off = i + 4;

            if (nal_off > 0 && nal_off < len) {
                uint8_t nal_type = data[nal_off] & 0x1FU;
                if (nal_type == 7) {
                    size_t sps_end = len;
                    size_t cfg_end = len;
                    bool found_sps_end = false;
                    for (size_t j = nal_off + 1; j + 3 < len; ++j) {
                        if (data[j] == 0x00 && data[j + 1] == 0x00 &&
                            (data[j + 2] == 0x01 || (j + 4 <= len && data[j + 2] == 0x00 && data[j + 3] == 0x01))) {
                            if (!found_sps_end) {
                                sps_end = j;
                                found_sps_end = true;
                            }
                            size_t next_off = (data[j + 2] == 0x01) ? (j + 3) : (j + 4);
                            if (next_off < len) {
                                uint8_t nt = data[next_off] & 0x1FU;
                                if (nt != 7 && nt != 8) {
                                    cfg_end = j;
                                    break;
                                }
                            }
                        }
                    }
                    cached_sps_pps_.assign(data + i, data + cfg_end);

                    uint32_t sw = 0, sh = 0;
                    if (sps_end > nal_off &&
                        parse_h264_sps_dimensions(data + nal_off, sps_end - nal_off, &sw, &sh)) {
                        if (sw != stream_width_ || sh != stream_height_) {
                            if (new_sps_w) *new_sps_w = sw;
                            if (new_sps_h) *new_sps_h = sh;
                            return true;
                        }
                    }
                    return false;
                }
            }
        }
    }
    return false;
}

bool MmrVideoSink::submit_h264_frame(const AccessUnit& au) {
    if (au.data.empty()) return false;

    uint32_t new_sw = 0, new_sh = 0;
    std::function<void(uint32_t, uint32_t)> sps_cb;

    pthread_mutex_lock(&impl_->mu);
    if (!initialized_) {
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }
    if (cache_sps_pps_if_present(au.data.data(), au.data.size(), &new_sw, &new_sh) &&
        new_sw > 0 && new_sh > 0) {
        std::printf("[MMR-SINK] H.264 SPS detected stream size %ux%u (output panel %ux%u)\n",
                    new_sw, new_sh, width_, height_);
        stream_width_     = new_sw;
        stream_height_    = new_sh;
        surface_verified_ = false;
        sps_cb            = on_sps_size_changed_;
        if (mmr_ready_) {
            impl_->close_pipeline();
            mmr_ready_           = false;
            mdev_handshake_done_ = false;
            wait_for_idr_        = true;
        }
    }
    pthread_mutex_unlock(&impl_->mu);

    if (sps_cb && new_sw > 0 && new_sh > 0) {
        sps_cb(new_sw, new_sh);
    }

    if (!mmr_ready_) {
        if (!ensure_mmr_connected()) return false;
    }

    bool verify_now = false;
    pthread_mutex_lock(&impl_->mu);
    if (!initialized_) {
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }

    if (!visible_ || !mmr_ready_) {
        if (!visible_) {
            frames_skipped_while_hidden_ = true;
        }
        bool ok = !visible_;
        pthread_mutex_unlock(&impl_->mu);
        return ok;
    }

    if (wait_for_idr_) {
        if (!au.is_keyframe) {
            pthread_mutex_unlock(&impl_->mu);
            return true;
        }
        wait_for_idr_ = false;
    }

    bool ok = true;
#ifdef __QNX_NBT_EVO__
    if (impl_->mdev_fd >= 0) {
        if (!mdev_handshake_done_) {
            bool hs = send_mdev_sync(impl_->mdev_fd) &&
                      send_mdev_format(impl_->mdev_fd, stream_width_, stream_height_, fps_);
            if (hs && !cached_sps_pps_.empty()) {
                send_mdev_config(impl_->mdev_fd, cached_sps_pps_.data(), cached_sps_pps_.size());
            }
            mdev_handshake_done_ = hs;
            std::printf("[MMR-SINK] mdev Sync+Format(stream=%ux%u -> panel=%ux%u@%u) -> %s\n",
                        stream_width_, stream_height_, width_, height_, fps_, hs ? "OK" : "FAIL");
            if (!hs) {
                pthread_mutex_unlock(&impl_->mu);
                return false;
            }
        }

        const uint8_t* prepend_cfg = nullptr;
        size_t prepend_len = 0;
        if (!cached_sps_pps_.empty() &&
            (au.data.size() < 5 || ((au.data[4] & 0x1FU) != 7 && (au.data[3] & 0x1FU) != 7))) {
            prepend_cfg = cached_sps_pps_.data();
            prepend_len = cached_sps_pps_.size();
        }
        ok = send_mdev_frame(impl_->mdev_fd, prepend_cfg, prepend_len, au.data.data(), au.data.size());
        if (ok) {
            impl_->mdev_consec_fails = 0;
            submitted_frames_++;
            // Run geometry inspection + alignment on early frames so IVA-HD 32x24 crop is applied immediately!
            if (submitted_frames_ == 1 || submitted_frames_ == 5 ||
                submitted_frames_ == 15 || submitted_frames_ == 45) {
                verify_now = true;
            }
        } else {
            impl_->mdev_consec_fails++;
            if (impl_->mdev_consec_fails >= 5) {
                std::fprintf(stderr, "[MMR-SINK] 5 consecutive mdev frame failures -> resetting IVA-HD pipeline for auto-recovery\n");
                impl_->close_pipeline();
                mmr_ready_               = false;
                mdev_handshake_done_     = false;
                wait_for_idr_            = true;
                impl_->mdev_consec_fails = 0;
            }
        }
    }
#else
    submitted_frames_++;
#endif
    pthread_mutex_unlock(&impl_->mu);

    if (verify_now) {
        on_timer_tick();
    }
    return ok;
}

bool MmrVideoSink::probe_mmr(std::string* out_report) {
    Impl probe;
    if (!probe.load_library()) {
        if (out_report) {
            *out_report = "libmmrndclient.so not found in /opt/conn/lib/carplay, /opt/mm/lib, /usr/lib";
        }
        return false;
    }
    const char* endpoint = "(default NULL)";
    void* conn = probe.connect_with_autolaunch(&endpoint);
    if (!conn) {
        if (out_report) {
            *out_report = "Loaded " + probe.loaded_mmr_path + " but mmr_connect() failed";
        }
        return false;
    }
    probe.mmr_disconnect(conn);
    if (out_report) {
        *out_report = "OK lib=" + probe.loaded_mmr_path +
                      " strm=" + (probe.loaded_strm_path.empty() ? "none" : probe.loaded_strm_path) +
                      " screen=" + (probe.load_screen_library() ? "OK" : "none") +
                      " endpoint=" + endpoint;
    }
    return true;
}

bool MmrVideoSink::probe_mdev(uint32_t width, uint32_t height, uint32_t fps, std::string* out_report) {
    // NEVER steal/destroy the active IVA-HD context while live CarLife+ streaming is running!
    FILE* ov = std::fopen(kShmemOverlayFile, "r");
    if (ov) {
        char state[32] = "";
        if (std::fgets(state, sizeof(state), ov) != nullptr &&
            std::strncmp(state, "STREAMING", 9) == 0) {
            std::fclose(ov);
            if (out_report) {
                *out_report = "OK (live CarLife+ streaming active; skipped destructive mdev probe)";
            }
            return true;
        }
        std::fclose(ov);
    }

    Impl probe;
    std::string err;
    bool ok = probe.open_pipeline(width, height, width, height, fps, true, false, &err);
    bool sync_ok = false;
#ifdef __QNX_NBT_EVO__
    if (ok && probe.mdev_fd >= 0) {
        sync_ok = send_mdev_sync(probe.mdev_fd) && send_mdev_format(probe.mdev_fd, width, height, fps);
    }
#endif
    int fd_seen = probe.mdev_fd;
    probe.close_pipeline();
    if (probe.conn && probe.mmr_disconnect) {
        probe.mmr_disconnect(probe.conn);
        probe.conn = nullptr;
    }
    if (out_report) {
        if (!ok) {
            *out_report = err;
        } else {
            *out_report = std::string("mdevpush+play OK, mdev_fd=") + std::to_string(fd_seen) +
                          (sync_ok ? ", Sync+Format(H264) OK" : ", Sync/Format pending");
        }
    }
    return ok && sync_ok;
}

} // namespace media
} // namespace carlink
