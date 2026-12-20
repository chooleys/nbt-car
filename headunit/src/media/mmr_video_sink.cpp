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

#ifdef __QNX_NBT_EVO__
static const char* const kMmrExePath    = "/opt/conn/bin/carplay/mm-renderer";
static const char* const kMmrMarkerFile = "/dev/shmem/nbt-carlink-mmr.pid";

bool is_mmr_process_running() {
    FILE* p = ::popen("pidin -F '%a %A' 2>/dev/null", "r");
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
    void* conn;
    void* ctxt;
    int   video_out_id;
    int   video_in_id;
    int   mdev_fd;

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

    std::string loaded_mmr_path;
    std::string loaded_strm_path;

    Impl()
        : dl_handle(nullptr),
          strm_handle(nullptr),
          conn(nullptr),
          ctxt(nullptr),
          video_out_id(-1),
          video_in_id(-1),
          mdev_fd(-1),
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
          strm_dict_set(nullptr) {
        pthread_mutex_init(&mu, nullptr);
    }

    ~Impl() {
        pthread_mutex_destroy(&mu);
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

    bool open_pipeline(uint32_t width, uint32_t height, uint32_t fps, bool reclaim_carplay, std::string* err_out) {
        if (!load_library()) {
            if (err_out) *err_out = "libmmrndclient.so not available";
            return false;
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
        std::snprintf(ctx_name, sizeof(ctx_name), "clvideoctx%d", static_cast<int>(::getpid()));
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

        // Output: top-level BMW LayerManager surface "1283" (isolated from CarPlay 1280 & NBT-AAD 1282)
        char out_url[256];
        std::snprintf(out_url, sizeof(out_url),
                      "screen:/any?winid=1283&nodstviewport=0&dstx=0&dsty=0&dstw=%u&dsth=%u",
                      width, height);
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
                      fps > 0 ? fps : 30, width, height);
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
        std::printf("[MMR-SINK] IVA-HD hardware H.264 pipeline ACTIVE (ctx=%s out=%d in=%d mdev_fd=%d %ux%u@%ufps surface=1283)\n",
                    ctx_name, video_out_id, video_in_id, mdev_fd, width, height, fps);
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
      wait_for_idr_(true),
      width_(800),
      height_(480),
      fps_(30),
      submitted_frames_(0),
      impl_(new Impl()) {}

MmrVideoSink::~MmrVideoSink() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool MmrVideoSink::init(uint32_t width, uint32_t height, uint32_t fps) {
    shutdown();
    pthread_mutex_lock(&impl_->mu);
    width_               = width > 0 ? width : 800;
    height_              = height > 0 ? height : 480;
    fps_                 = fps > 0 ? fps : 30;
    wait_for_idr_        = true;
    visible_             = false;
    mdev_handshake_done_ = false;
    initialized_         = true;
    pthread_mutex_unlock(&impl_->mu);

    // Do NOT steal /dev/name/local/mdev at idle boot so factory CarPlay works until CarLink streams!
    std::printf("[MMR-SINK] Ready (lazy IVA-HD mdevpush on surface 1283, %ux%u@%ufps)\n",
                width_, height_, fps_);
    return true;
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
    if (!impl_->open_pipeline(width_, height_, fps_, true, &err)) {
        std::fprintf(stderr, "[MMR-SINK] open_pipeline failed: %s\n", err.c_str());
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }
    mmr_ready_           = true;
    mdev_handshake_done_ = false;
    wait_for_idr_        = true;
    pthread_mutex_unlock(&impl_->mu);
    return true;
#else
    mmr_ready_ = true;
    pthread_mutex_unlock(&impl_->mu);
    return true;
#endif
}

void MmrVideoSink::release_session() {
    pthread_mutex_lock(&impl_->mu);
    bool was_vis = visible_;
    visible_             = false;
    mmr_ready_           = false;
    mdev_handshake_done_ = false;
    wait_for_idr_        = true;
    cached_sps_pps_.clear();
    impl_->close_pipeline();
    pthread_mutex_unlock(&impl_->mu);
    if (was_vis) {
        apply_layer_visibility(false);
    }
    std::printf("[MMR-SINK] Decoder session released (surface 1283 hidden)\n");
}

void MmrVideoSink::shutdown() {
    release_session();
    pthread_mutex_lock(&impl_->mu);
    if (impl_->conn && impl_->mmr_disconnect) {
        impl_->mmr_disconnect(impl_->conn);
        impl_->conn = nullptr;
    }
    initialized_ = false;
    pthread_mutex_unlock(&impl_->mu);
}

void MmrVideoSink::apply_layer_visibility(bool visible) {
#ifdef __QNX_NBT_EVO__
    const char* L = "/opt/sys/bin/LayerManagerControl";
    char cmd[512];
    if (visible) {
        std::snprintf(cmd, sizeof(cmd),
                      "%s set layer 0x80000000 render order 1283 2>/dev/null; "
                      "%s set surface 1283 source region 0 0 %u %u 2>/dev/null; "
                      "%s set surface 1283 destination region 0 0 %u %u 2>/dev/null; "
                      "%s set surface 256 visibility 0 2>/dev/null; "
                      "%s set surface 1283 visibility 1 2>/dev/null",
                      L, L, width_, height_, L, width_, height_, L, L);
    } else {
        std::snprintf(cmd, sizeof(cmd),
                      "%s set layer 0x80000000 render order 0x100 2>/dev/null; "
                      "%s set surface 256 visibility 1 2>/dev/null; "
                      "%s set surface 1283 visibility 0 2>/dev/null",
                      L, L, L);
    }
    int rc = std::system(cmd);
    (void)rc;
#else
    (void)visible;
#endif
}

void MmrVideoSink::set_visible(bool visible) {
    pthread_mutex_lock(&impl_->mu);
    if (!initialized_ || visible_ == visible) {
        pthread_mutex_unlock(&impl_->mu);
        return;
    }
    visible_ = visible;
    if (visible_) {
        wait_for_idr_ = true;
    }
    pthread_mutex_unlock(&impl_->mu);

    apply_layer_visibility(visible);
    std::printf("[MMR-SINK] LayerManager surface 1283 -> %s\n",
                visible ? "VISIBLE (full-screen)" : "HIDDEN (iDrive/RVC)");
}

void MmrVideoSink::cache_sps_pps_if_present(const uint8_t* data, size_t len) {
    for (size_t i = 0; i + 4 < len; ++i) {
        if (data[i] == 0x00 && data[i + 1] == 0x00) {
            size_t nal_off = 0;
            if (data[i + 2] == 0x01) nal_off = i + 3;
            else if (data[i + 2] == 0x00 && data[i + 3] == 0x01) nal_off = i + 4;

            if (nal_off > 0 && nal_off < len) {
                uint8_t nal_type = data[nal_off] & 0x1FU;
                if (nal_type == 7) {
                    size_t end = len;
                    for (size_t j = nal_off + 1; j + 4 < len; ++j) {
                        if (data[j] == 0x00 && data[j + 1] == 0x00 &&
                            (data[j + 2] == 0x01 || (data[j + 2] == 0x00 && data[j + 3] == 0x01))) {
                            size_t next_off = (data[j + 2] == 0x01) ? (j + 3) : (j + 4);
                            if (next_off < len) {
                                uint8_t nt = data[next_off] & 0x1FU;
                                if (nt != 7 && nt != 8) {
                                    end = j;
                                    break;
                                }
                            }
                        }
                    }
                    cached_sps_pps_.assign(data + i, data + end);
                    return;
                }
            }
        }
    }
}

bool MmrVideoSink::submit_h264_frame(const AccessUnit& au) {
    if (au.data.empty()) return false;
    if (!mmr_ready_) {
        if (!ensure_mmr_connected()) return false;
    }

    bool reapply_layer = false;
    pthread_mutex_lock(&impl_->mu);
    if (!initialized_) {
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }

    cache_sps_pps_if_present(au.data.data(), au.data.size());

    if (!visible_ || !mmr_ready_) {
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
                      send_mdev_format(impl_->mdev_fd, width_, height_, fps_);
            if (hs && !cached_sps_pps_.empty()) {
                send_mdev_config(impl_->mdev_fd, cached_sps_pps_.data(), cached_sps_pps_.size());
            }
            mdev_handshake_done_ = hs;
            std::printf("[MMR-SINK] mdev Sync+Format(%ux%u@%u) -> %s\n",
                        width_, height_, fps_, hs ? "OK" : "FAIL");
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
            submitted_frames_++;
            // Re-assert LayerManager surface 1283 right after frames #1 and #10 so first post appears on top!
            if (submitted_frames_ == 1 || submitted_frames_ == 10) {
                reapply_layer = true;
            }
        }
    }
#else
    submitted_frames_++;
#endif
    pthread_mutex_unlock(&impl_->mu);

    if (reapply_layer) {
        apply_layer_visibility(true);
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
                      " endpoint=" + endpoint;
    }
    return true;
}

bool MmrVideoSink::probe_mdev(uint32_t width, uint32_t height, uint32_t fps, std::string* out_report) {
    Impl probe;
    std::string err;
    bool ok = probe.open_pipeline(width, height, fps, true, &err);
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
