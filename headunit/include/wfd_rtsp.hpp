#pragma once

#include "carlink_ipc.hpp"

#include <stdint.h>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace carlink {
namespace protocol {

enum WfdState {
    WFD_IDLE = 0,
    WFD_M1_OPTIONS_DONE,
    WFD_M3_CAPS_SENT,
    WFD_M4_PARAMS_SET,
    WFD_M6_SETUP_DONE,
    WFD_M7_PLAYING,
    WFD_PAUSED,
};

struct WfdMediaParams {
    uint16_t    rtp_udp_port;      // Local UDP port for RTP/MPEG-TS (default 15550)
    uint16_t    uibc_tcp_port;     // Local TCP port for UIBC input back-channel (default 15551)
    uint32_t    width;             // e.g. 1280 (F30 8.8") or 1440 (10.25")
    uint32_t    height;            // e.g. 480 or 540
    uint32_t    fps;               // e.g. 30
    std::string presentation_url;  // e.g. rtsp://192.168.43.10/wfd1.0/streamid=0
    std::string session_id;
    bool        uibc_enabled;
};

struct WfdCallbacks {
    std::function<bool(const std::string&)> send_rtsp;
    std::function<void(const WfdMediaParams&)> on_stream_play;
    std::function<void()> on_stream_pause;
    std::function<void()> on_stream_teardown;
    // Optional: handles RTP-over-RTSP TCP interleaved packets ('$'<ch><len><rtp>) used by some ColorOS builds
    std::function<void(uint8_t channel, const uint8_t* rtp, size_t len)> on_interleaved_rtp;
};

/**
 * Wi-Fi Display (Miracast / ICCOA CarLink heycast) RTSP 1.0 Sink Engine.
 * Handles M1-M7 negotiation (both WFD Sink-triggered M6/M7 and Source-driven SETUP/PLAY).
 */
class WfdRtspSession {
public:
    WfdRtspSession(const DaemonConfig& cfg, const WfdCallbacks& cbs);

    void on_connected();
    void on_disconnected();
    void on_bytes_received(const uint8_t* data, size_t len);

    // Trigger RTSP PAUSE / PLAY on RVC/PDC preemption & release
    bool request_pause();
    bool request_resume();

    WfdState state() const { return state_; }
    const WfdMediaParams& media_params() const { return params_; }

private:
    void parse_and_dispatch();
    void handle_request(const std::string& method,
                        const std::string& uri,
                        const std::map<std::string, std::string>& headers,
                        const std::string& body);
    void handle_response(int status_code,
                         const std::map<std::string, std::string>& headers,
                         const std::string& body);

    std::string build_wfd_video_formats() const;
    std::string build_get_param_body(const std::string& req_body) const;
    void send_sink_setup();
    void send_sink_play();
    void send_reply(int cseq, const std::string& extra_headers, const std::string& body);

    DaemonConfig   cfg_;
    WfdCallbacks   cbs_;
    WfdState       state_;
    WfdMediaParams params_;
    std::string    rx_buf_;
    int            local_cseq_;
    std::string    pending_sink_method_;
};

/**
 * WFD UIBC (User Input Back Channel) Packet Builder (WFD Technical Spec Section 4.11).
 * Maps BMW iDrive ZBE rotary knob & MFL steering wheel events into standard UIBC packets.
 */
class UibcEncoder {
public:
    // Generic Input Category (0x00) - Key Down (0x03) / Key Up (0x04)
    static std::vector<uint8_t> encode_generic_key(uint16_t key_code_1, bool pressed);

    // Generic Input Category (0x00) - SingleTouch Down(0)/Up(1)/Move(2) for virtual cursor mode
    static std::vector<uint8_t> encode_generic_touch(uint8_t event_type,
                                                     uint8_t pointer_id,
                                                     uint16_t x,
                                                     uint16_t y);

    // Map BMW iDrive ZBE / MFL key codes to Android/UIBC key codes
    static uint16_t map_bmw_key_to_uibc(int32_t bmw_key_code);

    // Real OPPO ColorOS JSON UIBC packets (verified on ColorOS 14-17 Car+)
    static std::vector<uint8_t> encode_coloros_key_json(int32_t android_keycode, int32_t action = 2);
    static std::vector<uint8_t> encode_coloros_touch_json(uint8_t action,
                                                          uint32_t width,
                                                          uint32_t height,
                                                          uint32_t x,
                                                          uint32_t y);
    static int32_t map_bmw_key_to_android(int32_t bmw_key_code);
};

} // namespace protocol
} // namespace carlink
