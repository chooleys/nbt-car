#include "bmw_audio.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#include <vector>

namespace carlink {
namespace media {

namespace {

// ============================================================================
// Part 1: BMW Harman Becker A2I Client ABI (/opt/mm/lib/liba2i_client.so)
// ============================================================================
static const uint32_t kA2iDirDownlink       = 0U; // Speakers
static const uint32_t kA2iDirUplink         = 1U; // Roof Microphone
static const uint32_t kA2iBits16            = 0U;
static const uint32_t kA2iRate16k           = 16000U;
static const uint32_t kA2iRate44k           = 44100U;
static const uint32_t kA2iBufStereo         = 0x400U; // 1024 bytes (256 stereo frames)
static const uint32_t kA2iBufMono           = 0x200U; // 512 bytes (256 mono frames)
static const int      kA2iErrNoBuffer       = 0x14;
static const uint32_t kA2iCookiePlayback    = 0x05555555U;
static const uint32_t kA2iCookieCapture     = 0x00000000U;
static const uint32_t kA2iCookieFactory     = 0x0ABABABAU;

static const uint32_t kConnEntertainment    = 0x1d0U; // BON_BROWSER_ENT (/input_stereo_0)
static const uint32_t kConnBrowser          = 0xb8U;  // Browser audio (/input_stereo_3)

#pragma pack(push, 4)
struct A2iClientConfig {
    uint32_t    magic;            // 0x00: 0x02000000
    uint32_t    direction;        // 0x04: 0 = Downlink, 1 = Uplink
    uint32_t    field_08;         // 0x08: 1
    uint32_t    mode;             // 0x0C: 2
    uint32_t    buffer_size;      // 0x10: 0x400 stereo / 0x200 mono
    uint32_t    channels;         // 0x14: 1 or 2
    uint32_t    bytes_per_sample; // 0x18: 2 (16-bit)
    uint32_t    sample_rate;      // 0x1C: 44100 or 16000
    uint32_t    field_20;         // 0x20: 0
    const char* endpoint_name;    // 0x24
    uint32_t    channel_type;     // 0x28: 0 mono, 1 stereo
    uint32_t    field_2c;         // 0x2C: 0
    uint32_t    sample_bits;      // 0x30: 0 (16-bit)
    uint32_t    cookie;           // 0x34
    uint32_t    timeout_ms;       // 0x38: 2000
    uint32_t    reserved[4];      // 0x3C..0x4C (76 bytes total)
};
#pragma pack(pop)

typedef void* A2iHandle;
typedef int (*FnA2iOpen)(A2iHandle*, const A2iClientConfig*);
typedef int (*FnA2iStart)(A2iHandle);
typedef int (*FnA2iStop)(A2iHandle);
typedef int (*FnA2iClose)(A2iHandle*);
typedef int (*FnA2iGetNotification)(A2iHandle);
typedef int (*FnA2iGetBuffer)(A2iHandle, void**, size_t*);
typedef int (*FnA2iOutWrite)(A2iHandle, const void*, size_t, uint32_t);
typedef const char* (*FnA2iErrDesc)(int);

struct A2iSyms {
    void*               lib;
    FnA2iOpen           open;
    FnA2iStart          start;
    FnA2iStop           stop;
    FnA2iClose          close;
    FnA2iGetNotification get_notif;
    FnA2iGetBuffer      get_buf;
    FnA2iOutWrite       out_write;
    FnA2iErrDesc        err_desc;
    std::string         lib_path;
    bool                loaded;
};

A2iSyms         g_a2i    = {};
pthread_mutex_t g_a2i_mu = PTHREAD_MUTEX_INITIALIZER;

bool ensure_a2i_loaded(std::string* out_err = nullptr) {
    pthread_mutex_lock(&g_a2i_mu);
    if (g_a2i.loaded) {
        pthread_mutex_unlock(&g_a2i_mu);
        return true;
    }

    static const char* const kPaths[] = {
        "/opt/mm/lib/liba2i_client.so",
        "/fs/sda0/opt/mm/lib/liba2i_client.so",
        "liba2i_client.so",
        "/usr/lib/liba2i_client.so"
    };
    void* h = nullptr;
    const char* used = "";
    for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); ++i) {
        h = ::dlopen(kPaths[i], RTLD_NOW);
        if (h) {
            used = kPaths[i];
            break;
        }
    }
    if (!h) {
        if (out_err) *out_err = "liba2i_client.so not found in /opt/mm/lib";
        pthread_mutex_unlock(&g_a2i_mu);
        return false;
    }

    g_a2i.lib       = h;
    g_a2i.open      = reinterpret_cast<FnA2iOpen>(::dlsym(h, "A2I_Client_Open"));
    g_a2i.start     = reinterpret_cast<FnA2iStart>(::dlsym(h, "A2I_Client_Start"));
    g_a2i.stop      = reinterpret_cast<FnA2iStop>(::dlsym(h, "A2I_Client_Stop"));
    g_a2i.close     = reinterpret_cast<FnA2iClose>(::dlsym(h, "A2I_Client_Close"));
    g_a2i.get_notif = reinterpret_cast<FnA2iGetNotification>(::dlsym(h, "A2I_Client_GetNotification"));
    g_a2i.get_buf   = reinterpret_cast<FnA2iGetBuffer>(::dlsym(h, "A2I_Client_GetBuffer"));
    g_a2i.out_write = reinterpret_cast<FnA2iOutWrite>(::dlsym(h, "A2I_Client_Out_Write"));
    g_a2i.err_desc  = reinterpret_cast<FnA2iErrDesc>(::dlsym(h, "A2I_Client_GetErrorDescription"));
    g_a2i.lib_path  = used;

    if (!g_a2i.open || !g_a2i.start || !g_a2i.stop || !g_a2i.close ||
        !g_a2i.get_notif || !g_a2i.get_buf || !g_a2i.out_write) {
        if (out_err) *out_err = "Required A2I_Client_* symbols missing";
        ::dlclose(h);
        std::memset(&g_a2i, 0, sizeof(g_a2i));
        pthread_mutex_unlock(&g_a2i_mu);
        return false;
    }

    g_a2i.loaded = true;
    pthread_mutex_unlock(&g_a2i_mu);
    return true;
}

const char* find_audioconn_path() {
    static const char* const kCandidates[] = {
        "/opt/mm/bin/audioconn",
        "/fs/sda0/opt/mm/bin/audioconn"
    };
    for (size_t i = 0; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
        if (::access(kCandidates[i], X_OK) == 0) {
            return kCandidates[i];
        }
    }
    return nullptr;
}

uint64_t monotonic_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

// ============================================================================
// Part 2: Single-Flight audioconn Executor (Never >1 audioconn process at once!)
// ============================================================================
pthread_mutex_t g_audioconn_exec_mu = PTHREAD_MUTEX_INITIALIZER;

int run_audioconn_single_flight(const char* bin, char op, uint32_t conn_id) {
    if (!bin || !*bin || conn_id == 0) return -1;
    char cmd[256];
    std::snprintf(cmd, sizeof(cmd), "unset LD_PRELOAD; %s -%c 0x%x 2>&1",
                  bin, op, static_cast<unsigned>(conn_id));

    pthread_mutex_lock(&g_audioconn_exec_mu);
    std::printf("[BMW-AUDIO] exec: %s\n", cmd);
    FILE* pipe = ::popen(cmd, "r");
    int status = -1;
    if (pipe) {
        char line[256];
        int logged = 0;
        while (std::fgets(line, sizeof(line), pipe)) {
            if (logged < 8) {
                size_t n = std::strlen(line);
                while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == '\n')) line[--n] = '\0';
                if (n > 0) {
                    std::printf("[BMW-AUDIO]   | %s\n", line);
                    ++logged;
                }
            }
        }
        status = ::pclose(pipe);
    }
    std::printf("[BMW-AUDIO] audioconn -%c 0x%x -> exit=%d\n", op, static_cast<unsigned>(conn_id), status);
    pthread_mutex_unlock(&g_audioconn_exec_mu);
    return status;
}

// ============================================================================
// Part 3: Lock-Protected Stereo S16LE Ring Buffer + Stateful Resampler
// ============================================================================
class StereoFrameRing {
public:
    explicit StereoFrameRing(size_t capacity_frames)
        : buf_(capacity_frames * 2, 0),
          cap_(capacity_frames),
          head_(0),
          tail_(0),
          size_(0),
          trimmed_frames_(0) {
        pthread_mutex_init(&mu_, nullptr);
    }

    ~StereoFrameRing() {
        pthread_mutex_destroy(&mu_);
    }

    void clear() {
        pthread_mutex_lock(&mu_);
        head_ = tail_ = size_ = 0;
        pthread_mutex_unlock(&mu_);
    }

    size_t size_frames() const {
        pthread_mutex_lock(&mu_);
        size_t s = size_;
        pthread_mutex_unlock(&mu_);
        return s;
    }

    void push_frames(const int16_t* stereo_interleaved, size_t frames, size_t max_backlog_frames) {
        if (!stereo_interleaved || frames == 0 || cap_ == 0) return;
        pthread_mutex_lock(&mu_);
        if (frames >= cap_) {
            stereo_interleaved += (frames - cap_) * 2;
            frames = cap_;
            head_ = tail_ = size_ = 0;
        }
        // Trim excess latency if backlog exceeds threshold (keeps music locked to video lip-sync!)
        if (max_backlog_frames > 0 && size_ + frames > max_backlog_frames) {
            size_t target = max_backlog_frames / 2;
            if (size_ > target) {
                size_t drop = size_ - target;
                head_ = (head_ + drop) % cap_;
                size_ -= drop;
                trimmed_frames_ += drop;
            }
        }
        if (size_ + frames > cap_) {
            size_t drop = (size_ + frames) - cap_;
            head_ = (head_ + drop) % cap_;
            size_ -= drop;
            trimmed_frames_ += drop;
        }
        for (size_t i = 0; i < frames; ++i) {
            buf_[tail_ * 2]     = stereo_interleaved[i * 2];
            buf_[tail_ * 2 + 1] = stereo_interleaved[i * 2 + 1];
            tail_ = (tail_ + 1) % cap_;
        }
        size_ += frames;
        pthread_mutex_unlock(&mu_);
    }

    size_t pop_frames(int16_t* dst_stereo, size_t want_frames) {
        if (!dst_stereo || want_frames == 0) return 0;
        pthread_mutex_lock(&mu_);
        size_t n = (want_frames < size_) ? want_frames : size_;
        for (size_t i = 0; i < n; ++i) {
            dst_stereo[i * 2]     = buf_[head_ * 2];
            dst_stereo[i * 2 + 1] = buf_[head_ * 2 + 1];
            head_ = (head_ + 1) % cap_;
        }
        size_ -= n;
        pthread_mutex_unlock(&mu_);
        return n;
    }

private:
    std::vector<int16_t> buf_;
    size_t               cap_;
    size_t               head_;
    size_t               tail_;
    size_t               size_;
    uint64_t             trimmed_frames_;
    mutable pthread_mutex_t mu_;
};

// Stateful linear resampler converting arbitrary (src_rate, 1 or 2 ch) S16LE -> 44100 Hz stereo S16LE
class StatefulStereoResampler {
public:
    StatefulStereoResampler()
        : src_rate_(44100), src_ch_(2), dst_rate_(44100), phase_(0.0), have_prev_(false), prev_l_(0), prev_r_(0) {
        pthread_mutex_init(&mu_, nullptr);
    }

    ~StatefulStereoResampler() {
        pthread_mutex_destroy(&mu_);
    }

    void configure(uint32_t src_rate, uint32_t src_ch, uint32_t dst_rate = kA2iRate44k) {
        if (src_rate < 8000 || src_rate > 96000) src_rate = 44100;
        if (src_ch != 1 && src_ch != 2) src_ch = 2;
        pthread_mutex_lock(&mu_);
        if (src_rate_ != src_rate || src_ch_ != src_ch || dst_rate_ != dst_rate) {
            src_rate_  = src_rate;
            src_ch_    = src_ch;
            dst_rate_  = dst_rate;
            phase_     = 0.0;
            have_prev_ = false;
        }
        pthread_mutex_unlock(&mu_);
    }

    void reset() {
        pthread_mutex_lock(&mu_);
        phase_     = 0.0;
        have_prev_ = false;
        pthread_mutex_unlock(&mu_);
    }

    uint32_t src_rate() const { return src_rate_; }
    uint32_t src_ch() const { return src_ch_; }

    void process(const uint8_t* pcm_bytes, size_t byte_len, std::vector<int16_t>& out_stereo) {
        out_stereo.clear();
        if (!pcm_bytes || byte_len < 2) return;

        pthread_mutex_lock(&mu_);
        const uint32_t srate = src_rate_;
        const uint32_t sch   = src_ch_;
        const uint32_t drate = dst_rate_;
        const size_t frame_bytes = static_cast<size_t>(sch) * 2U;
        const size_t in_frames   = byte_len / frame_bytes;
        if (in_frames == 0) {
            pthread_mutex_unlock(&mu_);
            return;
        }

        const int16_t* in = reinterpret_cast<const int16_t*>(pcm_bytes);
        if (srate == drate) {
            out_stereo.resize(in_frames * 2);
            if (sch == 2) {
                std::memcpy(out_stereo.data(), in, in_frames * 4);
            } else {
                for (size_t i = 0; i < in_frames; ++i) {
                    int16_t s = in[i];
                    out_stereo[i * 2]     = s;
                    out_stereo[i * 2 + 1] = s;
                }
            }
            prev_l_    = out_stereo[(in_frames - 1) * 2];
            prev_r_    = out_stereo[(in_frames - 1) * 2 + 1];
            have_prev_ = true;
            pthread_mutex_unlock(&mu_);
            return;
        }

        auto sample_lr = [in, sch](size_t idx, int16_t& l, int16_t& r) {
            if (sch == 2) {
                l = in[idx * 2];
                r = in[idx * 2 + 1];
            } else {
                l = r = in[idx];
            }
        };

        if (!have_prev_) {
            sample_lr(0, prev_l_, prev_r_);
            have_prev_ = true;
            phase_     = 0.0;
        }

        const double step = static_cast<double>(srate) / static_cast<double>(drate);
        size_t est_out = static_cast<size_t>((static_cast<double>(in_frames) / step) + 4.0);
        out_stereo.reserve(est_out * 2);

        // Position -1 corresponds to (prev_l_, prev_r_), 0..in_frames-1 are current chunk samples.
        // phase_ is in [0.0, in_frames), where [0.0, 1.0) interpolates between prev and in[0],
        // and [k, k+1) interpolates between in[k-1] and in[k].
        while (phase_ < static_cast<double>(in_frames)) {
            int idx1 = static_cast<int>(phase_);
            double frac = phase_ - static_cast<double>(idx1);
            int16_t l0, r0, l1, r1;
            if (idx1 <= 0) {
                l0 = prev_l_;
                r0 = prev_r_;
                sample_lr(0, l1, r1);
            } else {
                sample_lr(static_cast<size_t>(idx1 - 1), l0, r0);
                sample_lr(static_cast<size_t>(idx1), l1, r1);
            }
            int32_t ol = static_cast<int32_t>(l0 + (l1 - l0) * frac);
            int32_t or_ = static_cast<int32_t>(r0 + (r1 - r0) * frac);
            if (ol > 32767) ol = 32767; else if (ol < -32768) ol = -32768;
            if (or_ > 32767) or_ = 32767; else if (or_ < -32768) or_ = -32768;
            out_stereo.push_back(static_cast<int16_t>(ol));
            out_stereo.push_back(static_cast<int16_t>(or_));
            phase_ += step;
        }

        phase_ -= static_cast<double>(in_frames);
        if (phase_ < 0.0) phase_ = 0.0;
        sample_lr(in_frames - 1, prev_l_, prev_r_);
        pthread_mutex_unlock(&mu_);
    }

private:
    uint32_t        src_rate_;
    uint32_t        src_ch_;
    uint32_t        dst_rate_;
    double          phase_;
    bool            have_prev_;
    int16_t         prev_l_;
    int16_t         prev_r_;
    pthread_mutex_t mu_;
};

// ============================================================================
// Part 4: Runtime Colibry DSI VoiceScenario ("Carplay_Siri_1mic" for Roof Mic)
// ============================================================================
typedef void (*FnDsiConnCtor)(void*);
typedef int  (*FnDsiConnAdd)(void*, void*);
typedef void (*FnDsiConnStart)(void*);
typedef void (*FnDsiCliCtor)(void*, const char*, const char*, int, int);
typedef void (*FnDsiStreamCtor)(void*, void*, void*, int, unsigned, unsigned, unsigned,
                                const void*, const void*, int);
typedef void (*FnDsiStreamWrite)(void*, const void*, unsigned);
typedef int  (*FnDsiStreamSend)(void*, int);
typedef void (*FnDsiStreamDtor)(void*);

class BmwVoiceScenario {
public:
    BmwVoiceScenario()
        : lib_(nullptr),
          conn_(nullptr),
          cli_(nullptr),
          vtbl_(nullptr),
          attached_(false),
          active_(false),
          inited_(false) {
        pthread_mutex_init(&mu_, nullptr);
    }

    ~BmwVoiceScenario() {
        deactivate("shutdown");
        pthread_mutex_destroy(&mu_);
    }

    void ensure_init() {
#ifdef __QNX_NBT_EVO__
        pthread_mutex_lock(&mu_);
        if (inited_) {
            pthread_mutex_unlock(&mu_);
            return;
        }
        inited_ = true;

        static const char* const kLibPaths[] = {
            "/opt/sys/lib/libsys_dsi_colibry.cpp-ne.so.8",
            "/fs/sda0/opt/sys/lib/libsys_dsi_colibry.cpp-ne.so.8",
            "libsys_dsi_colibry.cpp-ne.so.8"
        };
        for (size_t i = 0; i < sizeof(kLibPaths) / sizeof(kLibPaths[0]); ++i) {
            lib_ = ::dlopen(kLibPaths[i], RTLD_NOW | RTLD_GLOBAL);
            if (lib_) break;
        }
        if (!lib_) {
            pthread_mutex_unlock(&mu_);
            return;
        }

        conn_ctor_    = reinterpret_cast<FnDsiConnCtor>(::dlsym(lib_, "_ZN14CDSIConnectionC1Ev"));
        conn_add_     = reinterpret_cast<FnDsiConnAdd>(::dlsym(lib_, "_ZN14CDSIConnection3addER10CDSIClient"));
        conn_start_   = reinterpret_cast<FnDsiConnStart>(::dlsym(lib_, "_ZN14CDSIConnection5startEv"));
        cli_ctor_     = reinterpret_cast<FnDsiCliCtor>(::dlsym(lib_, "_ZN10CDSIClientC1EPKcS1_ii"));
        stream_ctor_  = reinterpret_cast<FnDsiStreamCtor>(::dlsym(
            lib_, "_ZN11CDSIOStreamC1ER11CDSIChannelP13CDSITCPSocketiN3DSI11RequestTypeENS4_7CommandEjRK8SPartyIDS9_i"));
        stream_write_ = reinterpret_cast<FnDsiStreamWrite>(::dlsym(lib_, "_ZN11CDSIOStream5writeEPKvj"));
        stream_send_  = reinterpret_cast<FnDsiStreamSend>(::dlsym(lib_, "_ZN11CDSIOStream4sendEi"));
        stream_dtor_  = reinterpret_cast<FnDsiStreamDtor>(::dlsym(lib_, "_ZN11CDSIOStreamD1Ev"));
        void* base_vt = ::dlsym(lib_, "_ZTV10CDSIClient");

        if (!conn_ctor_ || !conn_add_ || !conn_start_ || !cli_ctor_ ||
            !stream_ctor_ || !stream_write_ || !stream_send_ || !stream_dtor_ || !base_vt) {
            pthread_mutex_unlock(&mu_);
            return;
        }

        conn_ = std::calloc(1, 0x8c + 64);
        cli_  = static_cast<char*>(std::calloc(1, 0x14c + 64));
        vtbl_ = static_cast<void**>(std::calloc(32, sizeof(void*)));
        if (!conn_ || !cli_ || !vtbl_) {
            pthread_mutex_unlock(&mu_);
            return;
        }

        conn_ctor_(conn_);
        cli_ctor_(cli_, "DSCPSpeechHandsfreeAudio", "Nuance_ATP_Audio_Service", 1, 0);

        std::memcpy(vtbl_, static_cast<char*>(base_vt) + 8, 32 * sizeof(void*));
        vtbl_[3] = reinterpret_cast<void*>(&BmwVoiceScenario::on_attached_tramp);
        vtbl_[4] = reinterpret_cast<void*>(&BmwVoiceScenario::on_detached_tramp);
        // Slot 7 = data callback. The base-class slot is NOT safe to inherit: the Response*AmxAudioScenario
        // reply would dispatch into it and crash the daemon (black screen on every voice press).
        vtbl_[7] = reinterpret_cast<void*>(&BmwVoiceScenario::on_data_tramp);
        *reinterpret_cast<void***>(cli_) = vtbl_;

        s_self_ = this;
        conn_add_(conn_, cli_);

        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_t tid;
        if (pthread_create(&tid, &at, &BmwVoiceScenario::thread_entry, this) == 0) {
            std::printf("[BMW-VOICE] Connecting to Nuance_ATP_Audio_Service.DSCPSpeechHandsfreeAudio...\n");
        }
        pthread_attr_destroy(&at);
        pthread_mutex_unlock(&mu_);
#endif
    }

    void activate(const char* why) {
        ensure_init();
        pthread_mutex_lock(&mu_);
        if (active_ || !attached_) {
            pthread_mutex_unlock(&mu_);
            return;
        }
        if (send_scenario_unlocked(3U, "Carplay_Siri_1mic")) {
            active_ = true;
            std::printf("[BMW-VOICE] Activated AudioMatrix scenario 'Carplay_Siri_1mic' (%s)\n", why);
        }
        pthread_mutex_unlock(&mu_);
    }

    void deactivate(const char* why) {
        pthread_mutex_lock(&mu_);
        if (!active_) {
            pthread_mutex_unlock(&mu_);
            return;
        }
        active_ = false;
        if (attached_) {
            send_scenario_unlocked(4U, "Carplay_Siri_1mic");
            std::printf("[BMW-VOICE] Deactivated AudioMatrix scenario 'Carplay_Siri_1mic' (%s)\n", why);
        }
        pthread_mutex_unlock(&mu_);
    }

private:
    static BmwVoiceScenario* s_self_;

    static void* thread_entry(void* arg) {
        BmwVoiceScenario* self = static_cast<BmwVoiceScenario*>(arg);
        if (self->conn_ && self->conn_start_) {
            self->conn_start_(self->conn_);
        }
        return nullptr;
    }

    static void on_attached_tramp(void*) {
        if (s_self_) {
            s_self_->attached_ = true;
            std::printf("[BMW-VOICE] Attached to DSCPSpeechHandsfreeAudio (handsfreed)\n");
        }
    }

    static void on_data_tramp(void*, void*) {
        // Responses are intentionally ignored (fire-and-forget scenario requests).
    }

    static void on_detached_tramp(void*) {
        if (s_self_) {
            s_self_->attached_ = false;
            s_self_->active_   = false;
        }
    }

    bool send_scenario_unlocked(uint32_t req_id, const char* scenario) {
        if (!cli_ || !attached_ || !stream_ctor_) return false;
        std::vector<uint8_t> pl;
        uint32_t n = static_cast<uint32_t>(std::strlen(scenario)) + 1U;
        pl.push_back(static_cast<uint8_t>(n & 0xffU));
        pl.push_back(static_cast<uint8_t>((n >> 8) & 0xffU));
        pl.push_back(static_cast<uint8_t>((n >> 16) & 0xffU));
        pl.push_back(static_cast<uint8_t>((n >> 24) & 0xffU));
        pl.insert(pl.end(), reinterpret_cast<const uint8_t*>(scenario),
                  reinterpret_cast<const uint8_t*>(scenario) + n);
        while ((pl.size() % 4U) != 0U) pl.push_back(0);

        uint64_t storage[(0xBC + 64) / 8 + 1];
        char* stream = reinterpret_cast<char*>(storage);
        std::memset(storage, 0, sizeof(storage));
        void* chan = cli_ + 0x130;
        void* tcp  = cli_ + 0x138;
        int ipc_fd = *reinterpret_cast<int*>(cli_ + 0x140);
        stream_ctor_(stream, chan, tcp, ipc_fd, 0x100U, 7U, req_id, cli_ + 0x110, cli_ + 0x118, 0);
        stream_write_(stream, pl.data(), static_cast<unsigned>(pl.size()));
        int rc = stream_send_(stream, -1);
        stream_dtor_(stream);
        return rc == 0;
    }

    void*            lib_;
    void*            conn_;
    char*            cli_;
    void**           vtbl_;
    volatile bool    attached_;
    bool             active_;
    bool             inited_;
    pthread_mutex_t  mu_;

    FnDsiConnCtor    conn_ctor_;
    FnDsiConnAdd     conn_add_;
    FnDsiConnStart   conn_start_;
    FnDsiCliCtor     cli_ctor_;
    FnDsiStreamCtor  stream_ctor_;
    FnDsiStreamWrite stream_write_;
    FnDsiStreamSend  stream_send_;
    FnDsiStreamDtor  stream_dtor_;
};

BmwVoiceScenario* BmwVoiceScenario::s_self_ = nullptr;

} // namespace

struct BmwAudioEngine::Impl {
    bool                    initialized;
    volatile bool           session_active;

    // Playback A2I state
    pthread_mutex_t         play_mu;
    A2iHandle               play_handle;
    const char*             play_endpoint;
    uint32_t                play_cookie;
    uint32_t                active_conn_id;
    pthread_t               play_thread;
    bool                    play_thread_started;
    volatile bool           play_stop;
    uint64_t                play_writes;
    uint64_t                play_underruns;

    // Single-flight route generation & state
    pthread_mutex_t         route_mu;
    unsigned                route_gen;
    bool                    route_requested;
    bool                    route_granted;
    const char*             audioconn_bin;

    // Media & TTS resamplers + 44.1kHz stereo rings
    StatefulStereoResampler media_rs;
    StatefulStereoResampler tts_rs;
    StereoFrameRing         media_ring; // 1.5s cap, trimmed at 350ms
    StereoFrameRing         tts_ring;   // 6.0s cap (CarLife bursts full sentences ahead of real-time)

    // Ducking & ground-truth playback state
    float                   media_duck_gain;
    uint64_t                last_tts_audible_ms;
    volatile uint64_t       last_media_audible_ms;
    unsigned                audible_pcm_streak;

    // Persistent Car Roof Microphone Uplink ("/output_mono_AirPlayUL", 16kHz mono)
    pthread_mutex_t         mic_mu;
    MicPcmCallback          mic_cb;
    A2iHandle               mic_handle;
    pthread_t               mic_thread;
    bool                    mic_thread_started;
    volatile bool           mic_shutdown;
    volatile bool           vr_mic_forwarding;
    uint64_t                vr_mic_started_ms;
    uint64_t                vr_mic_chunks;
    BmwVoiceScenario        voice_scenario;

    Impl()
        : initialized(false),
          session_active(false),
          play_handle(nullptr),
          play_endpoint(nullptr),
          play_cookie(0),
          active_conn_id(kConnEntertainment),
          play_thread_started(false),
          play_stop(false),
          play_writes(0),
          play_underruns(0),
          route_gen(0),
          route_requested(false),
          route_granted(false),
          audioconn_bin(nullptr),
          media_ring(kA2iRate44k * 3 / 2), // 66,150 frames (~1.5s)
          tts_ring(kA2iRate44k * 6),       // 264,600 frames (~6.0s)
          media_duck_gain(1.0f),
          last_tts_audible_ms(0),
          last_media_audible_ms(0),
          audible_pcm_streak(0),
          mic_handle(nullptr),
          mic_thread_started(false),
          mic_shutdown(false),
          vr_mic_forwarding(false),
          vr_mic_started_ms(0),
          vr_mic_chunks(0) {
        pthread_mutex_init(&play_mu, nullptr);
        pthread_mutex_init(&route_mu, nullptr);
        pthread_mutex_init(&mic_mu, nullptr);
        media_rs.configure(44100, 2, kA2iRate44k);
        tts_rs.configure(16000, 1, kA2iRate44k);
    }

    ~Impl() {
        pthread_mutex_destroy(&play_mu);
        pthread_mutex_destroy(&route_mu);
        pthread_mutex_destroy(&mic_mu);
    }

    // ---- Asynchronous Single-Flight audioconn Route Builder / Releaser ----
    struct RouteArg {
        Impl*    self;
        unsigned gen;
        char     op;
        uint32_t conn_id;
        int      delay_ms;
    };

    static void* route_worker_entry(void* p) {
        RouteArg* arg = static_cast<RouteArg*>(p);
        Impl* self    = arg->self;
        unsigned gen  = arg->gen;
        char op       = arg->op;
        uint32_t cid  = arg->conn_id;
        int delay_ms  = arg->delay_ms;
        delete arg;

        if (delay_ms > 0) {
            for (int t = 0; t < delay_ms; t += 100) {
                if (op == 'b' && self->is_route_stale(gen)) return nullptr;
                ::usleep(100000);
            }
        }

        if (op == 'b') {
            static const int kRetrySec[] = { 3, 5, 7, 9 };
            for (int attempt = 0; attempt <= 4; ++attempt) {
                if (self->is_route_stale(gen)) return nullptr;
                int rc = run_audioconn_single_flight(self->audioconn_bin, 'b', cid);
                if (rc == 0) {
                    pthread_mutex_lock(&self->route_mu);
                    if (self->route_gen == gen) {
                        self->route_granted = true;
                    }
                    pthread_mutex_unlock(&self->route_mu);
                    std::printf("[BMW-AUDIO] Entertainment audio connection 0x%x GRANTED (dashboard volume knob active!)\n",
                                static_cast<unsigned>(cid));
                    return nullptr;
                }
                if (attempt < 4) {
                    int wait_s = kRetrySec[attempt];
                    std::printf("[BMW-AUDIO] audioconn -b 0x%x busy, retry %d/4 in %ds...\n",
                                static_cast<unsigned>(cid), attempt + 1, wait_s);
                    for (int t = 0; t < wait_s * 1000; t += 100) {
                        if (self->is_route_stale(gen)) return nullptr;
                        ::usleep(100000);
                    }
                }
            }
        } else {
            run_audioconn_single_flight(self->audioconn_bin, 'r', cid);
        }
        return nullptr;
    }

    bool is_route_stale(unsigned gen) {
        pthread_mutex_lock(&route_mu);
        bool stale = (gen != route_gen);
        pthread_mutex_unlock(&route_mu);
        return stale;
    }

    void request_audio_route(int delay_ms = 250, bool force = false) {
#ifdef __QNX_NBT_EVO__
        if (!audioconn_bin) return;
        pthread_mutex_lock(&route_mu);
        if (route_requested && !force) {
            pthread_mutex_unlock(&route_mu);
            return;
        }
        route_requested = true;
        unsigned gen    = ++route_gen;
        uint32_t cid    = active_conn_id;
        pthread_mutex_unlock(&route_mu);

        RouteArg* arg = new RouteArg{this, gen, 'b', cid, delay_ms};
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_t tid;
        if (pthread_create(&tid, &at, &Impl::route_worker_entry, arg) != 0) {
            delete arg;
        }
        pthread_attr_destroy(&at);
#else
        (void)delay_ms;
        (void)force;
#endif
    }

    void release_audio_route() {
#ifdef __QNX_NBT_EVO__
        pthread_mutex_lock(&route_mu);
        ++route_gen; // Cancels any in-flight build retries immediately!
        bool had_route  = route_requested || route_granted;
        uint32_t cid    = active_conn_id;
        route_requested = false;
        route_granted   = false;
        pthread_mutex_unlock(&route_mu);

        if (had_route && audioconn_bin) {
            RouteArg* arg = new RouteArg{this, 0, 'r', cid, 0};
            pthread_attr_t at;
            pthread_attr_init(&at);
            pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
            pthread_t tid;
            if (pthread_create(&tid, &at, &Impl::route_worker_entry, arg) != 0) {
                delete arg;
            }
            pthread_attr_destroy(&at);
        }
#endif
    }

    // ---- Playback A2I Stream Lifecycle ----
    bool ensure_playback_started() {
#ifdef __QNX_NBT_EVO__
        pthread_mutex_lock(&play_mu);
        if (play_thread_started && play_handle) {
            pthread_mutex_unlock(&play_mu);
            request_audio_route(100, false);
            return true;
        }

        std::string err;
        if (!ensure_a2i_loaded(&err)) {
            std::fprintf(stderr, "[BMW-AUDIO] Cannot open A2I playback: %s\n", err.c_str());
            pthread_mutex_unlock(&play_mu);
            return false;
        }

        struct EndpointCandidate {
            const char* ep;
            uint32_t    conn;
        };
        static const EndpointCandidate kCandidates[] = {
            { "/input_stereo_0", kConnEntertainment }, // Primary: Entertainment source (BON_BROWSER_ENT 0x1d0)
            { "/input_stereo_3", kConnBrowser },       // Fallback 1: Browser source (0xb8)
            { "/input_stereo_4", kConnBrowser }        // Fallback 2: Aux/Alert stereo channel
        };
        static const uint32_t kCookies[] = { kA2iCookiePlayback, kA2iCookieFactory };

        A2iHandle h       = nullptr;
        const char* ep    = nullptr;
        uint32_t cookie   = 0;
        uint32_t conn_sel = kConnEntertainment;

        for (size_t e = 0; e < sizeof(kCandidates) / sizeof(kCandidates[0]) && !h; ++e) {
            for (size_t c = 0; c < sizeof(kCookies) / sizeof(kCookies[0]) && !h; ++c) {
                A2iClientConfig raw;
                std::memset(&raw, 0, sizeof(raw));
                raw.magic            = 0x02000000U;
                raw.direction        = kA2iDirDownlink;
                raw.field_08         = 1U;
                raw.mode             = 2U;
                raw.buffer_size      = kA2iBufStereo;
                raw.channels         = 2U;
                raw.bytes_per_sample = 2U;
                raw.sample_rate      = kA2iRate44k;
                raw.endpoint_name    = kCandidates[e].ep;
                raw.channel_type     = 1U;
                raw.sample_bits      = kA2iBits16;
                raw.cookie           = kCookies[c];
                raw.timeout_ms       = 2000U;

                A2iHandle cand = nullptr;
                int rc = g_a2i.open(&cand, &raw);
                if (rc == 0 && cand) {
                    h        = cand;
                    ep       = kCandidates[e].ep;
                    cookie   = kCookies[c];
                    conn_sel = kCandidates[e].conn;
                }
            }
        }

        if (!h) {
            std::fprintf(stderr, "[BMW-AUDIO] All A2I stereo endpoints busy or unavailable\n");
            pthread_mutex_unlock(&play_mu);
            return false;
        }

        play_handle     = h;
        play_endpoint   = ep;
        play_cookie     = cookie;
        active_conn_id  = conn_sel;
        play_stop       = false;
        play_writes     = 0;
        play_underruns  = 0;
        media_duck_gain = 1.0f;

        if (pthread_create(&play_thread, nullptr, &Impl::playback_worker_entry, this) != 0) {
            g_a2i.close(&play_handle);
            play_handle = nullptr;
            pthread_mutex_unlock(&play_mu);
            return false;
        }
        play_thread_started = true;
        std::printf("[BMW-AUDIO] Opened A2I %s (44100Hz stereo S16LE, cookie=0x%08X, audioconn=0x%x)\n",
                    play_endpoint, play_cookie, static_cast<unsigned>(active_conn_id));
        pthread_mutex_unlock(&play_mu);

        request_audio_route(200, false);
        return true;
#else
        return true;
#endif
    }

    void stop_playback_stream() {
#ifdef __QNX_NBT_EVO__
        pthread_mutex_lock(&play_mu);
        if (play_thread_started) {
            play_stop = true;
            pthread_join(play_thread, nullptr);
            play_thread_started = false;
        }
        if (play_handle && g_a2i.close) {
            // Factory CarPlay behaviour: A2I playback streams are Closed directly (never Stopped)
            g_a2i.close(&play_handle);
            play_handle = nullptr;
            std::printf("[BMW-AUDIO] Closed A2I playback (%llu buffers written, %llu underruns)\n",
                        static_cast<unsigned long long>(play_writes),
                        static_cast<unsigned long long>(play_underruns));
        }
        pthread_mutex_unlock(&play_mu);
#endif
    }

    static void* playback_worker_entry(void* arg) {
        static_cast<Impl*>(arg)->playback_worker();
        return nullptr;
    }

    void mix_into_a2i_buffer(int16_t* out_lr, size_t stereo_frames) {
        int16_t med_buf[512 * 2];
        int16_t tts_buf[512 * 2];
        if (stereo_frames > 512) stereo_frames = 512;

        size_t got_m = media_ring.pop_frames(med_buf, stereo_frames);
        if (got_m < stereo_frames) {
            std::memset(med_buf + got_m * 2, 0, (stereo_frames - got_m) * 4);
        }

        size_t got_t = tts_ring.pop_frames(tts_buf, stereo_frames);
        if (got_t < stereo_frames) {
            std::memset(tts_buf + got_t * 2, 0, (stereo_frames - got_t) * 4);
        }

        // Detect audible navigation / voice-assistant speech on TTS
        bool tts_audible = false;
        for (size_t i = 0; i < got_t * 2; ++i) {
            int v = tts_buf[i];
            if (v > 64 || v < -64) {
                tts_audible = true;
                break;
            }
        }

        uint64_t now = monotonic_ms();
        if (tts_audible) {
            last_tts_audible_ms = now;
        }
        const bool duck_active = tts_audible || (last_tts_audible_ms > 0 && (now - last_tts_audible_ms) < 550ULL);
        const float target_gain = duck_active ? 0.25f : 1.0f; // -12 dB ducking
        const float step_per_frame = duck_active ? (0.75f / 2600.0f) : (0.75f / 17640.0f); // ~60ms attack, ~400ms release

        for (size_t i = 0; i < stereo_frames; ++i) {
            if (media_duck_gain > target_gain) {
                media_duck_gain -= step_per_frame;
                if (media_duck_gain < target_gain) media_duck_gain = target_gain;
            } else if (media_duck_gain < target_gain) {
                media_duck_gain += step_per_frame;
                if (media_duck_gain > target_gain) media_duck_gain = target_gain;
            }

            int32_t ml = static_cast<int32_t>(med_buf[i * 2] * media_duck_gain);
            int32_t mr = static_cast<int32_t>(med_buf[i * 2 + 1] * media_duck_gain);
            int32_t l  = ml + static_cast<int32_t>(tts_buf[i * 2]);
            int32_t r  = mr + static_cast<int32_t>(tts_buf[i * 2 + 1]);

            if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
            if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
            out_lr[i * 2]     = static_cast<int16_t>(l);
            out_lr[i * 2 + 1] = static_cast<int16_t>(r);
        }

        if (got_m == 0 && got_t == 0) {
            ++play_underruns;
        }
    }

    void playback_worker() {
#ifdef __QNX_NBT_EVO__
        // Elevate audio mixer thread priority slightly above HMI/video (10) so playback never glitches
        struct sched_param sp;
        std::memset(&sp, 0, sizeof(sp));
        sp.sched_priority = 15;
        pthread_setschedparam(pthread_self(), SCHED_RR, &sp);

        // 1. Prime free A2I shared-memory buffers with silence BEFORE Start
        unsigned primed = 0;
        for (unsigned i = 0; i < 64 && !play_stop; ++i) {
            void* buf   = nullptr;
            size_t size = 0;
            int rc = g_a2i.get_buf(play_handle, &buf, &size);
            if (rc == kA2iErrNoBuffer) break;
            if (rc != 0 || !buf || size == 0) {
                std::fprintf(stderr, "[BMW-AUDIO] Prime GetBuffer failed rc=%d\n", rc);
                return;
            }
            std::memset(buf, 0, size);
            // CRITICAL: Always pass the exact `buf` pointer returned by A2I_Client_GetBuffer!
            rc = g_a2i.out_write(play_handle, buf, size, 0);
            if (rc != 0) {
                std::fprintf(stderr, "[BMW-AUDIO] Prime Out_Write failed rc=%d\n", rc);
                return;
            }
            ++primed;
        }

        // 2. With cookie 0x05555555, liba2i_client auto-starts on the 2nd Out_Write; do not double-Start!
        const bool auto_started = (play_cookie == kA2iCookiePlayback) && (primed >= 2U);
        if (!auto_started) {
            int rc = g_a2i.start(play_handle);
            if (rc != 0) {
                std::fprintf(stderr, "[BMW-AUDIO] A2I_Client_Start failed rc=%d\n", rc);
                return;
            }
        }
        std::printf("[BMW-AUDIO] Playback worker active (primed=%u, %s)\n",
                    primed, auto_started ? "auto-started" : "A2I_Client_Start OK");

        // 3. Steady-state real-time A2I drain loop
        while (!play_stop) {
            if (g_a2i.get_notif(play_handle) != 0) {
                ::usleep(1000);
                continue;
            }
            void* buf   = nullptr;
            size_t size = 0;
            if (g_a2i.get_buf(play_handle, &buf, &size) != 0 || !buf || size < 4) {
                ::usleep(2000);
                continue;
            }

            size_t frames = size / 4U;
            mix_into_a2i_buffer(static_cast<int16_t*>(buf), frames);
            if (frames * 4U < size) {
                std::memset(static_cast<uint8_t*>(buf) + frames * 4U, 0, size - frames * 4U);
            }

            if (g_a2i.out_write(play_handle, buf, size, 0) == 0) {
                ++play_writes;
                if (play_writes == 1 || (play_writes % 20000ULL) == 0ULL) {
                    std::printf("[BMW-AUDIO] Stream healthy: writes=%llu mediaRing=%u ttsRing=%u duck=%.2f\n",
                                static_cast<unsigned long long>(play_writes),
                                static_cast<unsigned>(media_ring.size_frames()),
                                static_cast<unsigned>(tts_ring.size_frames()),
                                static_cast<double>(media_duck_gain));
                }
            }
        }
#endif
    }

    // ---- Persistent Roof Microphone Capture ("/output_mono_AirPlayUL", 16kHz mono) ----
    static void* mic_worker_entry(void* arg) {
        static_cast<Impl*>(arg)->mic_worker();
        return nullptr;
    }

    bool ensure_persistent_mic_open_unlocked() {
#ifdef __QNX_NBT_EVO__
        if (mic_thread_started && mic_handle) return true;
        if (!ensure_a2i_loaded(nullptr)) return false;

        static const uint32_t kCookies[] = { kA2iCookieCapture, kA2iCookieFactory };
        A2iHandle h = nullptr;
        for (size_t c = 0; c < sizeof(kCookies) / sizeof(kCookies[0]) && !h; ++c) {
            A2iClientConfig raw;
            std::memset(&raw, 0, sizeof(raw));
            raw.magic            = 0x02000000U;
            raw.direction        = kA2iDirUplink;
            raw.field_08         = 1U;
            raw.mode             = 2U;
            raw.buffer_size      = kA2iBufMono;
            raw.channels         = 1U;
            raw.bytes_per_sample = 2U;
            raw.sample_rate      = kA2iRate16k;
            raw.endpoint_name    = "/output_mono_AirPlayUL";
            raw.channel_type     = 0U;
            raw.sample_bits      = kA2iBits16;
            raw.cookie           = kCookies[c];
            raw.timeout_ms       = 2000U;

            A2iHandle cand = nullptr;
            if (g_a2i.open(&cand, &raw) == 0 && cand) {
                h = cand;
            }
        }
        if (!h) {
            std::fprintf(stderr, "[BMW-MIC] Failed to open /output_mono_AirPlayUL\n");
            return false;
        }
        mic_handle   = h;
        mic_shutdown = false;
        if (pthread_create(&mic_thread, nullptr, &Impl::mic_worker_entry, this) != 0) {
            g_a2i.close(&mic_handle);
            mic_handle = nullptr;
            return false;
        }
        mic_thread_started = true;
        std::printf("[BMW-MIC] Persistent BMW roof microphone opened (/output_mono_AirPlayUL, 16kHz mono S16LE)\n");
        return true;
#else
        return false;
#endif
    }

    void mic_worker() {
#ifdef __QNX_NBT_EVO__
        if (g_a2i.start(mic_handle) != 0) {
            std::fprintf(stderr, "[BMW-MIC] A2I_Client_Start(/output_mono_AirPlayUL) failed\n");
            return;
        }
        int16_t boosted[1024];
        while (!mic_shutdown) {
            if (g_a2i.get_notif(mic_handle) != 0) {
                ::usleep(2000);
                continue;
            }
            void* buf   = nullptr;
            size_t size = 0;
            if (g_a2i.get_buf(mic_handle, &buf, &size) != 0 || !buf || size < 2) {
                continue;
            }
            if (!vr_mic_forwarding) continue;

            // Boost factory Siri-tuned uplink by +9 dB (~2.8x) with soft limiting so cabin speech is crisp
            size_t samples = size / 2U;
            if (samples > 1024U) samples = 1024U;
            const int16_t* src = static_cast<const int16_t*>(buf);
            for (size_t i = 0; i < samples; ++i) {
                int32_t v = (static_cast<int32_t>(src[i]) * 11) / 4; // 2.75x (+8.8 dB)
                if (v > 30000) v = 30000 + (v - 30000) / 4;
                if (v < -30000) v = -30000 + (v + 30000) / 4;
                if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
                boosted[i] = static_cast<int16_t>(v);
            }

            MicPcmCallback cb;
            pthread_mutex_lock(&mic_mu);
            cb = mic_cb;
            ++vr_mic_chunks;
            pthread_mutex_unlock(&mic_mu);

            if (cb) {
                cb(reinterpret_cast<const uint8_t*>(boosted), samples * 2U);
            }
        }
#endif
    }

    void close_persistent_mic() {
#ifdef __QNX_NBT_EVO__
        pthread_mutex_lock(&mic_mu);
        vr_mic_forwarding = false;
        bool had_thread   = mic_thread_started;
        mic_shutdown      = true;
        pthread_mutex_unlock(&mic_mu);

        if (had_thread) {
            pthread_join(mic_thread, nullptr);
            mic_thread_started = false;
        }
        if (mic_handle && g_a2i.close) {
            if (g_a2i.stop) g_a2i.stop(mic_handle);
            g_a2i.close(&mic_handle);
            mic_handle = nullptr;
        }
#endif
    }
};

BmwAudioEngine::BmwAudioEngine()
    : impl_(new Impl()) {}

BmwAudioEngine::~BmwAudioEngine() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

static void vr_guard_boot_check();
static int g_vr_disable_level = 0;

bool BmwAudioEngine::init() {
    if (impl_->initialized) return true;
    impl_->audioconn_bin = find_audioconn_path();
    vr_guard_boot_check();
    if (g_vr_disable_level < 1) impl_->voice_scenario.ensure_init();
    impl_->initialized = true;
    std::printf("[BMW-AUDIO] Ready (audioconn=%s, target=/input_stereo_0 -> 0x1d0 Entertainment + -12dB TTS ducking)\n",
                impl_->audioconn_bin ? impl_->audioconn_bin : "not-found");
    return true;
}

void BmwAudioEngine::shutdown() {
    if (!impl_ || !impl_->initialized) return;
    stop_vr_mic_capture("shutdown");
    on_session_ended();
    impl_->close_persistent_mic();
    impl_->initialized = false;
}

static bool pcm_has_audible_signal(const uint8_t* pcm_s16le, size_t byte_len) {
    if (!pcm_s16le || byte_len < 4) return false;
    const int16_t* s = reinterpret_cast<const int16_t*>(pcm_s16le);
    const size_t n   = byte_len / 2U;
    // Stride-sample quickly (every 4th sample) to keep CPU negligible while catching any real speech/music
    const size_t step = (n > 256U) ? 4U : 1U;
    for (size_t i = 0; i < n; i += step) {
        int v = s[i];
        if (v >= 16 || v <= -16) return true;
    }
    return false;
}

void BmwAudioEngine::on_session_started() {
    if (!impl_->initialized) init();
    impl_->session_active     = true;
    impl_->audible_pcm_streak = 0;
    impl_->media_ring.clear();
    impl_->tts_ring.clear();
    impl_->media_rs.reset();
    impl_->tts_rs.reset();
    // Demand-driven A2I routing: do NOT blindly steal audioconn 0x1d0 on connect!
    // If the driver disabled "互联通道传输音频" in OPPO Car+ to use native BMW Bluetooth A2DP/AVRCP
    // (which unlocks the F-series instrument cluster song list + thumb-wheel track selection),
    // leaving 0x1d0 untouched keeps Bluetooth active. As soon as real audible CarLife+ PCM arrives,
    // feed_media_pcm / feed_tts_pcm automatically opens /input_stereo_0 and requests 0x1d0.
    std::printf("[BMW-AUDIO] Session started (demand-driven: native BMW BT/cluster preserved until CarLife+ PCM arrives)\n");
}

void BmwAudioEngine::on_session_ended() {
    impl_->session_active        = false;
    impl_->audible_pcm_streak    = 0;
    impl_->last_media_audible_ms = 0;
    stop_vr_mic_capture("session ended");
    impl_->media_ring.clear();
    impl_->tts_ring.clear();
    impl_->stop_playback_stream();
    impl_->release_audio_route();
}

void BmwAudioEngine::configure_media(uint32_t sample_rate, uint32_t channels, uint32_t bits) {
    (void)bits;
    impl_->media_rs.configure(sample_rate, channels, kA2iRate44k);
    impl_->media_ring.clear();
    std::printf("[BMW-AUDIO] Configured MEDIA stream: %u Hz, %u ch -> 44100 Hz stereo (awaiting audible PCM)\n",
                impl_->media_rs.src_rate(), impl_->media_rs.src_ch());
}

void BmwAudioEngine::stop_media(bool pause_only) {
    impl_->last_media_audible_ms = 0;
    impl_->media_ring.clear();
    impl_->media_rs.reset();
    std::printf("[BMW-AUDIO] MEDIA stream %s\n", pause_only ? "paused" : "stopped");
}

void BmwAudioEngine::feed_media_pcm(const uint8_t* pcm_s16le, size_t byte_len) {
    if (!pcm_s16le || byte_len < 2 || !impl_->initialized) return;
    const bool audible = pcm_has_audible_signal(pcm_s16le, byte_len);
    if (audible) {
        impl_->last_media_audible_ms = monotonic_ms();
    }
    if (!impl_->play_thread_started) {
        if (!audible) {
            impl_->audible_pcm_streak = 0;
            return;
        }
        if (++impl_->audible_pcm_streak < 2U) {
            return;
        }
        std::printf("[BMW-AUDIO] Audible CarLife+ MEDIA PCM detected -> acquiring A2I /input_stereo_0 (0x1d0)\n");
        impl_->ensure_playback_started();
    }
    std::vector<int16_t> resampled;
    impl_->media_rs.process(pcm_s16le, byte_len, resampled);
    if (!resampled.empty()) {
        // Cap media backlog at ~350ms (15,435 frames @ 44.1kHz) so music stays tightly synced
        impl_->media_ring.push_frames(resampled.data(), resampled.size() / 2U, 15435U);
    }
}

void BmwAudioEngine::configure_tts(uint32_t sample_rate, uint32_t channels, uint32_t bits) {
    (void)bits;
    impl_->tts_rs.configure(sample_rate, channels, kA2iRate44k);
    std::printf("[BMW-AUDIO] Configured TTS/Voice stream: %u Hz, %u ch -> 44100 Hz stereo (-12dB ducking)\n",
                impl_->tts_rs.src_rate(), impl_->tts_rs.src_ch());
}

void BmwAudioEngine::stop_tts() {
    impl_->tts_rs.reset();
}

void BmwAudioEngine::feed_tts_pcm(const uint8_t* pcm_s16le, size_t byte_len) {
    if (!pcm_s16le || byte_len < 2 || !impl_->initialized) return;
    if (!impl_->play_thread_started) {
        if (!pcm_has_audible_signal(pcm_s16le, byte_len)) {
            impl_->audible_pcm_streak = 0;
            return;
        }
        if (++impl_->audible_pcm_streak < 2U) {
            return;
        }
        std::printf("[BMW-AUDIO] Audible CarLife+ TTS PCM detected -> acquiring A2I /input_stereo_0 (0x1d0)\n");
        impl_->ensure_playback_started();
    }
    std::vector<int16_t> resampled;
    impl_->tts_rs.process(pcm_s16le, byte_len, resampled);
    if (!resampled.empty()) {
        // Do NOT aggressively trim TTS ring (prompts arrive in fast bursts up to several seconds)
        impl_->tts_ring.push_frames(resampled.data(), resampled.size() / 2U, 0U);
    }
}

void BmwAudioEngine::set_mic_callback(MicPcmCallback cb) {
    pthread_mutex_lock(&impl_->mic_mu);
    impl_->mic_cb = cb;
    pthread_mutex_unlock(&impl_->mic_mu);
}

// Crash guard: a marker is written before the risky voice path and removed once it ends cleanly. If the
// daemon (or the head unit) dies in between, the next start escalates a disable level so the car never
// loops: level 1 = skip AudioMatrix scenario, level 2 = also skip roof-mic A2I uplink.
static const char* const kVrGuardFile   = "/var/opt/carlink/vr_guard";
static const char* const kVrDisableFile = "/var/opt/carlink/vr_disable";

static void vr_guard_arm() {
    FILE* f = std::fopen(kVrGuardFile, "w");
    if (f) { std::fputs("1\n", f); std::fflush(f); ::fsync(::fileno(f)); std::fclose(f); }
}
static void vr_guard_clear() {
    ::unlink(kVrGuardFile);
}
static void vr_guard_boot_check() {
    int level = 0;
    FILE* d = std::fopen(kVrDisableFile, "r");
    if (d) { if (std::fscanf(d, "%d", &level) != 1) level = 0; std::fclose(d); }
    if (::access(kVrGuardFile, F_OK) == 0) {
        level = level < 2 ? level + 1 : 2;
        FILE* w = std::fopen(kVrDisableFile, "w");
        if (w) { std::fprintf(w, "%d\n", level); std::fflush(w); ::fsync(::fileno(w)); std::fclose(w); }
        vr_guard_clear();
        std::printf("[BMW-VR-GUARD] Previous voice session did not finish cleanly -> disable level %d\n", level);
    }
    g_vr_disable_level = level;
    if (level > 0) {
        std::printf("[BMW-VR-GUARD] Voice safe-mode level %d active (delete %s to retry full voice)\n",
                    level, kVrDisableFile);
    }
}

bool BmwAudioEngine::start_vr_mic_capture(const char* reason) {
    if (!impl_->initialized) init();
    if (g_vr_disable_level >= 2) {
        std::printf("[BMW-MIC] VR uplink skipped (safe-mode level 2)\n");
        return false;
    }
    vr_guard_arm();
    if (g_vr_disable_level < 1) {
        impl_->voice_scenario.activate(reason ? reason : "VR start");
    }
    pthread_mutex_lock(&impl_->mic_mu);
    bool ok = impl_->ensure_persistent_mic_open_unlocked();
    if (ok) {
        impl_->vr_mic_forwarding = true;
        impl_->vr_mic_started_ms = monotonic_ms();
        impl_->vr_mic_chunks     = 0;
        std::printf("[BMW-MIC] VR microphone uplink ACTIVE (%s)\n", reason ? reason : "VR");
    }
    pthread_mutex_unlock(&impl_->mic_mu);
    return ok;
}

void BmwAudioEngine::stop_vr_mic_capture(const char* reason) {
    bool was_active = false;
    uint64_t chunks = 0;
    pthread_mutex_lock(&impl_->mic_mu);
    if (impl_->vr_mic_forwarding) {
        was_active               = true;
        chunks                   = impl_->vr_mic_chunks;
        impl_->vr_mic_forwarding = false;
    }
    pthread_mutex_unlock(&impl_->mic_mu);

    impl_->voice_scenario.deactivate(reason ? reason : "VR stop");
    vr_guard_clear();
    if (was_active) {
        const bool a2i_owned = impl_->play_thread_started;
        std::printf("[BMW-MIC] VR microphone uplink STOPPED (%s, sent %llu chunks)%s\n",
                    reason ? reason : "VR", static_cast<unsigned long long>(chunks),
                    a2i_owned ? "; refocusing A2I route for voice reply" : "; leaving native BMW BT audio intact");
        if (impl_->session_active && a2i_owned) {
            impl_->request_audio_route(100, true);
        }
    }
}

bool BmwAudioEngine::is_vr_mic_active() const {
    return impl_->vr_mic_forwarding;
}

bool BmwAudioEngine::is_a2i_route_active() const {
    return impl_->play_thread_started && (impl_->route_requested || impl_->route_granted);
}

bool BmwAudioEngine::is_media_playing() const {
    uint64_t last = impl_->last_media_audible_ms;
    if (last == 0) return false;
    uint64_t now = monotonic_ms();
    return (now >= last && (now - last) <= 4000ULL);
}

void BmwAudioEngine::on_timer_tick() {
    if (impl_->vr_mic_forwarding) {
        uint64_t now = monotonic_ms();
        if (impl_->vr_mic_started_ms > 0 && (now - impl_->vr_mic_started_ms) > 15000ULL) {
            stop_vr_mic_capture("15s VR safety timeout");
        }
    }
}

bool BmwAudioEngine::probe_audio(std::string* out_report) {
    std::string a2i_err;
    bool a2i_ok = ensure_a2i_loaded(&a2i_err);
    const char* ac = find_audioconn_path();
    if (out_report) {
        *out_report = std::string("A2I=") + (a2i_ok ? ("OK(" + g_a2i.lib_path + ")") : a2i_err) +
                      " audioconn=" + (ac ? ac : "missing");
    }
    return a2i_ok && (ac != nullptr);
}

} // namespace media
} // namespace carlink
