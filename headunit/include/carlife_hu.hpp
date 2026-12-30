#pragma once

#include "carlife_media_info.hpp"
#include "carlink_ipc.hpp"
#include "rtp_ts_demuxer.hpp"

#include <stdint.h>
#include <functional>
#include <string>
#include <vector>

namespace carlink {
namespace protocol {

// CarLife+ 7-channel direct ports (when HU connects outbound to Phone)
static const uint16_t kCarlifeDirectPorts[7] = {
    7240, // 0: CMD   (8B header)
    8240, // 1: VIDEO (12B header)
    9240, // 2: MEDIA (12B header)
    9241, // 3: TTS   (12B header)
    9242, // 4: VR    (12B header)
    9340, // 5: TOUCH (8B header)
    9440  // 6: DATA  (8B header)
};

// CarLife+ 7-channel reverse-bridge ports (when Phone App connects outbound to HU over Wi-Fi)
// Solves OPPO ColorOS binding 127.0.0.1:7240..9440 without root/BLE/USB dongle!
static const uint16_t kCarlifeBridgePorts[7] = {
    17240, // 0: CMD
    18240, // 1: VIDEO
    19240, // 2: MEDIA
    19241, // 3: TTS
    19242, // 4: VR
    19340, // 5: TOUCH
    19440  // 6: DATA
};

enum CarlifeChIndex {
    CL_CH_CMD   = 0,
    CL_CH_VIDEO = 1,
    CL_CH_MEDIA = 2,
    CL_CH_TTS   = 3,
    CL_CH_VR    = 4,
    CL_CH_TOUCH = 5,
    CL_CH_DATA  = 6,
    CL_CH_COUNT = 7
};

struct CarlifeNavTurnInfo {
    bool        active;        // true = navigating, false = guidance ended
    int32_t     action;        // CarlifeNaviNextTurnInfo.action: 1=START, 2=UPDATE, 3=END/ARRIVED
    int32_t     next_turn;     // CarlifeNaviNextTurnInfo.nextTurn: 1=straight, 2=slight-R, 3=R, 7=L, 24=arrive...
    std::string road_name;     // Upcoming road name (UTF-8)
    int32_t     total_dist_m;  // Total remaining route distance (meters, field 4)
    int32_t     remain_dist_m; // Remaining distance to next turn (meters, field 5)
    int32_t     remain_time_s; // Remaining route time (seconds, field 7)
};

struct CarlifeNaviAssistInfo {
    bool    active;            // true = camera/sign active, false = passed/ended
    int32_t action;            // 1=START, 2=UPDATE, 3=END
    int32_t assistant_type;    // 1=speed cam, 2=red-light, 3=interval speed, etc.
    int32_t traffic_sign_type; // traffic sign code
    int32_t total_dist_m;
    int32_t remain_dist_m;     // meters to camera/sign
    int32_t camera_speed;      // speed limit in km/h (e.g. 60, 80, 100, 120)
};

struct CarlifeCarGpsData {
    int32_t  lat_e6;           // degrees * 1e6 (CarlifeCarGps field 3)
    int32_t  lon_e6;           // degrees * 1e6 (CarlifeCarGps field 4)
    int32_t  height_m;         // meters above sea level (field 5)
    uint32_t speed_kmh;        // km/h (field 6)
    uint32_t heading_deg;      // 0..359 CW from true north (field 7)
    uint32_t year, month, day, hrs, min, sec;
    uint32_t fix;              // 0=none, 1=2D/3D
    uint32_t hdop_x10;
    uint32_t vdop_x10;
    uint32_t sats_used;
    uint64_t timestamp_ms;
};

struct CarlifeHuCallbacks {
    std::function<void(SessionState, const std::string&)>     on_state_changed;
    std::function<void(uint32_t, uint32_t)>                   on_video_size_changed;
    std::function<void(const media::AccessUnit&)>             on_video_frame;

    // Decoded CarLife+ MEDIA audio (0x30001..0x30006, 44.1k/48k stereo S16LE PCM)
    std::function<void(uint32_t rate, uint32_t ch, uint32_t bits)> on_media_audio_init;
    std::function<void(bool pause_only)>                      on_media_audio_stop;
    std::function<void(const uint8_t* pcm, size_t len)>       on_media_audio_pcm;

    // Decoded CarLife+ TTS / Voice Assistant speech (0x40001..0x40003, 16k/24k/48k S16LE PCM)
    std::function<void(uint32_t rate, uint32_t ch, uint32_t bits)> on_tts_audio_init;
    std::function<void()>                                     on_tts_audio_stop;
    std::function<void(const uint8_t* pcm, size_t len)>       on_tts_audio_pcm;

    // CarLife+ Voice Recognition (VR) HU roof microphone open/close request from phone
    std::function<void(bool open)>                            on_vr_mic_request;

    // CarLife+ Turn-by-Turn Navigation Guidance (0x10030 CarlifeNaviNextTurnInfo)
    std::function<void(const CarlifeNavTurnInfo& info)>       on_nav_turn_info;

    // CarLife+ Cruise / Navigation Speed-Camera & Speed-Limit Guidance (0x10047 CarlifeNaviAssitantGuideInfo)
    std::function<void(const CarlifeNaviAssistInfo& info)>    on_navi_assist_info;

    // CarLife+ media metadata (0x10035 / 65589). Optional: not every phone sends it.
    std::function<void(const CarlifeMediaInfo&)>              on_media_info;

    // CarLife+ playback position (0x10036 / 65590), milliseconds.
    std::function<void(uint32_t position_ms)>                 on_media_progress;

    // Media channel play/pause/stop state (0x30001/2/3/4/6).
    std::function<void(CarlifeMediaPlayState)>                on_media_play_state;
};

/**
 * Universal Zero-Hardware CarLife+ 7-Channel HU Receiver for BMW NBT EVO (ID5/ID6).
 *
 * Works with stock OPPO Car+ (com.oplus.ocar), Xiaomi CarWith, vivo Jovi InCar, Honor Auto:
 *  - Mode A (Reverse-Bridge, Primary): accepts 7 TCP streams on :17240..19440 from our
 *    zero-root Android companion app (which bridges local 127.0.0.1:7240..9440 over BMW Wi-Fi).
 *  - Mode B (Direct Outbound): periodically checks /var/opt/conn/dhcpd.wfd0.leases for any peer
 *    directly exposing TCP :7240 and opens all 7 outbound sockets.
 *  - Decrypts H.264 Annex-B video chunks (0x20001) -> MmrVideoSink (IVA-HD).
 *  - Decrypts & parses MEDIA (0x30001/0x30006) & TTS (0x40001/0x40003) -> BmwAudioEngine (A2I 0x1d0).
 *  - AES/ECB/PKCS5-encrypts BMW iDrive rotary/button hard keys (0x68008), ID6 multi-touch (0x68001),
 *    steering-wheel Voice Assistant wake-up, and 16kHz mono roof microphone VR uplink (0x58001).
 */
class CarlifeHuServer {
public:
    CarlifeHuServer(const DaemonConfig& cfg, const CarlifeHuCallbacks& cbs);
    ~CarlifeHuServer();

    bool start();
    void stop();

    bool is_streaming() const;

    // Update real H.264 stream dimensions (from 0x10008 or H.264 SPS) for exact touch coordinate scaling
    void set_stream_size(uint32_t w, uint32_t h);

    // Input forwarding from BMW ID6 HMI / UDP 30567 Touch / MOST iDrive ZBE & MFL
    bool send_hard_key(int android_keycode);
    bool send_touch(int action, int panel_x, int panel_y); // action: 0=DOWN, 1=MOVE, 2=UP
    // Composite multi-touch 0x68001 (MotionEvent action: 0=DOWN, 1=UP, 2=MOVE, 5|(idx<<8)=PTR_DOWN, 6|(idx<<8)=PTR_UP)
    bool send_touch_action(int motion_action, int panel_x0, int panel_y0, int panel_x1 = -1, int panel_y1 = -1);

    // Steering-wheel Voice Assistant trigger (wakes OPPO Car+ Xiaobu / Breeno Voice Assistant)
    bool trigger_voice_assistant(bool overlay_visible);

    // Console MEDIA(4) / NAV(5) / MAP(6) shortcut launcher (CarLife HardKey + OPPO Car+ left dock tap)
    bool launch_dock_app(int console_slot, bool overlay_visible);

    // Stream 16kHz 16-bit mono PCM from BMW roof microphone over CL_CH_VR (0x58001 MSG_VR_DATA)
    bool send_vr_mic_pcm(const uint8_t* pcm_s16le, size_t byte_len);

    // BMW Vehicle Telemetry -> CarLife+ Navigation feedback (CL_CH_DATA: 0x1800F / 0x18010 / 0x18029)
    bool send_car_speed(int32_t speed_kmh, uint64_t timestamp_ms);
    bool send_car_gps(const CarlifeCarGpsData& gps);
    bool send_car_gear(int32_t carlife_gear); // 1=P, 2=R, 3=N, 4=D

    // BMW Auto-Headlight Day/Night -> CarLife+ Theme Switch (CL_CH_CMD: 0x18078 CarlifeThemeChange)
    bool send_day_night_mode(bool is_night);

    // Live runtime setting toggles (hot-reloaded from carlink.ini)
    void set_car_sensor_feed_enabled(bool enabled);
    void set_auto_day_night_enabled(bool enabled);

    // Standalone self-test for RSA-2048 + AES-ECB crypto readiness
    static bool self_test_crypto(std::string* out_report);

private:
    struct Impl;
    Impl* impl_;
};

} // namespace protocol
} // namespace carlink
