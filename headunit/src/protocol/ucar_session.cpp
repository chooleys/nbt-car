#include "ucar_protocol.hpp"

#include <cstdio>
#include <cstring>

namespace carlink {
namespace protocol {

namespace {

inline uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline void write_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[1] = static_cast<uint8_t>(v & 0xFFU);
}

} // namespace

// ============================================================================
// TLV Writer / Reader
// ============================================================================
void TlvWriter::put_bytes(uint8_t tag, const uint8_t* data, size_t len) {
    buf_.push_back(tag);
    buf_.push_back(static_cast<uint8_t>((len >> 8) & 0xFFU));
    buf_.push_back(static_cast<uint8_t>(len & 0xFFU));
    if (data && len > 0) {
        buf_.insert(buf_.end(), data, data + len);
    }
}

void TlvWriter::put_u8(uint8_t tag, uint8_t val) {
    put_bytes(tag, &val, 1);
}

void TlvWriter::put_u16(uint8_t tag, uint16_t val) {
    uint8_t b[2] = { static_cast<uint8_t>((val >> 8) & 0xFFU), static_cast<uint8_t>(val & 0xFFU) };
    put_bytes(tag, b, 2);
}

void TlvWriter::put_u32(uint8_t tag, uint32_t val) {
    uint8_t b[4] = {
        static_cast<uint8_t>((val >> 24) & 0xFFU),
        static_cast<uint8_t>((val >> 16) & 0xFFU),
        static_cast<uint8_t>((val >> 8) & 0xFFU),
        static_cast<uint8_t>(val & 0xFFU)
    };
    put_bytes(tag, b, 4);
}

void TlvWriter::put_i32(uint8_t tag, int32_t val) {
    put_u32(tag, static_cast<uint32_t>(val));
}

void TlvWriter::put_string(uint8_t tag, const std::string& str) {
    put_bytes(tag, reinterpret_cast<const uint8_t*>(str.data()), str.size());
}

bool TlvReader::find_bytes(uint8_t tag, const uint8_t** out_ptr, size_t* out_len) const {
    size_t pos = 0;
    while (pos + 3 <= len_) {
        uint8_t t = data_[pos];
        uint16_t l = read_be16(data_ + pos + 1);
        pos += 3;
        if (pos + l > len_) return false;
        if (t == tag) {
            *out_ptr = data_ + pos;
            *out_len = l;
            return true;
        }
        pos += l;
    }
    return false;
}

bool TlvReader::find_u8(uint8_t tag, uint8_t* out_val) const {
    const uint8_t* p = nullptr;
    size_t l = 0;
    if (!find_bytes(tag, &p, &l) || l != 1) return false;
    *out_val = p[0];
    return true;
}

bool TlvReader::find_u16(uint8_t tag, uint16_t* out_val) const {
    const uint8_t* p = nullptr;
    size_t l = 0;
    if (!find_bytes(tag, &p, &l) || l != 2) return false;
    *out_val = read_be16(p);
    return true;
}

bool TlvReader::find_u32(uint8_t tag, uint32_t* out_val) const {
    const uint8_t* p = nullptr;
    size_t l = 0;
    if (!find_bytes(tag, &p, &l) || l != 4) return false;
    *out_val = read_be32(p);
    return true;
}

bool TlvReader::find_string(uint8_t tag, std::string* out_str) const {
    const uint8_t* p = nullptr;
    size_t l = 0;
    if (!find_bytes(tag, &p, &l)) return false;
    out_str->assign(reinterpret_cast<const char*>(p), l);
    return true;
}

// ============================================================================
// Wire Framing
// ============================================================================
std::vector<uint8_t> encode_ucar_frame(const UCarFrame& frame) {
    std::vector<uint8_t> out(kUCarHeaderSize + frame.payload.size());
    out[0] = kUCarMagic0;
    out[1] = kUCarMagic1;
    out[2] = frame.version;
    out[3] = frame.flags;
    write_be16(out.data() + 4, frame.opcode);
    write_be16(out.data() + 6, frame.seq);
    write_be16(out.data() + 8, static_cast<uint16_t>(frame.payload.size()));
    uint16_t crc = crypto::crc16_ccitt(out.data(), 10);
    write_be16(out.data() + 10, crc);
    if (!frame.payload.empty()) {
        std::memcpy(out.data() + kUCarHeaderSize, frame.payload.data(), frame.payload.size());
    }
    return out;
}

void UCarStreamDecoder::feed(const uint8_t* data, size_t len) {
    if (data && len > 0) {
        buf_.insert(buf_.end(), data, data + len);
    }
}

bool UCarStreamDecoder::pop_frame(UCarFrame* out_frame) {
    while (buf_.size() >= kUCarHeaderSize) {
        // Resynchronize to 'U' 'C' magic
        if (buf_[0] != kUCarMagic0 || buf_[1] != kUCarMagic1) {
            buf_.erase(buf_.begin());
            continue;
        }

        uint16_t expected_crc = read_be16(buf_.data() + 10);
        uint16_t actual_crc   = crypto::crc16_ccitt(buf_.data(), 10);
        if (expected_crc != actual_crc) {
            // Corrupt header -> shift by 1 byte and resync
            buf_.erase(buf_.begin());
            continue;
        }

        uint16_t payload_len = read_be16(buf_.data() + 8);
        if (payload_len > kUCarMaxPayload) {
            buf_.erase(buf_.begin());
            continue;
        }

        if (buf_.size() < kUCarHeaderSize + payload_len) {
            return false; // Wait for remaining TCP bytes
        }

        out_frame->version = buf_[2];
        out_frame->flags   = buf_[3];
        out_frame->opcode  = read_be16(buf_.data() + 4);
        out_frame->seq     = read_be16(buf_.data() + 6);
        out_frame->payload.assign(buf_.begin() + kUCarHeaderSize,
                                  buf_.begin() + kUCarHeaderSize + payload_len);

        buf_.erase(buf_.begin(), buf_.begin() + kUCarHeaderSize + payload_len);
        return true;
    }
    return false;
}

// ============================================================================
// UCarSession State Machine
// ============================================================================
UCarSession::UCarSession(const DaemonConfig& cfg, const UCarCallbacks& cbs)
    : cfg_(cfg),
      cbs_(cbs),
      state_(UCAR_STATE_IDLE),
      tx_seq_(1),
      last_rx_sec_(0),
      last_hb_tx_sec_(0) {
    std::memset(salt_, 0, sizeof(salt_));
}

void UCarSession::on_connected() {
    decoder_.clear();
    crypto_.reset();
    peer_name_.clear();
    tx_seq_ = 1;
    state_ = UCAR_STATE_WAIT_AUTH_REQUEST;
    std::printf("[UCAR] Control TCP connected -> WAIT_AUTH_REQUEST\n");
    if (cbs_.on_state_changed) {
        cbs_.on_state_changed(STATE_WIFI_HANDOVER, "");
    }
}

void UCarSession::on_disconnected() {
    decoder_.clear();
    crypto_.reset();
    state_ = UCAR_STATE_IDLE;
    std::printf("[UCAR] Control TCP disconnected -> IDLE\n");
    if (cbs_.on_state_changed) {
        cbs_.on_state_changed(STATE_IDLE, "");
    }
}

void UCarSession::on_bytes_received(const uint8_t* data, size_t len) {
    decoder_.feed(data, len);
    UCarFrame frame;
    while (decoder_.pop_frame(&frame)) {
        handle_frame(frame);
    }
}

void UCarSession::on_timer_tick(uint64_t now_sec) {
    if (state_ != UCAR_STATE_ACTIVE) return;

    if (last_rx_sec_ == 0) last_rx_sec_ = now_sec;
    if (now_sec - last_hb_tx_sec_ >= 3) {
        last_hb_tx_sec_ = now_sec;
        TlvWriter tlv;
        tlv.put_u32(0x40, static_cast<uint32_t>(now_sec & 0xFFFFFFFFU));
        send_frame(OP_HEARTBEAT, tlv.bytes(), true);
    }
}

bool UCarSession::send_frame(uint16_t opcode, const std::vector<uint8_t>& payload, bool encrypt) {
    if (!cbs_.send_raw) return false;

    UCarFrame frame;
    frame.version = kUCarVersion;
    frame.flags   = encrypt ? UCAR_FLAG_ENCRYPTED : UCAR_FLAG_NONE;
    frame.opcode  = opcode;
    frame.seq     = tx_seq_++;

    if (encrypt) {
        if (!crypto_.is_established()) return false;
        // Bind opcode + seq as AAD so encrypted frames cannot be replayed across opcodes
        uint8_t aad[4] = {
            static_cast<uint8_t>((frame.opcode >> 8) & 0xFFU),
            static_cast<uint8_t>(frame.opcode & 0xFFU),
            static_cast<uint8_t>((frame.seq >> 8) & 0xFFU),
            static_cast<uint8_t>(frame.seq & 0xFFU)
        };
        if (!crypto_.encrypt(payload.data(), payload.size(), aad, sizeof(aad), &frame.payload)) {
            return false;
        }
    } else {
        frame.payload = payload;
    }

    std::vector<uint8_t> raw = encode_ucar_frame(frame);
    return cbs_.send_raw(raw.data(), raw.size());
}

void UCarSession::handle_frame(const UCarFrame& raw_frame) {
    UCarFrame frame = raw_frame;

    if (frame.flags & UCAR_FLAG_ENCRYPTED) {
        if (!crypto_.is_established()) {
            std::fprintf(stderr, "[UCAR] Received encrypted frame 0x%04x before key establishment\n",
                         frame.opcode);
            return;
        }
        uint8_t aad[4] = {
            static_cast<uint8_t>((frame.opcode >> 8) & 0xFFU),
            static_cast<uint8_t>(frame.opcode & 0xFFU),
            static_cast<uint8_t>((frame.seq >> 8) & 0xFFU),
            static_cast<uint8_t>(frame.seq & 0xFFU)
        };
        std::vector<uint8_t> plain;
        if (!crypto_.decrypt(frame.payload.data(), frame.payload.size(), aad, sizeof(aad), &plain)) {
            std::fprintf(stderr, "[UCAR] AES-GCM auth tag verification FAILED for op=0x%04x!\n",
                         frame.opcode);
            return;
        }
        frame.payload.swap(plain);
    }

    switch (frame.opcode) {
        case OP_AUTH_REQUEST:
            handle_auth_request(frame);
            break;
        case OP_AUTH_CONFIRM:
            handle_auth_confirm(frame);
            break;
        case OP_CAR_INFO_REQ:
            handle_car_info_req(frame);
            break;
        case OP_HEARTBEAT:
            send_frame(OP_HEARTBEAT_ACK, frame.payload, crypto_.is_established());
            break;
        case OP_HEARTBEAT_ACK:
            break;
        case OP_DISCONNECT:
            std::printf("[UCAR] Peer requested clean disconnect\n");
            on_disconnected();
            break;
        default:
            std::printf("[UCAR] Unhandled opcode 0x%04x (len=%u)\n",
                        frame.opcode, static_cast<unsigned>(frame.payload.size()));
            break;
    }
}

void UCarSession::handle_auth_request(const UCarFrame& frame) {
    TlvReader r(frame.payload.data(), frame.payload.size());
    const uint8_t* peer_pub = nullptr;
    size_t peer_pub_len = 0;

    if (!r.find_bytes(TLV_PUBKEY, &peer_pub, &peer_pub_len) ||
        peer_pub_len != crypto::kP256PubKeySize) {
        std::fprintf(stderr, "[UCAR] OP_AUTH_REQUEST missing valid 65B P-256 pubkey\n");
        return;
    }
    r.find_string(TLV_DEVICE_NAME, &peer_name_);
    if (peer_name_.empty()) peer_name_ = "OPPO-CarPlus";

    if (!crypto_.generate_ephemeral_keypair(&local_kp_) ||
        !crypto::random_bytes(salt_, sizeof(salt_))) {
        std::fprintf(stderr, "[UCAR] Failed to generate ephemeral keypair or salt\n");
        return;
    }

    std::string pin;
    if (!crypto_.establish_session_keys(local_kp_, peer_pub, peer_pub_len,
                                        salt_, sizeof(salt_), &pin)) {
        std::fprintf(stderr, "[UCAR] ECDH/HKDF session key derivation failed\n");
        return;
    }

    std::printf("[UCAR] Peer '%s' authenticated ECDH -> 6-digit PIN=%s\n",
                peer_name_.c_str(), pin.c_str());

    // Push 6-digit PIN to ID6 HMI so driver sees matching code
    if (cbs_.on_pairing_pin) cbs_.on_pairing_pin(pin);
    if (cbs_.on_state_changed) cbs_.on_state_changed(STATE_PAIRING_PIN, pin);

    // Reply OP_AUTH_CHALLENGE (plaintext: car ephemeral pubkey + salt + device name)
    TlvWriter rsp;
    rsp.put_bytes(TLV_PUBKEY, local_kp_.pub, crypto::kP256PubKeySize);
    rsp.put_bytes(TLV_SALT, salt_, sizeof(salt_));
    rsp.put_string(TLV_DEVICE_NAME, cfg_.device_name);

    send_frame(OP_AUTH_CHALLENGE, rsp.bytes(), false);
    state_ = UCAR_STATE_WAIT_AUTH_CONFIRM;
}

void UCarSession::handle_auth_confirm(const UCarFrame& frame) {
    if (state_ != UCAR_STATE_WAIT_AUTH_CONFIRM) return;
    if (!(frame.flags & UCAR_FLAG_ENCRYPTED)) {
        std::fprintf(stderr, "[UCAR] Rejecting unencrypted OP_AUTH_CONFIRM\n");
        return;
    }

    TlvReader r(frame.payload.data(), frame.payload.size());
    const uint8_t* peer_mac = nullptr;
    size_t mac_len = 0;
    if (!r.find_bytes(TLV_AUTH_MAC, &peer_mac, &mac_len) || mac_len != crypto::kSha256Size) {
        std::fprintf(stderr, "[UCAR] OP_AUTH_CONFIRM missing 32B HMAC\n");
        return;
    }

    uint8_t expected_mac[crypto::kSha256Size];
    crypto_.compute_auth_confirm(salt_, sizeof(salt_), expected_mac);

    uint8_t diff = 0;
    for (size_t i = 0; i < crypto::kSha256Size; ++i) {
        diff |= static_cast<uint8_t>(expected_mac[i] ^ peer_mac[i]);
    }

    TlvWriter rsp;
    if (diff != 0) {
        std::fprintf(stderr, "[UCAR] OP_AUTH_CONFIRM HMAC mismatch!\n");
        rsp.put_u8(TLV_STATUS_CODE, 0x01);
        send_frame(OP_AUTH_RESULT, rsp.bytes(), true);
        return;
    }

    std::printf("[UCAR] AuthConfirm verified! Session encrypted & authenticated.\n");
    rsp.put_u8(TLV_STATUS_CODE, 0x00);
    rsp.put_bytes(TLV_AUTH_MAC, expected_mac, sizeof(expected_mac));
    send_frame(OP_AUTH_RESULT, rsp.bytes(), true);
    state_ = UCAR_STATE_AUTHENTICATED;
}

void UCarSession::handle_car_info_req(const UCarFrame& frame) {
    (void)frame;
    if (state_ != UCAR_STATE_AUTHENTICATED && state_ != UCAR_STATE_ACTIVE) return;

    // Default to BMW F30 8.8" ID6 widescreen if width/height not explicitly overridden
    uint32_t w = cfg_.width  > 0 ? cfg_.width  : 1280;
    uint32_t h = cfg_.height > 0 ? cfg_.height : 480;
    uint32_t fps = cfg_.fps  > 0 ? cfg_.fps    : 30;
    uint32_t dpi = cfg_.dpi  > 0 ? cfg_.dpi    : 160;

    // Input capabilities: bit1=iDrive rotary knob + bit2=MFL steering wheel (bit0 touch=0 for F30)
    uint16_t input_caps = 0x0002 | 0x0004;

    TlvWriter rsp;
    rsp.put_string(TLV_DEVICE_NAME, cfg_.device_name);
    rsp.put_u32(TLV_WIDTH, w);
    rsp.put_u32(TLV_HEIGHT, h);
    rsp.put_u32(TLV_FPS, fps);
    rsp.put_u32(TLV_DPI, dpi);
    rsp.put_u16(TLV_INPUT_CAPS, input_caps);
    rsp.put_u16(TLV_RTSP_PORT, cfg_.rtsp_port);
    rsp.put_u8(TLV_AUDIO_MODE, static_cast<uint8_t>(cfg_.audio_backend));

    send_frame(OP_CAR_INFO_RSP, rsp.bytes(), true);

    // Notify phone that WFD RTSP server on :7236 is ready to accept M1 OPTIONS
    TlvWriter ready;
    ready.put_u16(TLV_RTSP_PORT, cfg_.rtsp_port);
    send_frame(OP_WFD_READY_NOTIFY, ready.bytes(), true);

    state_ = UCAR_STATE_ACTIVE;
    std::printf("[UCAR] Sent CarInfo (%ux%u@%ufps, dpi=%u, rtsp=:%u) -> ACTIVE\n",
                w, h, fps, dpi, cfg_.rtsp_port);

    if (cbs_.on_wfd_should_start) cbs_.on_wfd_should_start();
}

bool UCarSession::send_video_focus(bool projection_active) {
    if (state_ != UCAR_STATE_ACTIVE) return false;
    TlvWriter tlv;
    // 0 = PROJECTION foreground, 1 = NATIVE (BMW RVC/PDC preempt)
    tlv.put_u8(TLV_FOCUS_STATE, projection_active ? 0x00 : 0x01);
    return send_frame(OP_VIDEO_FOCUS, tlv.bytes(), true);
}

bool UCarSession::send_audio_focus(bool grant_media) {
    if (state_ != UCAR_STATE_ACTIVE) return false;
    TlvWriter tlv;
    tlv.put_u8(TLV_FOCUS_STATE, grant_media ? 0x00 : 0x01);
    return send_frame(OP_AUDIO_FOCUS, tlv.bytes(), true);
}

bool UCarSession::send_idrive_input(int32_t key_code, int32_t action_or_delta) {
    if (state_ != UCAR_STATE_ACTIVE) return false;
    TlvWriter tlv;
    tlv.put_i32(TLV_KEY_CODE, key_code);
    tlv.put_i32(TLV_KEY_ACTION, action_or_delta);
    return send_frame(OP_INPUT_KEY_EVENT, tlv.bytes(), true);
}

} // namespace protocol
} // namespace carlink
