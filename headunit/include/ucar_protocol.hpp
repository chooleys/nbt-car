#pragma once

#include "carlink_crypto.hpp"
#include "carlink_ipc.hpp"

#include <stdint.h>
#include <functional>
#include <string>
#include <vector>

namespace carlink {
namespace protocol {

// ============================================================================
// UCar / ICCOA CarLink Binary Frame Layout (12-byte big-endian header)
//   [0..1]  magic        = 0x55 0x43 ('U', 'C')
//   [2]     version      = 0x01
//   [3]     flags        = bit0: ENCRYPTED (AES-128-GCM), bit1: ACK_REQ
//   [4..5]  opcode       = uint16 BE (UCarOpcode)
//   [6..7]  seq          = uint16 BE (monotonic sequence number)
//   [8..9]  payload_len  = uint16 BE (bytes following header, max 65500)
//   [10..11] header_crc  = uint16 BE (CRC-16/CCITT over bytes [0..9])
//   [12..]  payload      = plaintext TLV or AES-GCM (IV[12] || CT || Tag[16])
// ============================================================================
static const uint8_t  kUCarMagic0       = 0x55; // 'U'
static const uint8_t  kUCarMagic1       = 0x43; // 'C'
static const uint8_t  kUCarVersion      = 0x01;
static const size_t   kUCarHeaderSize   = 12;
static const uint16_t kUCarMaxPayload   = 65500;

enum UCarFrameFlags : uint8_t {
    UCAR_FLAG_NONE      = 0x00,
    UCAR_FLAG_ENCRYPTED = 0x01,
    UCAR_FLAG_ACK_REQ   = 0x02,
};

enum UCarOpcode : uint16_t {
    // Phase 1: Auth & Session Establishment (TCP :57219)
    OP_AUTH_REQUEST       = 0x0001, // Phone -> Car: ephemeral P-256 pubkey + phone info
    OP_AUTH_CHALLENGE     = 0x0002, // Car -> Phone: car P-256 pubkey + 16B salt + device_id
    OP_AUTH_CONFIRM       = 0x0003, // Phone -> Car (encrypted): HMAC(auth_key, label||salt)
    OP_AUTH_RESULT        = 0x0004, // Car -> Phone (encrypted): status=0 (OK) + car HMAC

    // Phase 2: Capability & Display Negotiation
    OP_CAR_INFO_REQ       = 0x0010, // Phone -> Car
    OP_CAR_INFO_RSP       = 0x0011, // Car -> Phone: BMW model, res, fps, dpi, rotary flag, RTSP port
    OP_WFD_READY_NOTIFY   = 0x0012, // Car -> Phone: RTSP server listening on :7236

    // Phase 3: Active Control, Heartbeat & Focus Arbitration
    OP_HEARTBEAT          = 0x0020, // Bidirectional keepalive (every 3s)
    OP_HEARTBEAT_ACK      = 0x0021,
    OP_VIDEO_FOCUS        = 0x0030, // Car -> Phone: 0=PROJECTION, 1=NATIVE (RVC/PDC preempt)
    OP_AUDIO_FOCUS        = 0x0031, // Car -> Phone: 0=GRANT_MEDIA, 1=LOSS_TRANSIENT (PDC/Call)
    OP_INPUT_KEY_EVENT    = 0x0040, // Car -> Phone: fallback control-plane iDrive key/rotary event
    OP_DISCONNECT         = 0x00FF,
};

// TLV tags used inside UCar payloads
enum UCarTlvTag : uint8_t {
    TLV_PUBKEY        = 0x01, // 65 bytes uncompressed P-256 point
    TLV_SALT          = 0x02, // 16 bytes random salt
    TLV_AUTH_MAC      = 0x03, // 32 bytes HMAC-SHA256
    TLV_STATUS_CODE   = 0x04, // uint8 (0 = OK, non-zero = error)
    TLV_DEVICE_NAME   = 0x05, // UTF-8 string
    TLV_WIDTH         = 0x10, // uint32 BE
    TLV_HEIGHT        = 0x11, // uint32 BE
    TLV_FPS           = 0x12, // uint32 BE
    TLV_DPI           = 0x13, // uint32 BE
    TLV_INPUT_CAPS    = 0x14, // uint16 BE (bit0=touch, bit1=rotary, bit2=steering_wheel)
    TLV_RTSP_PORT     = 0x15, // uint16 BE
    TLV_AUDIO_MODE    = 0x16, // uint8 (0=BT_A2DP, 1=PCM_STREAM)
    TLV_FOCUS_STATE   = 0x20, // uint8
    TLV_KEY_CODE      = 0x30, // int32 BE
    TLV_KEY_ACTION    = 0x31, // int32 BE (delta or down/up)
};

struct UCarFrame {
    uint8_t              version;
    uint8_t              flags;
    uint16_t             opcode;
    uint16_t             seq;
    std::vector<uint8_t> payload;
};

// Minimal TLV helpers (zero protobuf runtime overhead on QNX 6.5.0)
class TlvWriter {
public:
    void put_u8(uint8_t tag, uint8_t val);
    void put_u16(uint8_t tag, uint16_t val);
    void put_u32(uint8_t tag, uint32_t val);
    void put_i32(uint8_t tag, int32_t val);
    void put_bytes(uint8_t tag, const uint8_t* data, size_t len);
    void put_string(uint8_t tag, const std::string& str);

    const std::vector<uint8_t>& bytes() const { return buf_; }

private:
    std::vector<uint8_t> buf_;
};

class TlvReader {
public:
    TlvReader(const uint8_t* data, size_t len) : data_(data), len_(len) {}

    bool find_bytes(uint8_t tag, const uint8_t** out_ptr, size_t* out_len) const;
    bool find_u8(uint8_t tag, uint8_t* out_val) const;
    bool find_u16(uint8_t tag, uint16_t* out_val) const;
    bool find_u32(uint8_t tag, uint32_t* out_val) const;
    bool find_string(uint8_t tag, std::string* out_str) const;

private:
    const uint8_t* data_;
    size_t         len_;
};

// Wire encode / TCP stream reassembly decoder
std::vector<uint8_t> encode_ucar_frame(const UCarFrame& frame);

class UCarStreamDecoder {
public:
    void feed(const uint8_t* data, size_t len);
    bool pop_frame(UCarFrame* out_frame);
    void clear() { buf_.clear(); }

private:
    std::vector<uint8_t> buf_;
};

enum UCarAuthState {
    UCAR_STATE_IDLE = 0,
    UCAR_STATE_WAIT_AUTH_REQUEST,
    UCAR_STATE_WAIT_AUTH_CONFIRM,
    UCAR_STATE_AUTHENTICATED,
    UCAR_STATE_ACTIVE,
};

struct UCarCallbacks {
    std::function<bool(const uint8_t*, size_t)> send_raw;
    std::function<void(SessionState, const std::string&)> on_state_changed;
    std::function<void(const std::string&)> on_pairing_pin;
    std::function<void()> on_wfd_should_start;
};

/**
 * ICCOA CarLink Sink-side Control & Auth Session State Machine.
 */
class UCarSession {
public:
    UCarSession(const DaemonConfig& cfg, const UCarCallbacks& cbs);

    void on_connected();
    void on_disconnected();
    void on_bytes_received(const uint8_t* data, size_t len);

    // Periodic tick (call every ~1s from main select loop for heartbeat keepalive)
    void on_timer_tick(uint64_t now_sec);

    // Proactive commands from BMW ID6 HMI (RVC preemption, iDrive knob/buttons)
    bool send_video_focus(bool projection_active);
    bool send_audio_focus(bool grant_media);
    bool send_idrive_input(int32_t key_code, int32_t action_or_delta);

    UCarAuthState auth_state() const { return state_; }
    const std::string& peer_device_name() const { return peer_name_; }

private:
    void handle_frame(const UCarFrame& frame);
    void handle_auth_request(const UCarFrame& frame);
    void handle_auth_confirm(const UCarFrame& frame);
    void handle_car_info_req(const UCarFrame& frame);
    bool send_frame(uint16_t opcode, const std::vector<uint8_t>& payload, bool encrypt);

    DaemonConfig          cfg_;
    UCarCallbacks         cbs_;
    UCarAuthState         state_;
    UCarStreamDecoder     decoder_;
    crypto::CryptoSession crypto_;
    crypto::KeyPairP256   local_kp_;
    uint8_t               salt_[16];
    uint16_t              tx_seq_;
    uint64_t              last_rx_sec_;
    uint64_t              last_hb_tx_sec_;
    std::string           peer_name_;
};

} // namespace protocol
} // namespace carlink
