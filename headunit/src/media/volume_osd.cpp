#include "volume_osd.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>

namespace carlink {
namespace media {

namespace {

enum {
    kScreenAppContext      = 0,
    kScreenAppWindow       = 0,
    kScreenPropFormat      = 14,
    kScreenPropIdString    = 20,
    kScreenPropPointer     = 34,
    kScreenPropPosition    = 35,
    kScreenPropRenderBufs  = 37,
    kScreenPropSourceSize  = 40,
    kScreenPropUsage       = 48,
    kScreenFormatRgba8888  = 8,
    kScreenUsageNative     = (1 << 0),
    kScreenUsageWrite      = (1 << 2),
    kHideDurationMs        = 1400
};

typedef int (*fn_screen_create_context_t)(void**, int);
typedef int (*fn_screen_destroy_context_t)(void*);
typedef int (*fn_screen_create_window_type_t)(void**, void*, int);
typedef int (*fn_screen_destroy_window_t)(void*);
typedef int (*fn_screen_create_window_buffers_t)(void*, int);
typedef int (*fn_screen_set_window_property_iv_t)(void*, int, const int*);
typedef int (*fn_screen_set_window_property_cv_t)(void*, int, int, const char*);
typedef int (*fn_screen_get_window_property_pv_t)(void*, int, void**);
typedef int (*fn_screen_get_buffer_property_pv_t)(void*, int, void**);
typedef int (*fn_screen_post_window_t)(void*, void*, int, const int*, int);

inline uint32_t pack_rgba(int r, int g, int b, int a) {
    return (static_cast<uint32_t>(a & 0xff) << 24) |
           (static_cast<uint32_t>(b & 0xff) << 16) |
           (static_cast<uint32_t>(g & 0xff) << 8)  |
           static_cast<uint32_t>(r & 0xff);
}

void fill_rect(uint32_t* px, int pw, int ph, int x0, int y0, int x1, int y1, uint32_t col) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > pw) x1 = pw;
    if (y1 > ph) y1 = ph;
    for (int y = y0; y < y1; ++y) {
        uint32_t* row = px + static_cast<size_t>(y) * static_cast<size_t>(pw);
        for (int x = x0; x < x1; ++x) {
            row[x] = col;
        }
    }
}

void fill_round_rect(uint32_t* px, int pw, int ph, int x0, int y0, int x1, int y1, int r, uint32_t col) {
    if (r < 1) r = 1;
    fill_rect(px, pw, ph, x0 + r, y0, x1 - r, y1, col);
    fill_rect(px, pw, ph, x0, y0 + r, x0 + r, y1 - r, col);
    fill_rect(px, pw, ph, x1 - r, y0 + r, x1, y1 - r, col);
    for (int dy = 0; dy < r; ++dy) {
        for (int dx = 0; dx < r; ++dx) {
            if ((r - dx) * (r - dx) + (r - dy) * (r - dy) > r * r) continue;
            fill_rect(px, pw, ph, x0 + dx, y0 + dy, x0 + dx + 1, y0 + dy + 1, col);
            fill_rect(px, pw, ph, x1 - 1 - dx, y0 + dy, x1 - dx, y0 + dy + 1, col);
            fill_rect(px, pw, ph, x0 + dx, y1 - 1 - dy, x0 + dx + 1, y1 - dy, col);
            fill_rect(px, pw, ph, x1 - 1 - dx, y1 - 1 - dy, x1 - dx, y1 - dy, col);
        }
    }
}

// 5x7 crisp bitmap font for digits '0'..'9' and '%'
static const uint8_t kGlyphs[11][7] = {
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, // 0
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, // 1
    { 0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F }, // 2
    { 0x1F, 0x02, 0x04, 0x06, 0x01, 0x11, 0x0E }, // 3
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, // 4
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, // 5
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, // 6
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, // 7
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, // 8
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C }, // 9
    { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 }  // %
};

void draw_glyph(uint32_t* px, int pw, int ph, int x0, int y0, int glyph_idx, int scale, uint32_t col) {
    if (glyph_idx < 0 || glyph_idx > 10) return;
    for (int r = 0; r < 7; ++r) {
        uint8_t bits = kGlyphs[glyph_idx][r];
        for (int c = 0; c < 5; ++c) {
            if ((bits & (1U << (4 - c))) != 0) {
                fill_rect(px, pw, ph, x0 + c * scale, y0 + r * scale,
                          x0 + (c + 1) * scale, y0 + (r + 1) * scale, col);
            }
        }
    }
}

void draw_speaker_icon(uint32_t* px, int pw, int ph, int ix, int iy, int pct, uint32_t col) {
    // Speaker body (left rectangle + cone flare)
    fill_rect(px, pw, ph, ix, iy + 8, ix + 7, iy + 20, col);
    for (int d = 0; d < 9; ++d) {
        fill_rect(px, pw, ph, ix + 7 + d, iy + 8 - (d * 6) / 8,
                  ix + 8 + d, iy + 20 + (d * 6) / 8, col);
    }
    // Sound wave bars according to volume level
    if (pct > 0) {
        fill_rect(px, pw, ph, ix + 19, iy + 9, ix + 21, iy + 19, col);
    }
    if (pct >= 35) {
        fill_rect(px, pw, ph, ix + 23, iy + 6, ix + 25, iy + 22, col);
    }
    if (pct >= 70) {
        fill_rect(px, pw, ph, ix + 27, iy + 3, ix + 29, iy + 25, col);
    }
}

void paint_volume_pill(uint32_t* px, int pw, int ph, int pct) {
    std::memset(px, 0, static_cast<size_t>(pw) * static_cast<size_t>(ph) * 4U);
    if (pct < 0) return; // Transparent clear frame
    if (pct > 100) pct = 100;

    const int card_w = (pw >= 1100) ? 420 : 340;
    const int card_h = 74;
    const int card_x = (pw - card_w) / 2;
    const int card_y = ph - card_h - 26;

    const uint32_t kRim       = pack_rgba(95, 112, 130, 0xCC);
    const uint32_t kPanel     = pack_rgba(16, 20, 26, 0xE8);
    const uint32_t kIconCol   = pack_rgba(232, 238, 245, 0xFF);
    const uint32_t kTrackRim  = pack_rgba(88, 102, 118, 0xFF);
    const uint32_t kTrackBg   = pack_rgba(10, 12, 15, 0xFF);
    const uint32_t kTextCol   = pack_rgba(218, 230, 242, 0xFF);

    fill_round_rect(px, pw, ph, card_x, card_y, card_x + card_w, card_y + card_h, 8, kRim);
    fill_round_rect(px, pw, ph, card_x + 1, card_y + 1, card_x + card_w - 1, card_y + card_h - 1, 7, kPanel);

    draw_speaker_icon(px, pw, ph, card_x + 22, card_y + (card_h - 28) / 2, pct, kIconCol);

    // Percentage digits on the right (e.g. "65%")
    char txt[8];
    std::snprintf(txt, sizeof(txt), "%d%%", pct);
    int nchars = static_cast<int>(std::strlen(txt));
    int text_w = nchars * 12 - 2;
    int text_x = card_x + card_w - 22 - text_w;
    int text_y = card_y + (card_h - 14) / 2;
    for (int i = 0; i < nchars; ++i) {
        int gi = (txt[i] == '%') ? 10 : (txt[i] - '0');
        draw_glyph(px, pw, ph, text_x + i * 12, text_y, gi, 2, kTextCol);
    }

    // BMW ID6 horizontal progress bar between speaker icon and percentage text
    const int bar_x0 = card_x + 64;
    const int bar_x1 = card_x + card_w - 82;
    const int bar_h  = 10;
    const int bar_y  = card_y + (card_h - bar_h) / 2;

    fill_rect(px, pw, ph, bar_x0, bar_y, bar_x1, bar_y + bar_h, kTrackRim);
    fill_rect(px, pw, ph, bar_x0 + 1, bar_y + 1, bar_x1 - 1, bar_y + bar_h - 1, kTrackBg);

    const int fill_w = ((bar_x1 - bar_x0) * pct) / 100;
    if (fill_w > 0) {
        for (int r = 0; r < bar_h; ++r) {
            int shade = 246 - (r * 38) / (bar_h > 1 ? (bar_h - 1) : 1);
            uint32_t fc = pack_rgba(shade, shade + 2 > 255 ? 255 : shade + 2, 250, 0xFF);
            fill_rect(px, pw, ph, bar_x0, bar_y + r, bar_x0 + fill_w, bar_y + r + 1, fc);
        }
    }
}

#ifdef __QNX_NBT_EVO__
long long setup_lm_pill_surface(uint32_t surf_id, int pw, int ph) {
    const char* L = "/opt/sys/bin/LayerManagerControl";
    char cmd[640];
    std::snprintf(cmd, sizeof(cmd),
                  "unset LD_PRELOAD; "
                  "%s set surface %u source region 0 0 %d %d 2>/dev/null; "
                  "%s set surface %u destination region 0 0 %d %d 2>/dev/null; "
                  "%s set surface %u visibility 1 2>/dev/null; "
                  "%s get surface %u 2>&1",
                  L, surf_id, pw, ph, L, surf_id, pw, ph, L, surf_id, L, surf_id);
    FILE* p = ::popen(cmd, "r");
    if (!p) return -1;
    char line[256];
    long long native_id = -1;
    while (std::fgets(line, sizeof(line), p)) {
        const char* k = std::strstr(line, "native surface:");
        if (k) native_id = std::strtoll(k + 15, nullptr, 10);
    }
    ::pclose(p);
    return native_id;
}
#endif

} // namespace

const uint32_t VolumeOsd::kSurfaceId;

struct VolumeOsd::Impl {
    uint32_t                                 pw;
    uint32_t                                 ph;
    std::function<void(uint32_t surface_id)> on_ready;
    volatile bool                            running;
    volatile bool                            surface_ready;
    volatile bool                            overlay_shown;
    volatile bool                            dirty;
    volatile int                             level_pct;
    pthread_t                                thread;
    bool                                     thread_started;

    Impl()
        : pw(1280),
          ph(480),
          running(false),
          surface_ready(false),
          overlay_shown(false),
          dirty(false),
          level_pct(50),
          thread_started(false) {}

    static void* thread_entry(void* arg) {
        static_cast<Impl*>(arg)->loop();
        return nullptr;
    }

    void loop() {
#ifdef __QNX_NBT_EVO__
        static const char* const kScreenPaths[] = {
            "libscreen.so.1",
            "libscreen.so",
            "/usr/lib/libscreen.so.1",
            "/lib/libscreen.so.1"
        };
        void* sh = nullptr;
        for (size_t i = 0; i < sizeof(kScreenPaths) / sizeof(kScreenPaths[0]); ++i) {
            sh = ::dlopen(kScreenPaths[i], RTLD_NOW);
            if (sh) break;
        }
        if (!sh) {
            std::printf("[VOL-OSD] libscreen.so unavailable; volume pill disabled\n");
            running = false;
            return;
        }

        auto create_ctx  = reinterpret_cast<fn_screen_create_context_t>(::dlsym(sh, "screen_create_context"));
        auto destroy_ctx = reinterpret_cast<fn_screen_destroy_context_t>(::dlsym(sh, "screen_destroy_context"));
        auto create_win  = reinterpret_cast<fn_screen_create_window_type_t>(::dlsym(sh, "screen_create_window_type"));
        auto destroy_win = reinterpret_cast<fn_screen_destroy_window_t>(::dlsym(sh, "screen_destroy_window"));
        auto create_bufs = reinterpret_cast<fn_screen_create_window_buffers_t>(::dlsym(sh, "screen_create_window_buffers"));
        auto set_win_iv  = reinterpret_cast<fn_screen_set_window_property_iv_t>(::dlsym(sh, "screen_set_window_property_iv"));
        auto set_win_cv  = reinterpret_cast<fn_screen_set_window_property_cv_t>(::dlsym(sh, "screen_set_window_property_cv"));
        auto get_win_pv  = reinterpret_cast<fn_screen_get_window_property_pv_t>(::dlsym(sh, "screen_get_window_property_pv"));
        auto get_buf_pv  = reinterpret_cast<fn_screen_get_buffer_property_pv_t>(::dlsym(sh, "screen_get_buffer_property_pv"));
        auto post_win    = reinterpret_cast<fn_screen_post_window_t>(::dlsym(sh, "screen_post_window"));

        if (!create_ctx || !destroy_ctx || !create_win || !destroy_win || !create_bufs ||
            !set_win_iv || !set_win_cv || !get_win_pv || !get_buf_pv || !post_win) {
            running = false;
            return;
        }

        void* ctx = nullptr;
        void* win = nullptr;
        if (create_ctx(&ctx, kScreenAppContext) != 0 || !ctx) {
            running = false;
            return;
        }
        if (create_win(&win, ctx, kScreenAppWindow) != 0 || !win) {
            destroy_ctx(ctx);
            running = false;
            return;
        }

        char id_str[16];
        std::snprintf(id_str, sizeof(id_str), "%u", kSurfaceId);
        set_win_cv(win, kScreenPropIdString, static_cast<int>(std::strlen(id_str)), id_str);

        int usage = kScreenUsageNative | kScreenUsageWrite;
        set_win_iv(win, kScreenPropUsage, &usage);
        int fmt = kScreenFormatRgba8888;
        set_win_iv(win, kScreenPropFormat, &fmt);
        int sz[2] = { static_cast<int>(pw), static_cast<int>(ph) };
        set_win_iv(win, kScreenPropSourceSize, sz);
        int pos[2] = { 0, 0 };
        set_win_iv(win, kScreenPropPosition, pos);

        if (create_bufs(win, 2) != 0) {
            destroy_win(win);
            destroy_ctx(ctx);
            running = false;
            return;
        }

        void* bufs[2] = { nullptr, nullptr };
        get_win_pv(win, kScreenPropRenderBufs, bufs);
        void* ptrs[2] = { nullptr, nullptr };
        if (bufs[0]) get_buf_pv(bufs[0], kScreenPropPointer, &ptrs[0]);
        if (bufs[1]) get_buf_pv(bufs[1], kScreenPropPointer, &ptrs[1]);
        if (!ptrs[0] || !ptrs[1]) {
            destroy_win(win);
            destroy_ctx(ctx);
            running = false;
            return;
        }

        int frame = 0;
        auto post_level = [&](int lv) {
            uint32_t* px = static_cast<uint32_t*>(ptrs[frame % 2]);
            paint_volume_pill(px, static_cast<int>(pw), static_cast<int>(ph), lv);
            int rect[4] = { 0, 0, static_cast<int>(pw), static_cast<int>(ph) };
            post_win(win, bufs[frame % 2], 1, rect, 0);
            ++frame;
        };

        // Initial transparent post triggers LayerManagerService to create surface 1285
        post_level(-1);

        for (int tries = 0; running && !surface_ready && tries < 12; ++tries) {
            ::usleep(250000);
            long long native_id = setup_lm_pill_surface(kSurfaceId, static_cast<int>(pw), static_cast<int>(ph));
            if (native_id > 0 && native_id != 4294967295LL) {
                surface_ready = true;
                std::printf("[VOL-OSD] LayerManager surface %u ready (%ux%u RGBA8888, native=%lld)\n",
                            kSurfaceId, pw, ph, native_id);
                if (on_ready) {
                    on_ready(kSurfaceId);
                }
            }
        }

        bool was_shown      = false;
        bool pill_up        = false;
        int  cur_pct        = -1;
        uint64_t shown_ms   = 0;
        uint64_t elapsed_ms = 0;

        while (running) {
            const bool shw = overlay_shown;
            if (shw != was_shown) {
                was_shown = shw;
                if (!shw && pill_up) {
                    post_level(-1);
                    pill_up = false;
                    cur_pct = -1;
                }
                dirty = false;
            }

            if (!shw) {
                dirty = false;
                ::usleep(100000);
                elapsed_ms += 100;
                continue;
            }

            const bool want = dirty;
            if (want) dirty = false;
            const int lv = level_pct;

            if (want && lv != cur_pct) {
                post_level(lv);
                pill_up  = true;
                cur_pct  = lv;
                shown_ms = elapsed_ms;
            } else if (want && pill_up) {
                shown_ms = elapsed_ms;
            }

            if (pill_up && (elapsed_ms - shown_ms) >= static_cast<uint64_t>(kHideDurationMs)) {
                post_level(-1);
                pill_up = false;
                cur_pct = -1;
            }

            ::usleep(100000);
            elapsed_ms += 100;
        }

        surface_ready = false;
        destroy_win(win);
        destroy_ctx(ctx);
#endif
    }
};

VolumeOsd::VolumeOsd()
    : impl_(new Impl()) {}

VolumeOsd::~VolumeOsd() {
    stop();
    delete impl_;
    impl_ = nullptr;
}

bool VolumeOsd::start(uint32_t panel_width, uint32_t panel_height,
                      std::function<void(uint32_t surface_id)> on_surface_ready) {
    if (impl_->running) return true;
    impl_->pw        = panel_width > 0 ? panel_width : 1280;
    impl_->ph        = panel_height > 0 ? panel_height : 480;
    impl_->on_ready  = on_surface_ready;
    impl_->dirty     = false;
    impl_->running   = true;
    if (pthread_create(&impl_->thread, nullptr, &Impl::thread_entry, impl_) != 0) {
        impl_->running = false;
        return false;
    }
    impl_->thread_started = true;
    return true;
}

void VolumeOsd::stop() {
    if (!impl_ || !impl_->running) return;
    impl_->running = false;
    if (impl_->thread_started) {
        pthread_join(impl_->thread, nullptr);
        impl_->thread_started = false;
    }
}

void VolumeOsd::set_overlay_shown(bool shown) {
    impl_->overlay_shown = shown;
}

void VolumeOsd::set_volume_percent(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    impl_->level_pct = pct;
    impl_->dirty     = true;
}

bool VolumeOsd::is_surface_ready() const {
    return impl_->surface_ready;
}

} // namespace media
} // namespace carlink
