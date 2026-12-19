#include "mmr_video_sink.hpp"

#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

namespace carlink {
namespace media {

namespace {
// Runtime-loaded QNX mm-renderer ABI (no proprietary build-time headers needed)
typedef void* (*fn_mmr_connect_t)(const char*);
typedef void  (*fn_mmr_disconnect_t)(void*);
typedef void* (*fn_mmr_context_create_t)(void*, const char*, unsigned, mode_t);
typedef int   (*fn_mmr_context_destroy_t)(void*);
typedef int   (*fn_mmr_output_attach_t)(void*, const char*, const char*);
typedef int   (*fn_mmr_input_attach_t)(void*, const char*, const char*);
typedef int   (*fn_mmr_play_t)(void*);
typedef int   (*fn_mmr_stop_t)(void*);
typedef int   (*fn_mmr_output_parameters_t)(void*, int, void*);
typedef void* (*fn_strm_dict_new_t)(void);
typedef void* (*fn_strm_dict_set_t)(void*, const char*, const char*);
} // namespace

struct MmrVideoSink::Impl {
    pthread_mutex_t mu;
    void* dl_handle;
    void* strm_handle;
    void* conn;
    void* ctxt;
    int   video_out_id;
    fn_mmr_connect_t           mmr_connect;
    fn_mmr_disconnect_t        mmr_disconnect;
    fn_mmr_context_create_t    mmr_context_create;
    fn_mmr_context_destroy_t   mmr_context_destroy;
    fn_mmr_output_attach_t     mmr_output_attach;
    fn_mmr_input_attach_t      mmr_input_attach;
    fn_mmr_play_t              mmr_play;
    fn_mmr_stop_t              mmr_stop;
    fn_mmr_output_parameters_t mmr_output_parameters;
    fn_strm_dict_new_t         strm_dict_new;
    fn_strm_dict_set_t         strm_dict_set;

    Impl()
        : dl_handle(nullptr),
          strm_handle(nullptr),
          conn(nullptr),
          ctxt(nullptr),
          video_out_id(-1),
          mmr_connect(nullptr),
          mmr_disconnect(nullptr),
          mmr_context_create(nullptr),
          mmr_context_destroy(nullptr),
          mmr_output_attach(nullptr),
          mmr_input_attach(nullptr),
          mmr_play(nullptr),
          mmr_stop(nullptr),
          mmr_output_parameters(nullptr),
          strm_dict_new(nullptr),
          strm_dict_set(nullptr) {
        pthread_mutex_init(&mu, nullptr);
    }

    ~Impl() {
        pthread_mutex_destroy(&mu);
    }

    std::string loaded_mmr_path;
    std::string loaded_strm_path;

    bool load_library() {
        if (dl_handle) return true;

        // 1. MUST preload libstrm.so (RTLD_NOW | RTLD_GLOBAL) BEFORE libmmrndclient.so!
        //    Exact BMW NBT EVO ID5/ID6 paths verified from NBT-AAD VideoManager.
        static const char* kStrmCandidates[] = {
            "/opt/conn/lib/carplay/libstrm.so.1",
            "/opt/conn/lib/carplay/libstrm.so",
            "/fs/sda0/opt/conn/lib/carplay/libstrm.so.1",
            "/opt/mm/lib/libstrm.so.1",
            "/opt/mm/lib/libstrm.so",
            "/opt/conn/lib/libstrm.so.1",
            "libstrm.so.1",
            "libstrm.so",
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

        // 2. Load BMW CarPlay's libmmrndclient.so.1 from /opt/conn/lib/carplay/
        static const char* kCandidates[] = {
            "/opt/conn/lib/carplay/libmmrndclient.so.1",
            "/opt/conn/lib/carplay/libmmrndclient.so",
            "/fs/sda0/opt/conn/lib/carplay/libmmrndclient.so.1",
            "/fs/sda0/opt/conn/lib/carplay/libmmrndclient.so",
            "/fs/sda0/repository/istep/opt/conn/lib/carplay/libmmrndclient.so",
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

        mmr_connect           = reinterpret_cast<fn_mmr_connect_t>(::dlsym(dl_handle, "mmr_connect"));
        mmr_disconnect        = reinterpret_cast<fn_mmr_disconnect_t>(::dlsym(dl_handle, "mmr_disconnect"));
        mmr_context_create    = reinterpret_cast<fn_mmr_context_create_t>(::dlsym(dl_handle, "mmr_context_create"));
        mmr_context_destroy   = reinterpret_cast<fn_mmr_context_destroy_t>(::dlsym(dl_handle, "mmr_context_destroy"));
        mmr_output_attach     = reinterpret_cast<fn_mmr_output_attach_t>(::dlsym(dl_handle, "mmr_output_attach"));
        mmr_input_attach      = reinterpret_cast<fn_mmr_input_attach_t>(::dlsym(dl_handle, "mmr_input_attach"));
        mmr_play              = reinterpret_cast<fn_mmr_play_t>(::dlsym(dl_handle, "mmr_play"));
        mmr_stop              = reinterpret_cast<fn_mmr_stop_t>(::dlsym(dl_handle, "mmr_stop"));
        mmr_output_parameters = reinterpret_cast<fn_mmr_output_parameters_t>(::dlsym(dl_handle, "mmr_output_parameters"));

        if (!mmr_connect || !mmr_disconnect || !mmr_context_create || !mmr_context_destroy ||
            !mmr_output_attach || !mmr_input_attach || !mmr_play || !mmr_stop) {
            ::dlclose(dl_handle);
            dl_handle = nullptr;
            loaded_mmr_path.clear();
            return false;
        }
        return true;
    }
};

MmrVideoSink::MmrVideoSink()
    : initialized_(false),
      mmr_ready_(false),
      visible_(false),
      wait_for_idr_(true),
      width_(1280),
      height_(480),
      submitted_frames_(0),
      fifo_fd_(-1),
      impl_(new Impl()) {}

MmrVideoSink::~MmrVideoSink() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool MmrVideoSink::init(uint32_t width, uint32_t height, const char* fifo_path) {
    shutdown();
    width_        = width;
    height_       = height;
    fifo_path_    = fifo_path ? fifo_path : kDefaultAnnexbFifo;
    wait_for_idr_ = true;
    visible_      = false;

    // Create isolated Annex-B named pipe (mkfifo)
    ::unlink(fifo_path_.c_str());
    if (::mkfifo(fifo_path_.c_str(), 0666) < 0 && errno != EEXIST) {
        std::fprintf(stderr, "[MMR-SINK] mkfifo(%s) failed: %s\n",
                     fifo_path_.c_str(), std::strerror(errno));
        return false;
    }

    // Open RDWR|NONBLOCK so writer never blocks before mm-renderer opens the reader end
    fifo_fd_ = ::open(fifo_path_.c_str(), O_RDWR | O_NONBLOCK);
    if (fifo_fd_ < 0) {
        std::fprintf(stderr, "[MMR-SINK] open(%s) failed: %s\n",
                     fifo_path_.c_str(), std::strerror(errno));
        return false;
    }

    initialized_ = true;
    ensure_mmr_connected();
    std::printf("[MMR-SINK] Initialized FIFO=%s (%ux%u, mmr_ready=%d)\n",
                fifo_path_.c_str(), width_, height_, mmr_ready_ ? 1 : 0);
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
    if (!impl_->load_library()) {
        std::fprintf(stderr, "[MMR-SINK] libmmrndclient.so not available in /opt/conn/lib/carplay, /opt/mm/lib, /usr/lib\n");
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }

    // Standard BMW NBT EVO CarPlay mm-renderer connection (mmr_connect(NULL) first, then PPS path)
    impl_->conn = impl_->mmr_connect(nullptr);
    if (!impl_->conn) {
        impl_->conn = impl_->mmr_connect("/pps/services/multimedia/renderer");
    }
    if (!impl_->conn) {
        std::fprintf(stderr, "[MMR-SINK] mm-renderer (%s) not reachable yet (errno=%d), will retry\n",
                     impl_->loaded_mmr_path.c_str(), errno);
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }

    // Unique context name isolated from CarPlay & NBT-AAD
    impl_->ctxt = impl_->mmr_context_create(impl_->conn, "nbt_carlink_vid", 0, 0666);
    if (!impl_->ctxt) {
        std::fprintf(stderr, "[MMR-SINK] mmr_context_create(nbt_carlink_vid) failed\n");
        impl_->mmr_disconnect(impl_->conn);
        impl_->conn = nullptr;
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }

    // Attach QNX Screen video output on BMW LayerManager surface "1283"
    // (1280 = factory CarPlay, 1282 = NBT-AAD, 1283 = NBT-CarLink)
    char out_url[256];
    std::snprintf(out_url, sizeof(out_url),
                  "screen:?winid=1283&nodstviewport=0&dstw=%u&dsth=%u",
                  width_, height_);
    impl_->video_out_id = impl_->mmr_output_attach(impl_->ctxt, out_url, "video");
    if (impl_->video_out_id < 0) {
        std::fprintf(stderr, "[MMR-SINK] mmr_output_attach(%s) failed\n", out_url);
        impl_->mmr_context_destroy(impl_->ctxt);
        impl_->mmr_disconnect(impl_->conn);
        impl_->ctxt = nullptr;
        impl_->conn = nullptr;
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }

    std::string input_url = std::string("file://") + fifo_path_;
    if (impl_->mmr_input_attach(impl_->ctxt, input_url.c_str(), "track") != 0 ||
        impl_->mmr_play(impl_->ctxt) != 0) {
        std::fprintf(stderr, "[MMR-SINK] mmr_input_attach/play(%s) failed\n", input_url.c_str());
        impl_->mmr_context_destroy(impl_->ctxt);
        impl_->mmr_disconnect(impl_->conn);
        impl_->ctxt = nullptr;
        impl_->conn = nullptr;
        pthread_mutex_unlock(&impl_->mu);
        return false;
    }

    mmr_ready_ = true;
    std::printf("[MMR-SINK] Connected to QNX mm-renderer via %s (IVA-HD HW H.264 active)\n",
                impl_->loaded_mmr_path.c_str());
    pthread_mutex_unlock(&impl_->mu);
    return true;
#else
    // Dry-run mode when compiled without QNX mm-renderer
    mmr_ready_ = true;
    pthread_mutex_unlock(&impl_->mu);
    return true;
#endif
}

void MmrVideoSink::shutdown() {
    pthread_mutex_lock(&impl_->mu);
#ifdef CARLINK_USE_MMR
    if (impl_->ctxt && impl_->mmr_stop && impl_->mmr_context_destroy) {
        impl_->mmr_stop(impl_->ctxt);
        impl_->mmr_context_destroy(impl_->ctxt);
        impl_->ctxt = nullptr;
    }
    if (impl_->conn && impl_->mmr_disconnect) {
        impl_->mmr_disconnect(impl_->conn);
        impl_->conn = nullptr;
    }
    impl_->video_out_id = -1;
#endif
    if (fifo_fd_ >= 0) {
        ::close(fifo_fd_);
        fifo_fd_ = -1;
    }
    if (!fifo_path_.empty()) {
        ::unlink(fifo_path_.c_str());
    }
    cached_sps_pps_.clear();
    mmr_ready_   = false;
    initialized_ = false;
    visible_     = false;
    pthread_mutex_unlock(&impl_->mu);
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
#ifdef CARLINK_USE_MMR
    if (impl_->ctxt && impl_->video_out_id >= 0 &&
        impl_->strm_dict_new && impl_->strm_dict_set && impl_->mmr_output_parameters) {
        void* dict = impl_->strm_dict_new();
        if (dict) {
            dict = impl_->strm_dict_set(dict, "video_dest_alpha", visible_ ? "255" : "0");
            impl_->mmr_output_parameters(impl_->ctxt, impl_->video_out_id, dict);
        }
    }
#endif
    std::printf("[MMR-SINK] Visibility -> %s\n", visible_ ? "SHOWN" : "HIDDEN (RVC/BG)");
    pthread_mutex_unlock(&impl_->mu);
}

void MmrVideoSink::cache_sps_pps_if_present(const uint8_t* data, size_t len) {
    // Scan Annex-B start codes for SPS (7) / PPS (8) and cache them together for instant RVC resume
    for (size_t i = 0; i + 4 < len; ++i) {
        if (data[i] == 0x00 && data[i + 1] == 0x00) {
            size_t nal_off = 0;
            if (data[i + 2] == 0x01) nal_off = i + 3;
            else if (data[i + 2] == 0x00 && data[i + 3] == 0x01) nal_off = i + 4;

            if (nal_off > 0 && nal_off < len) {
                uint8_t nal_type = data[nal_off] & 0x1FU;
                if (nal_type == 7) {
                    // Cache prefix up to first IDR slice (type 5) or end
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

bool MmrVideoSink::write_fifo_bytes(const uint8_t* data, size_t len) {
    if (fifo_fd_ < 0 || !data || len == 0) return false;
    size_t written = 0;
    while (written < len) {
        ssize_t n = ::write(fifo_fd_, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // FIFO full (mm-renderer stalled or not yet attached) -> drop frame cleanly, never block event loop!
                return false;
            }
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

bool MmrVideoSink::submit_h264_frame(const AccessUnit& au) {
    if (au.data.empty()) return false;
    if (!mmr_ready_) {
        ensure_mmr_connected();
    }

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
        // Prepend cached SPS/PPS if the IDR packet didn't start with SPS
        if (!cached_sps_pps_.empty() &&
            (au.data.size() < 5 || ((au.data[4] & 0x1FU) != 7 && (au.data[3] & 0x1FU) != 7))) {
            write_fifo_bytes(cached_sps_pps_.data(), cached_sps_pps_.size());
        }
    }

    bool written = write_fifo_bytes(au.data.data(), au.data.size());
    if (written) {
        submitted_frames_++;
    }
    pthread_mutex_unlock(&impl_->mu);
    return written;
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
    void* conn = probe.mmr_connect(nullptr);
    if (!conn) {
        endpoint = "/pps/services/multimedia/renderer";
        conn = probe.mmr_connect(endpoint);
    }
    if (!conn) {
        if (out_report) {
            *out_report = "Loaded " + probe.loaded_mmr_path + " (strm=" +
                          (probe.loaded_strm_path.empty() ? "none" : probe.loaded_strm_path) +
                          ") but mmr_connect() failed";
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

} // namespace media
} // namespace carlink
