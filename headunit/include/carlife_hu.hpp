#pragma once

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

struct CarlifeHuCallbacks {
    std::function<void(SessionState, const std::string&)> on_state_changed;
    std::function<void(const media::AccessUnit&)>         on_video_frame;
    std::function<void(const uint8_t*, size_t, int)>      on_audio_pcm; // ch: MEDIA/TTS
};

/**
 * Universal Zero-Hardware CarLife+ 7-Channel HU Receiver for BMW NBT EVO (ID5/ID6).
 *
 * Works with stock OPPO Car+ (com.oplus.ocar), Xiaomi CarWith, vivo Jovi InCar, Honor Auto:
 *  - Mode A (Reverse-Bridge, Primary): accepts 7 TCP streams on :17240..19440 from our
 *    zero-root Android companion app (which bridges local 127.0.0.1:7240..9440 over BMW Wi-Fi).
 *  - Mode B (Direct Outbound): periodically checks /var/opt/conn/dhcpd.wfd0.leases (and optional
 *    phone_ip) for any peer directly exposing TCP :7240 and opens all 7 outbound sockets.
 *  - Runs the full CarLife+ handshake (0x18001 -> 0x18048 -> 0x1804a/0x18003/0x18027/0x18052
 *    -> pre-warmed RSA-2048 0x1806b -> RSA PKCS#1 v1.5 decrypt AES key 0x1006c -> 0x1806d
 *    -> AES/ECB/PKCS5 0x18007 BMW CID size -> 0x18009 VIDEO_ACK).
 *  - Decrypts H.264 Annex-B video chunks (0x20001) and feeds directly into MmrVideoSink (IVA-HD).
 *  - Sends BMW iDrive rotary/button hard keys (0x68008) & ID6 touch (0x68002/3/4) on TOUCH channel.
 */
class CarlifeHuServer {
public:
    CarlifeHuServer(const DaemonConfig& cfg, const CarlifeHuCallbacks& cbs);
    ~CarlifeHuServer();

    bool start();
    void stop();

    bool is_streaming() const;

    // Input forwarding from BMW ID6 HMI / iDrive ZBE / MFL
    bool send_hard_key(int android_keycode);
    bool send_touch(int action, int x, int y); // action: 0=DOWN, 1=MOVE, 2=UP

    // Standalone self-test for RSA-2048 + AES-ECB crypto readiness
    static bool self_test_crypto(std::string* out_report);

private:
    struct Impl;
    Impl* impl_;
};

} // namespace protocol
} // namespace carlink
