#include "video_renderer.hpp"

#include <cstdio>
#include <cstring>

#ifdef CARLINK_USE_QNX_SCREEN
#include <screen/screen.h>
#endif

#ifdef CARLINK_USE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
}
#endif

namespace carlink {
namespace media {

struct VideoRenderer::Impl {
#ifdef CARLINK_USE_QNX_SCREEN
    screen_context_t screen_ctx;
    screen_window_t  screen_win;
    screen_buffer_t  screen_bufs[2];
    int              buf_idx;
#endif
#ifdef CARLINK_USE_FFMPEG
    const AVCodec*   codec;
    AVCodecContext*  av_ctx;
    AVFrame*         av_frame;
    AVPacket*        av_pkt;
#endif
    Impl() {
        std::memset(this, 0, sizeof(*this));
    }
};

VideoRenderer::VideoRenderer()
    : initialized_(false),
      visible_(false),
      wait_for_idr_(true),
      width_(1280),
      height_(480),
      decoded_frames_(0),
      impl_(new Impl()) {}

VideoRenderer::~VideoRenderer() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

DisplayGeometry VideoRenderer::probe_display_geometry(uint32_t fallback_w, uint32_t fallback_h) {
    DisplayGeometry geom = { fallback_w, fallback_h };
#ifdef CARLINK_USE_QNX_SCREEN
    screen_context_t ctx = nullptr;
    if (screen_create_context(&ctx, SCREEN_APPLICATION_CONTEXT) == 0 && ctx) {
        int ndisplays = 0;
        if (screen_get_context_property_iv(ctx, SCREEN_PROPERTY_DISPLAY_COUNT, &ndisplays) == 0 &&
            ndisplays > 0) {
            screen_display_t displays[4];
            int count = ndisplays > 4 ? 4 : ndisplays;
            if (screen_get_context_property_pv(ctx, SCREEN_PROPERTY_DISPLAYS,
                                               reinterpret_cast<void**>(displays)) == 0) {
                int size[2] = { 0, 0 };
                if (screen_get_display_property_iv(displays[0], SCREEN_PROPERTY_SIZE, size) == 0 &&
                    size[0] > 0 && size[1] > 0) {
                    geom.width  = static_cast<uint32_t>(size[0]);
                    geom.height = static_cast<uint32_t>(size[1]);
                    std::printf("[VIDEO] QNX Screen probed physical CID size: %ux%u\n",
                                geom.width, geom.height);
                }
            }
        }
        screen_destroy_context(ctx);
    }
#endif
    return geom;
}

bool VideoRenderer::init(uint32_t width, uint32_t height, int z_order) {
    shutdown();
    width_        = width;
    height_       = height;
    wait_for_idr_ = true;
    visible_      = false;

#ifdef CARLINK_USE_QNX_SCREEN
    if (screen_create_context(&impl_->screen_ctx, SCREEN_APPLICATION_CONTEXT) != 0) {
        std::fprintf(stderr, "[VIDEO] screen_create_context() failed\n");
        return false;
    }
    if (screen_create_window(&impl_->screen_win, impl_->screen_ctx) != 0) {
        std::fprintf(stderr, "[VIDEO] screen_create_window() failed\n");
        shutdown();
        return false;
    }

    int usage  = SCREEN_USAGE_WRITE | SCREEN_USAGE_NATIVE;
    int format = SCREEN_FORMAT_NV12;
    int size[2] = { static_cast<int>(width_), static_cast<int>(height_) };
    int pos[2]  = { 0, 0 };
    int vis     = 0; // Start hidden until HMI enters foreground

    screen_set_window_property_iv(impl_->screen_win, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_window_property_iv(impl_->screen_win, SCREEN_PROPERTY_FORMAT, &format);
    screen_set_window_property_iv(impl_->screen_win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_set_window_property_iv(impl_->screen_win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(impl_->screen_win, SCREEN_PROPERTY_POSITION, pos);
    screen_set_window_property_iv(impl_->screen_win, SCREEN_PROPERTY_ZORDER, &z_order);
    screen_set_window_property_iv(impl_->screen_win, SCREEN_PROPERTY_VISIBLE, &vis);

    if (screen_create_window_buffers(impl_->screen_win, 2) != 0 ||
        screen_get_window_property_pv(impl_->screen_win, SCREEN_PROPERTY_RENDER_BUFFERS,
                                      reinterpret_cast<void**>(impl_->screen_bufs)) != 0) {
        std::fprintf(stderr, "[VIDEO] Failed to allocate QNX Screen NV12 double buffers\n");
        shutdown();
        return false;
    }
    screen_flush_context(impl_->screen_ctx, SCREEN_WAIT_IDLE);
    std::printf("[VIDEO] QNX Screen NV12 overlay ready (%ux%u, z=%d)\n", width_, height_, z_order);
#else
    (void)z_order;
    std::printf("[VIDEO] Dry-run VideoRenderer initialized (%ux%u, QNX Screen disabled)\n",
                width_, height_);
#endif

#ifdef CARLINK_USE_FFMPEG
    impl_->codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!impl_->codec) {
        std::fprintf(stderr, "[VIDEO] FFmpeg H.264 decoder not found\n");
        shutdown();
        return false;
    }
    impl_->av_ctx = avcodec_alloc_context3(impl_->codec);
    impl_->av_ctx->thread_count = 2; // Dual-core Cortex-A15 on OMAP5432
    impl_->av_ctx->flags  |= AV_CODEC_FLAG_LOW_DELAY;
    impl_->av_ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    if (avcodec_open2(impl_->av_ctx, impl_->codec, nullptr) < 0) {
        std::fprintf(stderr, "[VIDEO] avcodec_open2(H264) failed\n");
        shutdown();
        return false;
    }
    impl_->av_frame = av_frame_alloc();
    impl_->av_pkt   = av_packet_alloc();
    std::printf("[VIDEO] FFmpeg NEON H.264 low-latency decoder ready (threads=2)\n");
#endif

    initialized_ = true;
    return true;
}

void VideoRenderer::shutdown() {
#ifdef CARLINK_USE_FFMPEG
    if (impl_->av_pkt) { av_packet_free(&impl_->av_pkt); }
    if (impl_->av_frame) { av_frame_free(&impl_->av_frame); }
    if (impl_->av_ctx) { avcodec_free_context(&impl_->av_ctx); }
    impl_->codec = nullptr;
#endif

#ifdef CARLINK_USE_QNX_SCREEN
    if (impl_->screen_win) {
        screen_destroy_window(impl_->screen_win);
        impl_->screen_win = nullptr;
    }
    if (impl_->screen_ctx) {
        screen_destroy_context(impl_->screen_ctx);
        impl_->screen_ctx = nullptr;
    }
#endif
    initialized_ = false;
    visible_     = false;
}

void VideoRenderer::set_visible(bool visible) {
    if (!initialized_) return;
    if (visible_ == visible) return;

    visible_ = visible;
    if (visible_) {
        // After returning from RVC/background, wait cleanly for next IDR keyframe
        wait_for_idr_ = true;
    }

#ifdef CARLINK_USE_QNX_SCREEN
    int vis = visible_ ? 1 : 0;
    screen_set_window_property_iv(impl_->screen_win, SCREEN_PROPERTY_VISIBLE, &vis);
    screen_flush_context(impl_->screen_ctx, SCREEN_WAIT_IDLE);
#endif
    std::printf("[VIDEO] Overlay visibility -> %s\n", visible_ ? "SHOWN" : "HIDDEN (RVC/BG)");
}

bool VideoRenderer::present_nv12_planes(const uint8_t* y_plane, int y_stride,
                                        const uint8_t* u_plane, int u_stride,
                                        const uint8_t* v_plane, int v_stride,
                                        uint32_t frame_w, uint32_t frame_h) {
#ifdef CARLINK_USE_QNX_SCREEN
    screen_buffer_t buf = impl_->screen_bufs[impl_->buf_idx];
    uint8_t* dst_ptr = nullptr;
    int dst_stride = 0;
    int offsets[2] = { 0, 0 };

    if (screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER,
                                      reinterpret_cast<void**>(&dst_ptr)) != 0 || !dst_ptr) {
        return false;
    }
    screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_STRIDE, &dst_stride);
    screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_PLANAR_OFFSETS, offsets);

    uint32_t copy_w = frame_w < width_ ? frame_w : width_;
    uint32_t copy_h = frame_h < height_ ? frame_h : height_;

    // Copy Y luma plane
    for (uint32_t row = 0; row < copy_h; ++row) {
        std::memcpy(dst_ptr + offsets[0] + row * dst_stride,
                    y_plane + row * y_stride,
                    copy_w);
    }

    // Interleave U/V planes into NV12 UV plane
    uint8_t* uv_dst = dst_ptr + offsets[1];
    uint32_t uv_h = copy_h / 2;
    uint32_t uv_w = copy_w / 2;
    for (uint32_t row = 0; row < uv_h; ++row) {
        uint8_t* d = uv_dst + row * dst_stride;
        const uint8_t* u = u_plane + row * u_stride;
        const uint8_t* v = v_plane + row * v_stride;
        for (uint32_t col = 0; col < uv_w; ++col) {
            d[col * 2]     = u[col];
            d[col * 2 + 1] = v[col];
        }
    }

    int dirty[4] = { 0, 0, static_cast<int>(copy_w), static_cast<int>(copy_h) };
    screen_post_window(impl_->screen_win, buf, 1, dirty, 0);
    impl_->buf_idx = (impl_->buf_idx + 1) & 1;
    return true;
#else
    (void)y_plane; (void)y_stride; (void)u_plane; (void)u_stride;
    (void)v_plane; (void)v_stride; (void)frame_w; (void)frame_h;
    return true;
#endif
}

bool VideoRenderer::submit_h264_frame(const AccessUnit& au) {
    if (!initialized_ || au.data.empty()) return false;

    if (wait_for_idr_) {
        if (!au.is_keyframe) {
            return true; // Quietly drop non-IDR frames until sync point
        }
        wait_for_idr_ = false;
    }

#ifdef CARLINK_USE_FFMPEG
    av_packet_unref(impl_->av_pkt);
    impl_->av_pkt->data = const_cast<uint8_t*>(au.data.data());
    impl_->av_pkt->size = static_cast<int>(au.data.size());
    impl_->av_pkt->pts  = static_cast<int64_t>(au.pts_90khz);

    if (avcodec_send_packet(impl_->av_ctx, impl_->av_pkt) == 0) {
        while (avcodec_receive_frame(impl_->av_ctx, impl_->av_frame) == 0) {
            decoded_frames_++;
            if (visible_) {
                present_nv12_planes(impl_->av_frame->data[0], impl_->av_frame->linesize[0],
                                    impl_->av_frame->data[1], impl_->av_frame->linesize[1],
                                    impl_->av_frame->data[2], impl_->av_frame->linesize[2],
                                    static_cast<uint32_t>(impl_->av_frame->width),
                                    static_cast<uint32_t>(impl_->av_frame->height));
            }
        }
    }
#else
    decoded_frames_++;
#endif
    return true;
}

} // namespace media
} // namespace carlink
