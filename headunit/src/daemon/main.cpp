#include "ble_advertiser.hpp"
#include "bmw_audio.hpp"
#include "bmw_input.hpp"
#include "carlife_hu.hpp"
#include "carlink_ipc.hpp"
#include "iccoa_ucar_v2.hpp"
#include "id6_env.hpp"
#include "mmr_video_sink.hpp"
#include "rtp_ts_demuxer.hpp"
#include "ucar_protocol.hpp"
#include "usb_carlink.hpp"
#include "video_renderer.hpp"
#include "volume_osd.hpp"
#include "wfd_rtsp.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <errno.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace carlink {
int create_ipc_listen_fd(const char* sock_path);
}

namespace {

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

int create_tcp_listen_fd(uint16_t port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    int reuse = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(port);

    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return -1;
    }
    if (::listen(fd, 4) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

int create_udp_listen_fd(uint16_t port) {
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    int reuse = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    // Enlarge UDP receive buffer to prevent MPEG-TS drops during 1080p/widescreen IDR bursts
    int rcvbuf = 512 * 1024;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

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

void print_ble_preview(const carlink::DaemonConfig& cfg) {
    carlink::protocol::BleAdvConfig bcfg;
    bcfg.device_name = cfg.device_name;
    std::memset(bcfg.bt_mac, 0, sizeof(bcfg.bt_mac));
    bcfg.capabilities = carlink::protocol::BLE_CAP_WIFI_5G_AP |
                        carlink::protocol::BLE_CAP_ROTARY_KNOB |
                        carlink::protocol::BLE_CAP_BT_A2DP_SINK;
    bcfg.pairing_state   = 1;
    bcfg.adv_interval_ms = 100;

    std::vector<uint8_t> adv = carlink::protocol::BleAdvertiser::build_adv_data(bcfg);
    std::vector<uint8_t> sr  = carlink::protocol::BleAdvertiser::build_scan_rsp_data(bcfg);
    std::printf("[BLE] Built universal ICCOA CarLink ADV (%u bytes) & ScanRsp (%u bytes) for '%s'\n",
                static_cast<unsigned>(adv.size()),
                static_cast<unsigned>(sr.size()),
                cfg.device_name);
}

void print_wfd_wifi_credentials() {
    static const char* const kKey = "NBTEvo0715";
    static const size_t kKeyLen   = 10;
    static const char* const kPaths[] = {
        "/var/opt/conn/WFDPass.conf",
        "/fs/sda1/opt/conn/WFDPass.conf"
    };

    char wfd_pass[64] = "";
    const char* used_path = "";
    for (size_t p = 0; p < sizeof(kPaths) / sizeof(kPaths[0]); ++p) {
        FILE* fp = std::fopen(kPaths[p], "rb");
        if (!fp) continue;
        char raw[256];
        size_t n = std::fread(raw, 1, sizeof(raw) - 1, fp);
        std::fclose(fp);
        raw[n] = '\0';

        char hex[256];
        size_t hlen = 0;
        for (size_t i = 0; i < n && hlen + 1 < sizeof(hex); ++i) {
            unsigned char c = static_cast<unsigned char>(raw[i]);
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
                hex[hlen++] = static_cast<char>(c);
            }
        }
        if (hlen >= 16 && (hlen % 2) == 0 && (hlen / 2) < sizeof(wfd_pass)) {
            bool ok = true;
            size_t out_len = hlen / 2;
            for (size_t i = 0; i < out_len; ++i) {
                auto hval = [](char ch) -> int {
                    if (ch >= '0' && ch <= '9') return ch - '0';
                    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
                    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
                    return 0;
                };
                unsigned char b = static_cast<unsigned char>((hval(hex[i * 2]) << 4) | hval(hex[i * 2 + 1]));
                char dec = static_cast<char>(b ^ static_cast<unsigned char>(kKey[i % kKeyLen]));
                if (dec < 0x20 || dec > 0x7e) { ok = false; break; }
                wfd_pass[i] = dec;
            }
            if (ok) {
                wfd_pass[out_len] = '\0';
                used_path = kPaths[p];
                break;
            }
        }
    }

    if (wfd_pass[0] != '\0') {
        std::printf("[WFD-WIFI] Always-on DIRECT-03-BMWxxxxx (wfd0 172.16.222.1) WPA2 Passphrase=%s (from %s)\n",
                    wfd_pass, used_path);
    } else {
        std::printf("[WFD-WIFI] WFDPass.conf not found or unreadable\n");
    }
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

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            cfg_path = argv[++i];
        } else if (std::strcmp(argv[i], "--ipc") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("nbt-carlinkd 1.2.3-id6-universal (QNX 6.5.0 armv7 | 6WA-AtomicDoubleBufSpeedTemp+SyncPlayPause+NavRemain)\n");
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

    std::printf("[DAEMON] Starting nbt-carlinkd v1.2.3-id6-universal (config=%s loaded=%d, display=%ux%u@%ufps dpi=%u touch=%d, 6wa=%d rvc=%d gps=%d autoFS=%d dayNight=%d)\n",
                cfg_path, loaded ? 1 : 0, cfg.width, cfg.height, cfg.fps, cfg.dpi, hu_prof.has_touchscreen ? 1 : 0,
                cfg.hud_6wa_enable, cfg.rvc_auto_yield, cfg.car_gps_speed_feed,
                cfg.auto_start_fullscreen, cfg.auto_day_night);
    print_wfd_wifi_credentials();
    print_ble_preview(cfg);

    int ipc_listen_fd   = carlink::create_ipc_listen_fd(sock_path);
    int iccoa_listen_fd = create_tcp_listen_fd(carlink::protocol::kIccoaAuthPort); // Real OPPO Car+ TCP :57209
    int ctrl_listen_fd  = create_tcp_listen_fd(cfg.control_port);
    int rtsp_listen_fd  = create_tcp_listen_fd(cfg.rtsp_port);
    int uibc_listen_fd  = create_tcp_listen_fd(15551);
    int rtp_tcp_listen  = create_tcp_listen_fd(15550);
    int rtp_udp_fd      = create_udp_listen_fd(15550);

    if (ipc_listen_fd < 0 || iccoa_listen_fd < 0 || ctrl_listen_fd < 0 || rtsp_listen_fd < 0 ||
        uibc_listen_fd < 0 || rtp_tcp_listen < 0 || rtp_udp_fd < 0) {
        std::fprintf(stderr, "[DAEMON] Failed to bind one or more sockets: %s\n", std::strerror(errno));
        return 1;
    }

    int hmi_fd     = -1;
    int iccoa_fd   = -1;
    int ctrl_fd    = -1;
    int rtsp_fd    = -1;
    int uibc_fd    = -1;
    int rtp_tcp_fd = -1;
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

    carlink::media::DemuxCallbacks demux_cbs;
    demux_cbs.on_video_frame = [&video_renderer](const carlink::media::AccessUnit& au) {
        video_renderer.submit_h264_frame(au);
    };
    demux_cbs.on_audio_frame = [&cfg](const carlink::media::AccessUnit& au, uint8_t stream_type) {
        (void)au;
        (void)stream_type;
        // Phase 1 default (audio_backend == 0): media audio runs natively over BMW BT A2DP
        // for zero conflict with HFP calls & PDC radar tones.
        if (cfg.audio_backend == 1) {
            // TODO(Audio PCM Backend): Feed AAC-decoded / LPCM samples to QNX libasound
        }
    };
    carlink::media::RtpTsDemuxer demuxer(demux_cbs);

    // Wire UCar Auth & Control State Machine
    carlink::protocol::UCarCallbacks ucar_cbs;
    ucar_cbs.send_raw = [&ctrl_fd](const uint8_t* data, size_t len) -> bool {
        return send_all(ctrl_fd, data, len);
    };
    ucar_cbs.on_state_changed = [&hmi_fd, &session_state](carlink::SessionState st, const std::string& info) {
        session_state = st;
        push_hmi_status(hmi_fd, st, info);
    };
    ucar_cbs.on_pairing_pin = [](const std::string& pin) {
        std::printf("[DAEMON] >>> SHOW 6-DIGIT PIN ON ID6 SCREEN: %s <<<\n", pin.c_str());
    };
    ucar_cbs.on_wfd_should_start = [&cfg]() {
        std::printf("[DAEMON] Control authenticated; awaiting WFD RTSP on :%u\n", cfg.rtsp_port);
    };
    carlink::protocol::UCarSession ucar_session(cfg, ucar_cbs);

    // Wire Real OPPO ColorOS ICCOA v2 PB3 AUTH/CONTROL Session (TCP :57209)
    carlink::protocol::IccoaV2Callbacks iccoa_cbs;
    iccoa_cbs.send_raw = [&iccoa_fd](const uint8_t* data, size_t len) -> bool {
        return send_all(iccoa_fd, data, len);
    };
    iccoa_cbs.on_authenticated = [&hmi_fd, &session_state, &cfg](const std::string& conn_info) {
        session_state = carlink::STATE_WIFI_HANDOVER;
        push_hmi_status(hmi_fd, session_state, "OPPO_AUTH_OK");
        std::printf("[DAEMON] Real OPPO Car+ authenticated (%s); RTSP ready on :%u\n",
                    conn_info.c_str(), cfg.rtsp_port);
    };
    iccoa_cbs.on_disconnected = [&hmi_fd, &session_state]() {
        session_state = carlink::STATE_IDLE;
        push_hmi_status(hmi_fd, session_state, "DISCONNECTED");
    };
    carlink::protocol::IccoaUCarV2Session iccoa_session(cfg, iccoa_cbs);

    // Start dual-mode QNX libusbdi manager (USB BLE 5.0 ICCOA 0xFCFB advertiser + OPPO USB AOA)
    carlink::protocol::UsbCarlinkCallbacks usb_cbs;
    carlink::protocol::UsbCarlinkManager usb_mgr(cfg, usb_cbs);
    usb_mgr.start();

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
    input_cbs.on_car_speed = [&carlife_hu](int32_t speed_kmh, uint64_t ts_ms) {
        carlife_hu.send_car_speed(speed_kmh, ts_ms);
    };
    input_cbs.on_car_gps = [&carlife_hu](const carlink::protocol::CarlifeCarGpsData& gps) {
        carlife_hu.send_car_gps(gps);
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
    }

    // Wire WFD RTSP M1-M7 Sink Engine
    carlink::protocol::WfdCallbacks wfd_cbs;
    wfd_cbs.send_rtsp = [&rtsp_fd](const std::string& msg) -> bool {
        return send_all(rtsp_fd, reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
    };
    wfd_cbs.on_stream_play = [&hmi_fd, &session_state, &demuxer, &set_projection_visible, &rvc_preempted, &hmi_foreground](
                                 const carlink::protocol::WfdMediaParams& p) {
        demuxer.reset();
        session_state = carlink::STATE_STREAMING;
        push_hmi_status(hmi_fd, session_state, "STREAMING");
        if (!rvc_preempted && hmi_foreground) {
            set_projection_visible(true);
        }
        std::printf("[DAEMON] WFD PLAY active -> RTP UDP :%u (%ux%u@%ufps, UIBC=%s)\n",
                    p.rtp_udp_port, p.width, p.height, p.fps, p.uibc_enabled ? "ON" : "OFF");
    };
    wfd_cbs.on_stream_pause = [&set_projection_visible]() {
        set_projection_visible(false);
        std::printf("[DAEMON] WFD stream paused\n");
    };
    wfd_cbs.on_stream_teardown = [&hmi_fd, &session_state, &set_projection_visible, &demuxer]() {
        set_projection_visible(false);
        demuxer.reset();
        session_state = carlink::STATE_IDLE;
        push_hmi_status(hmi_fd, session_state, "TEARDOWN");
    };
    wfd_cbs.on_interleaved_rtp = [&demuxer](uint8_t ch, const uint8_t* rtp, size_t len) {
        if (ch == 0) {
            demuxer.feed_rtp_packet(rtp, len);
        }
    };
    carlink::protocol::WfdRtspSession wfd_session(cfg, wfd_cbs);

    std::printf("[DAEMON] Ready. IPC=%s | CarLife+7Ch=:17240..19440 | ICCOA-v2=:%u | UCar=:%u | RTSP=:%u | RTP=:15550 | UIBC=:15551\n",
                sock_path, static_cast<unsigned>(carlink::protocol::kIccoaAuthPort), cfg.control_port, cfg.rtsp_port);

    uint8_t rx_buf[8192];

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
        add_fd(iccoa_listen_fd);
        add_fd(ctrl_listen_fd);
        add_fd(rtsp_listen_fd);
        add_fd(uibc_listen_fd);
        add_fd(rtp_tcp_listen);
        add_fd(rtp_udp_fd);
        add_fd(hmi_fd);
        add_fd(iccoa_fd);
        add_fd(ctrl_fd);
        add_fd(rtsp_fd);
        add_fd(uibc_fd);
        add_fd(rtp_tcp_fd);

        struct timeval tv;
        tv.tv_sec  = 0;
        tv.tv_usec = 250000;

        int ret = ::select(max_fd + 1, &rfds, nullptr, nullptr, &tv);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        }

        uint64_t now_s = static_cast<uint64_t>(std::time(nullptr));
        ucar_session.on_timer_tick(now_s);
        usb_mgr.on_timer_tick(now_s);
        video_renderer.on_timer_tick();
        bmw_audio.on_timer_tick();
        bmw_input.on_timer_tick();
        if (ret == 0) continue;

        // High-priority media path: drain UDP RTP/MPEG-TS packet
        if (FD_ISSET(rtp_udp_fd, &rfds)) {
            ssize_t n = ::recvfrom(rtp_udp_fd, rx_buf, sizeof(rx_buf), 0, nullptr, nullptr);
            if (n > 0) {
                demuxer.feed_rtp_packet(rx_buf, static_cast<size_t>(n));
            }
        }

        // Accept TCP / IPC connections
        if (FD_ISSET(ipc_listen_fd, &rfds)) {
            int cfd = ::accept(ipc_listen_fd, nullptr, nullptr);
            if (cfd >= 0) {
                if (hmi_fd >= 0) ::close(hmi_fd);
                hmi_fd = cfd;
                std::printf("[DAEMON] HMI plugin connected\n");
            }
        }
        if (FD_ISSET(iccoa_listen_fd, &rfds)) {
            int pfd = ::accept(iccoa_listen_fd, nullptr, nullptr);
            if (pfd >= 0) {
                if (iccoa_fd >= 0) ::close(iccoa_fd);
                iccoa_fd = pfd;
                iccoa_session.on_connected();
            }
        }
        if (FD_ISSET(rtp_tcp_listen, &rfds)) {
            int tfd = ::accept(rtp_tcp_listen, nullptr, nullptr);
            if (tfd >= 0) {
                if (rtp_tcp_fd >= 0) ::close(rtp_tcp_fd);
                rtp_tcp_fd = tfd;
                std::printf("[DAEMON] RTP/AVP/TCP media peer connected on :15550\n");
            }
        }
        if (FD_ISSET(ctrl_listen_fd, &rfds)) {
            int pfd = ::accept(ctrl_listen_fd, nullptr, nullptr);
            if (pfd >= 0) {
                if (ctrl_fd >= 0) ::close(ctrl_fd);
                ctrl_fd = pfd;
                ucar_session.on_connected();
            }
        }
        if (FD_ISSET(rtsp_listen_fd, &rfds)) {
            int rfd = ::accept(rtsp_listen_fd, nullptr, nullptr);
            if (rfd >= 0) {
                if (rtsp_fd >= 0) ::close(rtsp_fd);
                rtsp_fd = rfd;
                wfd_session.on_connected();
            }
        }
        if (FD_ISSET(uibc_listen_fd, &rfds)) {
            int ufd = ::accept(uibc_listen_fd, nullptr, nullptr);
            if (ufd >= 0) {
                if (uibc_fd >= 0) ::close(uibc_fd);
                uibc_fd = ufd;
                std::printf("[DAEMON] UIBC input TCP channel connected\n");
            }
        }

        // Read Real OPPO Car+ ICCOA v2 PB3 TCP (:57209)
        if (iccoa_fd >= 0 && FD_ISSET(iccoa_fd, &rfds)) {
            ssize_t n = ::recv(iccoa_fd, rx_buf, sizeof(rx_buf), 0);
            if (n > 0) {
                iccoa_session.on_bytes_received(rx_buf, static_cast<size_t>(n));
            } else {
                ::close(iccoa_fd);
                iccoa_fd = -1;
                iccoa_session.on_disconnected();
            }
        }

        // Read RTP-over-TCP media stream (:15550)
        if (rtp_tcp_fd >= 0 && FD_ISSET(rtp_tcp_fd, &rfds)) {
            ssize_t n = ::recv(rtp_tcp_fd, rx_buf, sizeof(rx_buf), 0);
            if (n > 0) {
                demuxer.feed_rtp_packet(rx_buf, static_cast<size_t>(n));
            } else {
                ::close(rtp_tcp_fd);
                rtp_tcp_fd = -1;
            }
        }

        // Read UCar Control TCP
        if (ctrl_fd >= 0 && FD_ISSET(ctrl_fd, &rfds)) {
            ssize_t n = ::recv(ctrl_fd, rx_buf, sizeof(rx_buf), 0);
            if (n > 0) {
                ucar_session.on_bytes_received(rx_buf, static_cast<size_t>(n));
            } else {
                ::close(ctrl_fd);
                ctrl_fd = -1;
                ucar_session.on_disconnected();
            }
        }

        // Read WFD RTSP TCP (including optional TCP interleaved RTP)
        if (rtsp_fd >= 0 && FD_ISSET(rtsp_fd, &rfds)) {
            ssize_t n = ::recv(rtsp_fd, rx_buf, sizeof(rx_buf), 0);
            if (n > 0) {
                wfd_session.on_bytes_received(rx_buf, static_cast<size_t>(n));
            } else {
                ::close(rtsp_fd);
                rtsp_fd = -1;
                wfd_session.on_disconnected();
            }
        }

        // Monitor UIBC disconnect
        if (uibc_fd >= 0 && FD_ISSET(uibc_fd, &rfds)) {
            ssize_t n = ::recv(uibc_fd, rx_buf, sizeof(rx_buf), 0);
            if (n <= 0) {
                ::close(uibc_fd);
                uibc_fd = -1;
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
                            std::printf("[DAEMON] Ignoring HMI_HIDE right after console MEDIA/NAV/MAP press\n");
                            break;
                        }
                        hmi_foreground = false;
                        set_projection_visible(false);
                        break;
                    case carlink::IPC_HMI_RVC_PREEMPT:
                        console_stay_until_ms = 0;
                        rvc_preempted = true;
                        set_projection_visible(false); // Immediate safety yield!
                        ucar_session.send_video_focus(false);
                        wfd_session.request_pause();
                        break;
                    case carlink::IPC_HMI_RVC_RELEASE:
                        rvc_preempted = false;
                        ucar_session.send_video_focus(true);
                        wfd_session.request_resume();
                        if (hmi_foreground && session_state == carlink::STATE_STREAMING) {
                            set_projection_visible(true);
                        }
                        break;
                    case carlink::IPC_INPUT_ROTATE: {
                        uint16_t key = (msg.arg0 >= 0) ? 0x0009 : 0x0015;
                        if (uibc_fd >= 0) {
                            auto down = carlink::protocol::UibcEncoder::encode_generic_key(key, true);
                            auto up   = carlink::protocol::UibcEncoder::encode_generic_key(key, false);
                            send_all(uibc_fd, down.data(), down.size());
                            send_all(uibc_fd, up.data(), up.size());
                        }
                        carlife_hu.send_hard_key(msg.arg0 >= 0 ? 22 : 21); // DPAD_RIGHT / DPAD_LEFT
                        ucar_session.send_idrive_input(0x1000, msg.arg0);
                        break;
                    }
                    case carlink::IPC_INPUT_TILT: {
                        int kc = (msg.arg0 == 1) ? 0x17 : (msg.arg0 == 2) ? 0x18 : (msg.arg0 == 3) ? 0x15 : 0x16;
                        carlife_hu.send_hard_key(kc);
                        break;
                    }
                    case carlink::IPC_INPUT_PRESS: {
                        uint16_t uibc_key = carlink::protocol::UibcEncoder::map_bmw_key_to_uibc(msg.arg0);
                        if (uibc_fd >= 0 && uibc_key != 0) {
                            auto pkt = carlink::protocol::UibcEncoder::encode_generic_key(uibc_key, msg.arg1 != 0);
                            send_all(uibc_fd, pkt.data(), pkt.size());
                        }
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
                        ucar_session.send_idrive_input(msg.arg0, msg.arg1);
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
                            bmw_input.set_cluster_enabled(cfg.hud_6wa_enable != 0);
                            bmw_input.set_rvc_auto_yield_enabled(cfg.rvc_auto_yield != 0);
                            bmw_input.set_car_sensor_feed_enabled(cfg.car_gps_speed_feed != 0);
                            carlife_hu.set_car_sensor_feed_enabled(cfg.car_gps_speed_feed != 0);
                            carlife_hu.set_auto_day_night_enabled(cfg.auto_day_night != 0);
                            std::printf("[DAEMON] Hot-reloaded settings: 6wa=%d rvc=%d gps=%d autoFS=%d dayNight=%d knob=%d\n",
                                        cfg.hud_6wa_enable, cfg.rvc_auto_yield, cfg.car_gps_speed_feed,
                                        cfg.auto_start_fullscreen, cfg.auto_day_night, cfg.knob_mode);
                        }
                        break;
                    }
                    case carlink::IPC_CAR_DAYNIGHT: {
                        if (msg.arg0 == 1 || msg.arg0 == 2) {
                            bool is_night = (msg.arg0 == 2);
                            std::printf("[DAEMON] BMW CDS Day/Night -> %s (auto=%d)\n",
                                        is_night ? "NIGHT" : "DAY", cfg.auto_day_night);
                            carlife_hu.send_day_night_mode(is_night);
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
    usb_mgr.stop();
    volume_osd.stop();
    bmw_audio.shutdown();
    video_renderer.shutdown();
    if (hmi_fd >= 0) ::close(hmi_fd);
    if (ctrl_fd >= 0) ::close(ctrl_fd);
    if (rtsp_fd >= 0) ::close(rtsp_fd);
    if (uibc_fd >= 0) ::close(uibc_fd);
    ::close(rtp_udp_fd);
    ::close(uibc_listen_fd);
    ::close(rtsp_listen_fd);
    ::close(ctrl_listen_fd);
    ::close(ipc_listen_fd);
    ::unlink(sock_path);
    ::unlink(carlink::kPidFilePath);
    return 0;
}
