#include "bmw_audio.hpp"
#include "bmw_input.hpp"
#include "carlife_hu.hpp"
#include "carlink_ipc.hpp"
#include "id6_env.hpp"
#include "mmr_video_sink.hpp"
#include "usb_carlink.hpp"
#include "video_renderer.hpp"
#include "volume_osd.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace carlink {
int create_ipc_listen_fd(const char* sock_path);
}

namespace {

__attribute__((used))
static const char kGplAttribution[] =
    "NBT-CarLink (GPL-3.0 Free/Open-Source) | Official: https://github.com/chooleys/nbt-car | "
    "WARNING: Free software - NOT FOR SALE. If you paid for this software, you were scammed.";

volatile sig_atomic_t g_running = 1;

void on_signal(int signo) {
    (void)signo;
    g_running = 0;
}

void write_pid_file(const char* path) {
    FILE* fp = std::fopen(path, "w");
    if (fp) {
        std::fprintf(fp, "%d\n", static_cast<int>(::getpid()));
        std::fclose(fp);
    }
}

bool send_all(int fd, const uint8_t* data, size_t len) {
    if (fd < 0) return false;
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, data + sent, len - sent, flags);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

void push_hmi_status(int hmi_fd, carlink::SessionState st, const std::string& info) {
    if (hmi_fd < 0) return;
    carlink::IpcMessage msg;
    std::memset(&msg, 0, sizeof(msg));
    msg.magic  = carlink::kIpcMagic;
    msg.opcode = carlink::IPC_STATUS_UPDATE;
    msg.arg0   = static_cast<int32_t>(st);
    size_t copy_len = info.size() < sizeof(msg.payload) - 1 ? info.size() : sizeof(msg.payload) - 1;
    if (copy_len > 0) {
        std::memcpy(msg.payload, info.data(), copy_len);
        msg.payload_len = static_cast<uint16_t>(copy_len);
    }
    send_all(hmi_fd, reinterpret_cast<const uint8_t*>(&msg), sizeof(msg));
}

} // namespace

void ensure_qnx_runtime_env() {
#ifdef __QNX_NBT_EVO__
    const char* cur_path = std::getenv("PATH");
    if (!cur_path || std::strstr(cur_path, "/opt/sys/bin") == nullptr) {
        ::setenv("PATH", "/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:/opt/sys/bin:/opt/conn/bin:/opt/car/bin:/opt/core/bin", 1);
    }
    const char* cur_ld = std::getenv("LD_LIBRARY_PATH");
    if (!cur_ld || std::strstr(cur_ld, "/opt/sys/lib") == nullptr) {
        char ld_buf[768];
        if (cur_ld && *cur_ld) {
            std::snprintf(ld_buf, sizeof(ld_buf),
                          "/opt/sys/lib:/opt/os/lib:/opt/core/lib:/opt/car/lib:/boot/lib:/lib:/usr/lib:%s", cur_ld);
        } else {
            std::snprintf(ld_buf, sizeof(ld_buf),
                          "/opt/sys/lib:/opt/os/lib:/opt/core/lib:/opt/car/lib:/boot/lib:/lib:/usr/lib");
        }
        ::setenv("LD_LIBRARY_PATH", ld_buf, 1);
    }
#endif
}

int main(int argc, char** argv) {
    ensure_qnx_runtime_env();
    // Line-buffer stdout & unbuffer stderr so logs flush live to /var/opt/carlink/carlink.log
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);

    const char* cfg_path  = carlink::kDefaultConfig;
    const char* sock_path = carlink::kIpcSocketPath;
    bool verbose_log      = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            cfg_path = argv[++i];
        } else if (std::strcmp(argv[i], "--ipc") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (std::strcmp(argv[i], "--verbose") == 0) {
            verbose_log = true;
        } else if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("nbt-carlinkd 1.3.5-id6-universal (QNX 6.5.0 armv7 | GPL-3.0 Free/Open-Source | github.com/chooleys/nbt-car | NOT FOR SALE)\n");
            return 0;
        } else if (std::strcmp(argv[i], "--probe-audio") == 0) {
            std::string report;
            bool ok = carlink::media::BmwAudioEngine::probe_audio(&report);
            std::printf("AUDIO_PROBE=%s (%s)\n", ok ? "OK" : "FAIL", report.c_str());
            return ok ? 0 : 1;
        } else if (std::strcmp(argv[i], "--probe-input") == 0) {
            std::string report;
            bool ok = carlink::BmwInputManager::probe_input(&report);
            std::printf("INPUT_PROBE=%s (%s)\n", ok ? "OK" : "FAIL", report.c_str());
            return ok ? 0 : 1;
        } else if (std::strcmp(argv[i], "--probe-mmr") == 0) {
            std::string report;
            bool ok = carlink::media::MmrVideoSink::probe_mmr(&report);
            std::printf("MMR_PROBE=%s (%s)\n", ok ? "OK" : "FAIL", report.c_str());
            return ok ? 0 : 1;
        } else if (std::strcmp(argv[i], "--test-mdev") == 0) {
            carlink::Id6HeadUnitProfile p = carlink::detect_id6_headunit_profile();
            std::string report;
            bool ok = carlink::media::MmrVideoSink::probe_mdev(p.width, p.height, 30, &report);
            std::printf("MDEV_PROBE=%s (%s)\n", ok ? "OK" : "FAIL", report.c_str());
            return ok ? 0 : 1;
        } else if (std::strcmp(argv[i], "--probe-usb") == 0) {
            std::string report;
            bool ok = carlink::protocol::UsbCarlinkManager::probe_usb(&report);
            std::printf("USB_PROBE=%s (%s)\n", ok ? "OK" : "FAIL", report.c_str());
            return ok ? 0 : 1;
        } else if (std::strcmp(argv[i], "--test-carlife") == 0) {
            std::string report;
            bool ok = carlink::protocol::CarlifeHuServer::self_test_crypto(&report);
            std::printf("CARLIFE_CRYPTO=%s (%s)\n", ok ? "OK" : "FAIL", report.c_str());
            return ok ? 0 : 1;
        } else if (std::strcmp(argv[i], "--test-6wa") == 0) {
            carlink::DaemonConfig tcfg;
            carlink::BmwInputCallbacks tcbs;
            carlink::BmwInputManager mgr(tcfg, false, tcbs);
            mgr.start();
            uint16_t host = 0;
            for (int w = 0; w < 50; ++w) {
                if (mgr.is_cluster_hud_ready(&host)) break;
                ::usleep(100000);
            }
            if (host == 0) {
                std::printf("HUD6WA_TEST=FAIL (no FB 82/00 host found within 5s)\n");
                mgr.stop();
                return 1;
            }
            std::printf("HUD6WA_TEST=DRAWING (node=0x%04X, showing right-turn 250m for 5s)...\n", host);
            mgr.update_cluster_nav(true, 3, 250, 12500, 1080, "CarLife+ 6WA");
            for (int w = 0; w < 50; ++w) {
                mgr.on_timer_tick();
                ::usleep(100000);
            }
            mgr.clear_cluster_nav();
            for (int w = 0; w < 10; ++w) {
                mgr.on_timer_tick();
                ::usleep(50000);
            }
            mgr.stop();
            std::printf("HUD6WA_TEST=OK\n");
            return 0;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    // Production v1.3.0: silence stdout/stderr to /dev/null and remove old disk/shmem log files
    // so /var/opt flash/HDD suffers ZERO continuous logging writes (pass --verbose for manual SSH debug).
    if (!verbose_log) {
        ::unlink("/var/opt/carlink/carlink.log");
        ::unlink("/dev/shmem/nbt-carlink-hmi.log");
        ::unlink("/dev/shmem/nbt-carlink-nav-diag");
        ::unlink("/dev/shmem/nbt-carlink-6wa-diag");
        int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            if (devnull != STDOUT_FILENO && devnull != STDERR_FILENO) {
                ::close(devnull);
            }
        }
    }

    ::mkdir(carlink::kRuntimeDir, 0755);
    write_pid_file(carlink::kPidFilePath);

    carlink::DaemonConfig cfg;
    bool loaded = carlink::load_config(cfg_path, &cfg);

    // Universal BMW / MINI / Supra ID5/ID6 auto-detection (NBT-AAD method: carplay.ini -> QNX Screen -> NBT_SCREEN)
    carlink::Id6HeadUnitProfile hu_prof = carlink::detect_id6_headunit_profile();
    if (cfg.width == 0 || cfg.height == 0) {
        cfg.width  = hu_prof.width;
        cfg.height = hu_prof.height;
    }
    if (cfg.dpi == 0) {
        cfg.dpi = hu_prof.dpi;
    }

    std::printf("[DAEMON] Starting nbt-carlinkd v1.3.5-id6-universal (config=%s loaded=%d, display=%ux%u@%ufps dpi=%u touch=%d, 6wa=%d rvc=%d gps=%d autoFS=%d dayNight=%d wifiSsh=%d)\n",
                cfg_path, loaded ? 1 : 0, cfg.width, cfg.height, cfg.fps, cfg.dpi, hu_prof.has_touchscreen ? 1 : 0,
                cfg.hud_6wa_enable, cfg.rvc_auto_yield, cfg.car_gps_speed_feed,
                cfg.auto_start_fullscreen, cfg.auto_day_night, cfg.wifi_ssh_enable);

    // If user explicitly enabled Wi-Fi SSH toggle in ID6 Settings, bring up wfd0/uap0 port 22 + sshd
    if (cfg.wifi_ssh_enable != 0) {
        int rc = std::system("/opt/carlink/pf_carlink --wifi-ssh-on >/dev/null 2>&1");
        (void)rc;
    }

    // Lightweight v1.3.0: only bind HMI Unix IPC socket (unused ICCOA/UCar/RTSP/UIBC/RTP ports & USB poller removed)
    int ipc_listen_fd = carlink::create_ipc_listen_fd(sock_path);
    if (ipc_listen_fd < 0) {
        std::fprintf(stderr, "[DAEMON] Failed to bind IPC socket: %s\n", std::strerror(errno));
        return 1;
    }

    int hmi_fd = -1;
    bool rvc_preempted = false;
    bool hmi_foreground = false;
    uint64_t console_stay_until_ms = 0;
    carlink::SessionState session_state = carlink::STATE_IDLE;
    auto now_mono_ms = []() -> uint64_t {
        struct timespec ts;
        if (::clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
            return static_cast<uint64_t>(ts.tv_sec) * 1000ULL + static_cast<uint64_t>(ts.tv_nsec / 1000000L);
        }
        return static_cast<uint64_t>(std::time(nullptr)) * 1000ULL;
    };

    // Primary universal ID6 hardware H.264 decoder via QNX Screen wingrp + mm-renderer + mdevpush
    carlink::media::MmrVideoSink video_renderer;
    video_renderer.init(cfg.width, cfg.height, cfg.fps);

    // Native BMW NBT EVO Entertainment Audio (A2I /input_stereo_0 + audioconn 0x1d0 + -12dB TTS ducking + Roof Mic)
    carlink::media::BmwAudioEngine bmw_audio;
    bmw_audio.init();

    // Translucent BMW ID6 Volume Pill Overlay on dedicated LayerManager surface 1285
    carlink::media::VolumeOsd volume_osd;
    volume_osd.start(cfg.width, cfg.height, [&video_renderer](uint32_t surf_id) {
        video_renderer.set_overlay_surface(surf_id);
    });

    auto set_projection_visible = [&video_renderer, &volume_osd](bool vis) {
        volume_osd.set_overlay_shown(vis);
        video_renderer.set_visible(vis);
    };

    // Forward pointer so CarLife+ nav & disconnect callbacks can update/clear BMW 6WA cluster
    carlink::BmwInputManager* bmw_input_ptr = nullptr;

    // Start Zero-Hardware Wireless CarLife+ 7-Channel HU Receiver (Auto-Connect + Beacon :17239)
    carlink::protocol::CarlifeHuCallbacks carlife_cbs;
    carlife_cbs.on_state_changed = [&hmi_fd, &session_state, &video_renderer, &bmw_audio, &set_projection_visible, &rvc_preempted, &hmi_foreground, &bmw_input_ptr, &cfg](
                                       carlink::SessionState st, const std::string& info) {
        session_state = st;
        push_hmi_status(hmi_fd, st, info);
        if (st == carlink::STATE_STREAMING) {
            bmw_audio.on_session_started();
            video_renderer.ensure_mmr_connected();
            if (bmw_input_ptr) bmw_input_ptr->set_cluster_streaming(true);
            if (cfg.auto_start_fullscreen != 0) {
                hmi_foreground = true;
                if (!rvc_preempted) {
                    set_projection_visible(true);
                }
            } else if (hmi_foreground && !rvc_preempted) {
                set_projection_visible(true);
            }
        } else if (st == carlink::STATE_IDLE) {
            hmi_foreground = false;
            if (bmw_input_ptr) bmw_input_ptr->set_cluster_streaming(false);
            bmw_audio.on_session_ended();
            set_projection_visible(false);
            video_renderer.release_session();
        }
    };
    carlife_cbs.on_video_size_changed = [&video_renderer](uint32_t sw, uint32_t sh) {
        video_renderer.set_stream_dimensions(sw, sh);
    };
    carlife_cbs.on_video_frame = [&video_renderer](const carlink::media::AccessUnit& au) {
        video_renderer.submit_h264_frame(au);
    };
    carlife_cbs.on_media_audio_init = [&bmw_audio](uint32_t rate, uint32_t ch, uint32_t bits) {
        bmw_audio.configure_media(rate, ch, bits);
    };
    carlife_cbs.on_media_audio_stop = [&bmw_audio](bool pause_only) {
        bmw_audio.stop_media(pause_only);
    };
    carlife_cbs.on_media_audio_pcm = [&bmw_audio](const uint8_t* pcm, size_t len) {
        bmw_audio.feed_media_pcm(pcm, len);
    };
    carlife_cbs.on_tts_audio_init = [&bmw_audio](uint32_t rate, uint32_t ch, uint32_t bits) {
        bmw_audio.configure_tts(rate, ch, bits);
    };
    carlife_cbs.on_tts_audio_stop = [&bmw_audio]() {
        bmw_audio.stop_tts();
    };
    carlife_cbs.on_tts_audio_pcm = [&bmw_audio](const uint8_t* pcm, size_t len) {
        bmw_audio.feed_tts_pcm(pcm, len);
    };
    carlife_cbs.on_vr_mic_request = [&bmw_audio](bool open) {
        if (open) {
            bmw_audio.start_vr_mic_capture("CarLife 0x10024 VR request");
        } else {
            bmw_audio.stop_vr_mic_capture("CarLife 0x10023 VR end");
        }
    };
    carlife_cbs.on_nav_turn_info = [&bmw_input_ptr](const carlink::protocol::CarlifeNavTurnInfo& nav) {
        if (bmw_input_ptr) {
            bmw_input_ptr->update_cluster_nav(nav.active, nav.next_turn, nav.remain_dist_m,
                                              nav.total_dist_m, nav.remain_time_s, nav.road_name);
        }
    };
    carlife_cbs.on_navi_assist_info = [&bmw_input_ptr](const carlink::protocol::CarlifeNaviAssistInfo& a) {
        if (bmw_input_ptr) {
            bmw_input_ptr->update_cluster_assist(a.active, a.assistant_type, a.camera_speed, a.remain_dist_m);
        }
    };
    carlink::protocol::CarlifeHuServer carlife_hu(cfg, carlife_cbs);
    bmw_audio.set_mic_callback([&carlife_hu](const uint8_t* pcm, size_t len) {
        carlife_hu.send_vr_mic_pcm(pcm, len);
    });
    video_renderer.set_sps_size_callback([&carlife_hu](uint32_t sw, uint32_t sh) {
        carlife_hu.set_stream_size(sw, sh);
    });
    carlife_hu.start();

    // Start Native BMW ID5/ID6 Hardware Input Capture (UDP 30567 Multi-Touch + MOST 0xE5/0x15/0x20)
    carlink::BmwInputCallbacks input_cbs;
    input_cbs.is_overlay_visible = [&video_renderer]() -> bool {
        return video_renderer.is_visible();
    };
    input_cbs.is_streaming = [&carlife_hu, &session_state]() -> bool {
        return carlife_hu.is_streaming() || session_state == carlink::STATE_STREAMING;
    };
    input_cbs.is_a2i_audio_active = [&bmw_audio]() -> bool {
        return bmw_audio.is_a2i_route_active();
    };
    input_cbs.is_media_playing = [&bmw_audio]() -> bool {
        return bmw_audio.is_media_playing();
    };
    input_cbs.on_touch_action = [&carlife_hu](int act, int x0, int y0, int x1, int y1) {
        carlife_hu.send_touch_action(act, x0, y0, x1, y1);
    };
    input_cbs.on_hard_key = [&carlife_hu](int kc) {
        carlife_hu.send_hard_key(kc);
    };
    input_cbs.on_exit_to_idrive = [&hmi_foreground, &set_projection_visible, &console_stay_until_ms]() {
        console_stay_until_ms = 0;
        hmi_foreground = false;
        set_projection_visible(false);
    };
    input_cbs.on_console_app_key = [&console_stay_until_ms, &now_mono_ms, &carlife_hu, &video_renderer](int slot) {
        // Keep CarLife+ fullscreen for 2.2s after console MEDIA/NAV/MAP press even if HmiMain3D switches underneath
        console_stay_until_ms = now_mono_ms() + 2200ULL;
        carlife_hu.launch_dock_app(slot, video_renderer.is_visible());
    };
    input_cbs.on_volume_changed = [&volume_osd](int pct) {
        volume_osd.set_volume_percent(pct);
    };
    input_cbs.on_voice_button = [&carlife_hu, &video_renderer](bool /*is_long*/) {
        carlife_hu.trigger_voice_assistant(video_renderer.is_visible());
    };
    input_cbs.on_rvc_preempt = [&rvc_preempted, &console_stay_until_ms, &hmi_foreground, &session_state, &carlife_hu, &set_projection_visible](bool preempt) {
        rvc_preempted = preempt;
        if (preempt) {
            console_stay_until_ms = 0;
            set_projection_visible(false);
        } else if (hmi_foreground && (carlife_hu.is_streaming() || session_state == carlink::STATE_STREAMING)) {
            set_projection_visible(true);
        }
    };
    struct FusedCarTelemetry {
        int32_t  lat_e6;
        int32_t  lon_e6;
        int32_t  alt_m;
        int32_t  heading_deg;
        int32_t  speed_kmh;
        bool     has_cds_gps;
        bool     has_cds_speed;
        uint64_t last_most_gps_ms;
        uint64_t last_most_speed_ms;
        uint64_t last_gps_push_ms;
        uint64_t last_speed_push_ms;
    } car_tel = {0, 0, 0, 0, 0, false, false, 0, 0, 0, 0};

    auto push_cds_gps_now = [&car_tel, &carlife_hu, &cfg, &now_mono_ms]() {
        if (!car_tel.has_cds_gps || cfg.car_gps_speed_feed == 0 || !carlife_hu.is_streaming()) return;
        const uint64_t now = now_mono_ms();
        if (car_tel.last_most_gps_ms > 0 && (now - car_tel.last_most_gps_ms) <= 2000ULL) return;
        carlink::protocol::CarlifeCarGpsData gps;
        std::memset(&gps, 0, sizeof(gps));
        gps.lat_e6       = car_tel.lat_e6;
        gps.lon_e6       = car_tel.lon_e6;
        gps.height_m     = car_tel.alt_m;
        gps.speed_kmh    = car_tel.speed_kmh > 0 ? static_cast<uint32_t>(car_tel.speed_kmh) : 0U;
        gps.heading_deg  = (car_tel.heading_deg >= 0) ? static_cast<uint32_t>(car_tel.heading_deg % 360) : 0U;
        gps.fix          = 1U;
        gps.hdop_x10     = 10U;
        gps.vdop_x10     = 10U;
        gps.sats_used    = 8U;
        gps.timestamp_ms = static_cast<uint64_t>(std::time(nullptr)) * 1000ULL;
        if (carlife_hu.send_car_gps(gps)) {
            car_tel.last_gps_push_ms = now;
        }
    };

    input_cbs.on_car_speed = [&carlife_hu, &car_tel, &now_mono_ms](int32_t speed_kmh, uint64_t ts_ms) {
        car_tel.speed_kmh = speed_kmh;
        car_tel.last_most_speed_ms = now_mono_ms();
        if (carlife_hu.send_car_speed(speed_kmh, ts_ms)) {
            car_tel.last_speed_push_ms = car_tel.last_most_speed_ms;
        }
    };
    input_cbs.on_car_gps = [&carlife_hu, &car_tel, &now_mono_ms](const carlink::protocol::CarlifeCarGpsData& gps) {
        car_tel.last_most_gps_ms = now_mono_ms();
        if (carlife_hu.send_car_gps(gps)) {
            car_tel.last_gps_push_ms = car_tel.last_most_gps_ms;
        }
    };
    input_cbs.on_car_gear = [&carlife_hu](int32_t cl_gear) {
        carlife_hu.send_car_gear(cl_gear);
    };
    carlink::BmwInputManager bmw_input(cfg, hu_prof.has_touchscreen, input_cbs);
    bmw_input_ptr = &bmw_input;
    bmw_input.start();

    // Seed initial BMW CDS Day/Night & Fuel state if HmiMain3D plugin already cached them in /dev/shmem
    {
        FILE* fdn = std::fopen(carlink::kShmemDayNight, "r");
        if (fdn) {
            int dn = 0;
            if (std::fscanf(fdn, "%d", &dn) == 1 && (dn == 1 || dn == 2)) {
                std::printf("[DAEMON] Loaded cached BMW CDS dayNight=%d (%s)\n", dn, dn == 2 ? "NIGHT" : "DAY");
                carlife_hu.send_day_night_mode(dn == 2);
            }
            std::fclose(fdn);
        }
        FILE* ff = std::fopen(carlink::kShmemFuel, "r");
        if (ff) {
            int pct = -1, rng = -1;
            if (std::fscanf(ff, "%d %d", &pct, &rng) >= 1 && pct >= 0 && pct <= 100) {
                std::printf("[DAEMON] Loaded cached BMW CDS fuel=%d%% range=%dkm\n", pct, rng);
                bmw_input.set_cluster_fuel(pct, rng);
            }
            std::fclose(ff);
        }
        FILE* fb = std::fopen(carlink::kShmemBattery, "r");
        if (fb) {
            int bpct = -1;
            if (std::fscanf(fb, "%d", &bpct) == 1 && bpct >= 0 && bpct <= 100) {
                std::printf("[DAEMON] Loaded cached BMW CDS battery=%d%%\n", bpct);
                bmw_input.set_cluster_battery(bpct);
            }
            std::fclose(fb);
        }
        FILE* ft = std::fopen(carlink::kShmemTemp, "r");
        if (ft) {
            int t10 = -9999;
            if (std::fscanf(ft, "%d", &t10) == 1 && t10 >= -400 && t10 <= 850) {
                std::printf("[DAEMON] Loaded cached BMW CDS extTemp=%d.%dC\n",
                            t10 / 10, (t10 < 0 ? -t10 : t10) % 10);
                bmw_input.set_cluster_ext_temp(t10);
            }
            std::fclose(ft);
        }
        FILE* fg = std::fopen(carlink::kShmemGps, "r");
        if (fg) {
            int lat = 0, lon = 0, alt = -99999, hdg = -1;
            if (std::fscanf(fg, "%d %d %d %d", &lat, &lon, &alt, &hdg) >= 2 && (lat != 0 || lon != 0)) {
                car_tel.lat_e6 = lat;
                car_tel.lon_e6 = lon;
                if (alt > -500 && alt < 9000) car_tel.alt_m = alt;
                if (hdg >= 0 && hdg < 360) car_tel.heading_deg = hdg;
                car_tel.has_cds_gps = true;
                std::printf("[DAEMON] Loaded cached BMW CDS GPS=(%.6f,%.6f) alt=%dm hdg=%d\n",
                            lat / 1000000.0, lon / 1000000.0, car_tel.alt_m, car_tel.heading_deg);
            }
            std::fclose(fg);
        }
    }

    std::printf("[DAEMON] Ready (v1.3.0 lightweight). IPC=%s | CarLife+7Ch=:17240..19440 | Beacon=:17239\n",
                sock_path);

    while (g_running) {
        fd_set rfds;
        FD_ZERO(&rfds);

        int max_fd = -1;
        auto add_fd = [&rfds, &max_fd](int fd) {
            if (fd >= 0) {
                FD_SET(fd, &rfds);
                if (fd > max_fd) max_fd = fd;
            }
        };

        add_fd(ipc_listen_fd);
        add_fd(hmi_fd);

        struct timeval tv;
        tv.tv_sec  = 0;
        tv.tv_usec = 250000;

        int ret = ::select(max_fd + 1, &rfds, nullptr, nullptr, &tv);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        }

        video_renderer.on_timer_tick();
        bmw_audio.on_timer_tick();
        bmw_input.on_timer_tick();

        // Fused 1Hz BMW CDS shark-fin+DR GPS & wheel-speed feed to CarLife+ when streaming
        if (cfg.car_gps_speed_feed != 0 && carlife_hu.is_streaming()) {
            const uint64_t now = now_mono_ms();
            if (car_tel.has_cds_gps &&
                (car_tel.last_most_gps_ms == 0 || (now - car_tel.last_most_gps_ms) > 2000ULL) &&
                (car_tel.last_gps_push_ms == 0 || (now - car_tel.last_gps_push_ms) >= 1000ULL)) {
                push_cds_gps_now();
            }
            if ((car_tel.has_cds_speed || car_tel.last_most_speed_ms > 0) &&
                (car_tel.last_most_speed_ms == 0 || (now - car_tel.last_most_speed_ms) > 1500ULL) &&
                (car_tel.last_speed_push_ms == 0 || (now - car_tel.last_speed_push_ms) >= 1000ULL)) {
                if (carlife_hu.send_car_speed(car_tel.speed_kmh, static_cast<uint64_t>(std::time(nullptr)) * 1000ULL)) {
                    car_tel.last_speed_push_ms = now;
                }
            }
        }
        if (ret == 0) continue;

        // Accept ID6 HMI IPC connection
        if (FD_ISSET(ipc_listen_fd, &rfds)) {
            int cfd = ::accept(ipc_listen_fd, nullptr, nullptr);
            if (cfd >= 0) {
                if (hmi_fd >= 0) ::close(hmi_fd);
                hmi_fd = cfd;
            }
        }

        // Read ID6 HMI IPC (foreground/background, RVC/PDC preempt, iDrive knob & MFL buttons)
        if (hmi_fd >= 0 && FD_ISSET(hmi_fd, &rfds)) {
            carlink::IpcMessage msg;
            ssize_t n = ::recv(hmi_fd, &msg, sizeof(msg), 0);
            if (n == static_cast<ssize_t>(sizeof(msg)) && msg.magic == carlink::kIpcMagic) {
                switch (msg.opcode) {
                    case carlink::IPC_PING:
                        push_hmi_status(hmi_fd, session_state, "PONG");
                        break;
                    case carlink::IPC_HMI_SHOW:
                        hmi_foreground = true;
                        if (!rvc_preempted && session_state == carlink::STATE_STREAMING) {
                            set_projection_visible(true);
                        }
                        break;
                    case carlink::IPC_HMI_HIDE:
                        if (!rvc_preempted && console_stay_until_ms > 0 && now_mono_ms() < console_stay_until_ms) {
                            break;
                        }
                        hmi_foreground = false;
                        set_projection_visible(false);
                        break;
                    case carlink::IPC_HMI_RVC_PREEMPT:
                        console_stay_until_ms = 0;
                        rvc_preempted = true;
                        set_projection_visible(false); // Immediate safety yield!
                        break;
                    case carlink::IPC_HMI_RVC_RELEASE:
                        rvc_preempted = false;
                        if (hmi_foreground && session_state == carlink::STATE_STREAMING) {
                            set_projection_visible(true);
                        }
                        break;
                    case carlink::IPC_INPUT_ROTATE:
                        carlife_hu.send_hard_key(msg.arg0 >= 0 ? 22 : 21); // DPAD_RIGHT / DPAD_LEFT
                        break;
                    case carlink::IPC_INPUT_TILT: {
                        int kc = (msg.arg0 == 1) ? 0x17 : (msg.arg0 == 2) ? 0x18 : (msg.arg0 == 3) ? 0x15 : 0x16;
                        carlife_hu.send_hard_key(kc);
                        break;
                    }
                    case carlink::IPC_INPUT_PRESS: {
                        if (msg.arg1 != 0) {
                            int cl_key = -1;
                            if (msg.arg0 == carlink::KEY_IDRIVE_PUSH) cl_key = 0x14; // CLKEY_OK (20)
                            else if (msg.arg0 == carlink::KEY_IDRIVE_BACK) cl_key = 0x0E; // CLKEY_BACK (14)
                            else if (msg.arg0 == carlink::KEY_IDRIVE_MENU) cl_key = 0x01; // CLKEY_HOME (1)
                            else if (msg.arg0 == carlink::KEY_MFL_NEXT) cl_key = 0x10; // CLKEY_SEEK_ADD (16)
                            else if (msg.arg0 == carlink::KEY_MFL_PREV) cl_key = 0x0F; // CLKEY_SEEK_SUB (15)
                            else if (msg.arg0 == carlink::KEY_MFL_VOICE) {
                                carlife_hu.trigger_voice_assistant(video_renderer.is_visible());
                            }
                            if (cl_key > 0) carlife_hu.send_hard_key(cl_key);
                        }
                        break;
                    }
                    case carlink::IPC_SETTINGS_RELOAD: {
                        carlink::DaemonConfig next_cfg;
                        if (carlink::load_config(cfg_path, &next_cfg)) {
                            cfg.hud_6wa_enable        = next_cfg.hud_6wa_enable;
                            cfg.rvc_auto_yield        = next_cfg.rvc_auto_yield;
                            cfg.car_gps_speed_feed    = next_cfg.car_gps_speed_feed;
                            cfg.auto_start_fullscreen = next_cfg.auto_start_fullscreen;
                            cfg.auto_day_night        = next_cfg.auto_day_night;
                            cfg.knob_mode             = next_cfg.knob_mode;
                            cfg.wifi_ssh_enable       = next_cfg.wifi_ssh_enable;
                            bmw_input.set_cluster_enabled(cfg.hud_6wa_enable != 0);
                            bmw_input.set_rvc_auto_yield_enabled(cfg.rvc_auto_yield != 0);
                            bmw_input.set_car_sensor_feed_enabled(cfg.car_gps_speed_feed != 0);
                            carlife_hu.set_car_sensor_feed_enabled(cfg.car_gps_speed_feed != 0);
                            carlife_hu.set_auto_day_night_enabled(cfg.auto_day_night != 0);
                        }
                        break;
                    }
                    case carlink::IPC_CAR_DAYNIGHT: {
                        if (msg.arg0 == 1 || msg.arg0 == 2) {
                            carlife_hu.send_day_night_mode(msg.arg0 == 2);
                        }
                        break;
                    }
                    case carlink::IPC_CAR_FUEL: {
                        if (msg.arg0 >= 0 && msg.arg0 <= 100) {
                            bmw_input.set_cluster_fuel(msg.arg0, msg.arg1);
                        }
                        break;
                    }
                    case carlink::IPC_CAR_BATTERY: {
                        if (msg.arg0 >= 0 && msg.arg0 <= 100) {
                            bmw_input.set_cluster_battery(msg.arg0);
                        }
                        break;
                    }
                    case carlink::IPC_CAR_TEMP: {
                        if (msg.arg0 >= -400 && msg.arg0 <= 850) {
                            bmw_input.set_cluster_ext_temp(msg.arg0);
                        }
                        break;
                    }
                    case carlink::IPC_CAR_GPS_POS: {
                        if (msg.arg0 != 0 || msg.arg1 != 0) {
                            car_tel.lat_e6 = msg.arg0;
                            car_tel.lon_e6 = msg.arg1;
                            car_tel.has_cds_gps = true;
                            const uint64_t now = now_mono_ms();
                            if (car_tel.last_gps_push_ms == 0 || (now - car_tel.last_gps_push_ms) >= 450ULL) {
                                push_cds_gps_now();
                            }
                        }
                        break;
                    }
                    case carlink::IPC_CAR_GPS_EXT: {
                        if (msg.arg0 > -500 && msg.arg0 < 9000) {
                            car_tel.alt_m = msg.arg0;
                        }
                        if (msg.arg1 >= 0 && msg.arg1 < 360) {
                            car_tel.heading_deg = msg.arg1;
                        }
                        break;
                    }
                    case carlink::IPC_CAR_SPEED: {
                        if (msg.arg0 >= 0 && msg.arg0 <= 350) {
                            car_tel.speed_kmh = msg.arg0;
                            car_tel.has_cds_speed = true;
                            const uint64_t now = now_mono_ms();
                            if (cfg.car_gps_speed_feed != 0 && carlife_hu.is_streaming() &&
                                (car_tel.last_most_speed_ms == 0 || (now - car_tel.last_most_speed_ms) > 1500ULL) &&
                                (car_tel.last_speed_push_ms == 0 || (now - car_tel.last_speed_push_ms) >= 450ULL)) {
                                if (carlife_hu.send_car_speed(car_tel.speed_kmh, static_cast<uint64_t>(std::time(nullptr)) * 1000ULL)) {
                                    car_tel.last_speed_push_ms = now;
                                }
                            }
                        }
                        break;
                    }
                    default:
                        break;
                }
            } else {
                ::close(hmi_fd);
                hmi_fd = -1;
            }
        }
    }

    bmw_input.stop();
    carlife_hu.stop();
    volume_osd.stop();
    bmw_audio.shutdown();
    video_renderer.shutdown();
    if (hmi_fd >= 0) ::close(hmi_fd);
    ::close(ipc_listen_fd);
    ::unlink(sock_path);
    ::unlink(carlink::kPidFilePath);
    return 0;
}
