#include "iccoa_ucar_v2.hpp"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>

namespace carlink {
namespace protocol {

namespace {

inline uint32_t read_u32_be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline uint16_t read_u16_be(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline void write_u32_be(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[3] = static_cast<uint8_t>(v & 0xFFU);
}

inline void write_u16_be(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[1] = static_cast<uint8_t>(v & 0xFFU);
}

void pb_encode_varint(std::vector<uint8_t>* out, uint64_t value) {
    while (value > 0x7FULL) {
        out->push_back(static_cast<uint8_t>((value & 0x7FULL) | 0x80ULL));
        value >>= 7;
    }
    out->push_back(static_cast<uint8_t>(value));
}

void pb_field_varint(std::vector<uint8_t>* out, uint32_t field_num, uint64_t value) {
    if (value == 0) return;
    pb_encode_varint(out, static_cast<uint64_t>(field_num) << 3);
    pb_encode_varint(out, value);
}

void pb_field_bytes(std::vector<uint8_t>* out, uint32_t field_num, const uint8_t* data, size_t len) {
    if (!data || len == 0) return;
    pb_encode_varint(out, (static_cast<uint64_t>(field_num) << 3) | 2ULL);
    pb_encode_varint(out, len);
    out->insert(out->end(), data, data + len);
}

bool pb_read_varint(const uint8_t* data, size_t len, size_t* off, uint64_t* out_val) {
    uint64_t val = 0;
    int shift = 0;
    while (*off < len && shift < 70) {
        uint8_t b = data[(*off)++];
        val |= static_cast<uint64_t>(b & 0x7FU) << shift;
        if ((b & 0x80U) == 0) {
            *out_val = val;
            return true;
        }
        shift += 7;
    }
    return false;
}

struct PbFieldMap {
    std::map<uint32_t, uint64_t>             ints;
    std::map<uint32_t, std::vector<uint8_t>> bytes;
};

bool pb_parse(const uint8_t* data, size_t len, PbFieldMap* out) {
    size_t off = 0;
    while (off < len) {
        uint64_t tag = 0;
        if (!pb_read_varint(data, len, &off, &tag)) return false;
        uint32_t field_num = static_cast<uint32_t>(tag >> 3);
        uint32_t wire_type = static_cast<uint32_t>(tag & 0x07ULL);
        if (field_num == 0) return false;
        if (wire_type == 0) {
            uint64_t v = 0;
            if (!pb_read_varint(data, len, &off, &v)) return false;
            out->ints[field_num] = v;
        } else if (wire_type == 1) {
            if (off + 8 > len) return false;
            out->bytes[field_num].assign(data + off, data + off + 8);
            off += 8;
        } else if (wire_type == 2) {
            uint64_t blen = 0;
            if (!pb_read_varint(data, len, &off, &blen)) return false;
            if (off + blen > len) return false;
            out->bytes[field_num].assign(data + off, data + off + static_cast<size_t>(blen));
            off += static_cast<size_t>(blen);
        } else if (wire_type == 5) {
            if (off + 4 > len) return false;
            out->bytes[field_num].assign(data + off, data + off + 4);
            off += 4;
        } else {
            return false;
        }
    }
    return true;
}

bool const_time_eq(const uint8_t* a, const uint8_t* b, size_t n) {
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

} // namespace

IccoaUCarV2Session::IccoaUCarV2Session(const DaemonConfig& cfg, const IccoaV2Callbacks& cbs)
    : cfg_(cfg),
      cbs_(cbs),
      pin_code_("123456"),
      car_auth_loaded_(false),
      has_session_key_(false),
      confirmed_(false),
      tx_seq_(1) {
    std::memset(&car_auth_kp_, 0, sizeof(car_auth_kp_));
    std::memset(session_key_, 0, sizeof(session_key_));
    // Deterministic 6-byte car_id for BMW NBT EVO
    car_id_[0] = 0x42; car_id_[1] = 0x4D; car_id_[2] = 0x57; // "BMW"
    car_id_[3] = 0x49; car_id_[4] = 0x44; car_id_[5] = 0x36; // "ID6"
}

bool IccoaUCarV2Session::ensure_car_auth_key() {
    if (car_auth_loaded_) return true;
    static const char* kKeyFile = "/var/opt/carlink/car_auth_p256.bin";
    FILE* fp = std::fopen(kKeyFile, "rb");
    if (fp) {
        size_t n = std::fread(&car_auth_kp_, 1, sizeof(car_auth_kp_), fp);
        std::fclose(fp);
        if (n == sizeof(car_auth_kp_) && car_auth_kp_.pub[0] == 0x04) {
            car_auth_loaded_ = true;
            return true;
        }
    }
    crypto::CryptoSession tmp;
    if (!tmp.generate_ephemeral_keypair(&car_auth_kp_)) {
        return false;
    }
    fp = std::fopen(kKeyFile, "wb");
    if (fp) {
        std::fwrite(&car_auth_kp_, 1, sizeof(car_auth_kp_), fp);
        std::fclose(fp);
    }
    car_auth_loaded_ = true;
    return true;
}

bool IccoaUCarV2Session::parse_header(const uint8_t* data, size_t len, IccoaUCarHeader* out_hdr) {
    if (!data || !out_hdr || len < kIccoaHeaderSize) return false;
    uint32_t msg_len = read_u32_be(data);
    if (msg_len < kIccoaHeaderSize || msg_len > 8U * 1024U * 1024U) return false;
    uint16_t expected_crc = read_u16_be(data + 18);
    uint16_t actual_crc   = crypto::crc16_modbus(data, 18);
    if (expected_crc != actual_crc) return false;

    uint8_t flags = data[12];
    out_hdr->length       = msg_len;
    out_hdr->sequence_id  = read_u32_be(data + 4);
    out_hdr->timestamp    = read_u32_be(data + 8);
    out_hdr->source       = flags & 0x01U;
    out_hdr->data_format  = (flags & 0x06U) >> 1;
    out_hdr->message_type = (flags & 0x18U) >> 3;
    out_hdr->category     = data[13];
    out_hdr->method       = read_u16_be(data + 14);
    out_hdr->reserved     = read_u16_be(data + 16);
    return true;
}

std::vector<uint8_t> IccoaUCarV2Session::build_message(uint32_t sequence_id,
                                                       uint8_t data_format,
                                                       uint8_t message_type,
                                                       uint8_t category,
                                                       uint16_t method,
                                                       uint16_t reserved,
                                                       const std::vector<uint8_t>& body) {
    std::vector<uint8_t> out(kIccoaHeaderSize + body.size(), 0);
    write_u32_be(out.data(), static_cast<uint32_t>(out.size()));
    write_u32_be(out.data() + 4, sequence_id);
    write_u32_be(out.data() + 8, static_cast<uint32_t>(std::time(nullptr)));
    out[12] = static_cast<uint8_t>((kIccoaSourceCar & 0x01U) |
                                   ((data_format & 0x03U) << 1) |
                                   ((message_type & 0x03U) << 3));
    out[13] = category;
    write_u16_be(out.data() + 14, method);
    write_u16_be(out.data() + 16, reserved);
    uint16_t crc = crypto::crc16_modbus(out.data(), 18);
    write_u16_be(out.data() + 18, crc);
    if (!body.empty()) {
        std::memcpy(out.data() + kIccoaHeaderSize, body.data(), body.size());
    }
    return out;
}

void IccoaUCarV2Session::on_connected() {
    rx_buf_.clear();
    has_session_key_ = false;
    confirmed_ = false;
    connection_info_.clear();
    std::memset(session_key_, 0, sizeof(session_key_));
    ensure_car_auth_key();
    std::printf("[ICCOA-V2] OPPO Car+ peer connected on :%u (PIN=%s)\n",
                static_cast<unsigned>(kIccoaAuthPort), pin_code_.c_str());
}

void IccoaUCarV2Session::on_disconnected() {
    rx_buf_.clear();
    has_session_key_ = false;
    confirmed_ = false;
    std::printf("[ICCOA-V2] Peer disconnected\n");
    if (cbs_.on_disconnected) cbs_.on_disconnected();
}

void IccoaUCarV2Session::on_bytes_received(const uint8_t* data, size_t len) {
    if (!data || len == 0) return;
    rx_buf_.insert(rx_buf_.end(), data, data + len);

    while (rx_buf_.size() >= kIccoaHeaderSize) {
        uint32_t msg_len = read_u32_be(rx_buf_.data());
        if (msg_len < kIccoaHeaderSize || msg_len > 8U * 1024U * 1024U) {
            std::fprintf(stderr, "[ICCOA-V2] Invalid message length %u, resetting rx buffer\n", msg_len);
            rx_buf_.clear();
            return;
        }
        if (rx_buf_.size() < msg_len) return;

        IccoaUCarHeader hdr;
        if (!parse_header(rx_buf_.data(), msg_len, &hdr)) {
            std::fprintf(stderr, "[ICCOA-V2] Header CRC-16/MODBUS mismatch, dropping frame\n");
            rx_buf_.erase(rx_buf_.begin(), rx_buf_.begin() + msg_len);
            continue;
        }

        handle_message(hdr, rx_buf_.data() + kIccoaHeaderSize, msg_len - kIccoaHeaderSize);
        rx_buf_.erase(rx_buf_.begin(), rx_buf_.begin() + msg_len);
    }
}

void IccoaUCarV2Session::send_auth_result_error(uint32_t sequence_id, uint32_t result_code) {
    std::vector<uint8_t> body;
    pb_field_varint(&body, 1, 1);
    pb_field_varint(&body, 7, result_code);
    std::vector<uint8_t> wire = build_message(
        sequence_id, kIccoaFormatPb3, kIccoaMsgRes,
        kIccoaCategoryAuth, kIccoaMethodAuthResponse, 0, body);
    if (cbs_.send_raw) cbs_.send_raw(wire.data(), wire.size());
}

void IccoaUCarV2Session::handle_auth_request(const IccoaUCarHeader& hdr,
                                             const uint8_t* body, size_t body_len) {
    PbFieldMap fields;
    if (!pb_parse(body, body_len, &fields)) {
        std::fprintf(stderr, "[ICCOA-V2] AUTH_REQUEST protobuf parse failed\n");
        send_auth_result_error(hdr.sequence_id, 3);
        return;
    }

    const std::vector<uint8_t>& phone_auth_pub  = fields.bytes[2];
    const std::vector<uint8_t>& phone_auth_hmac = fields.bytes[3];
    const std::vector<uint8_t>& phone_agree_pub = fields.bytes[4];
    const std::vector<uint8_t>& phone_agree_sig = fields.bytes[5];
    const std::vector<uint8_t>& client_nonce    = fields.bytes[6];
    const std::vector<uint8_t>& device_id       = fields.bytes[7];
    const std::vector<uint8_t>& model_bytes     = fields.bytes[8];
    std::string model(reinterpret_cast<const char*>(model_bytes.data()), model_bytes.size());

    if (client_nonce.size() != 32 || device_id.empty() || phone_agree_pub.size() != 64) {
        std::fprintf(stderr, "[ICCOA-V2] AUTH_REQUEST missing required fields (nonce=%zu, agree=%zu)\n",
                     client_nonce.size(), phone_agree_pub.size());
        send_auth_result_error(hdr.sequence_id, 3);
        return;
    }

    if (phone_auth_pub.size() != 64 || phone_auth_hmac.size() != 32) {
        // Ask phone to fall back from fast-auth to full initial pairing
        std::printf("[ICCOA-V2] Phone %s requested fast-auth -> asking for initial PIN pairing\n",
                    model.empty() ? "OPPO" : model.c_str());
        send_auth_result_error(hdr.sequence_id, 1);
        return;
    }

    // 1. Verify PIN HMAC: HMAC-SHA256(SHA256(client_nonce || pin), phone_auth_pub)
    uint8_t expected_mac[crypto::kSha256Size];
    crypto::pin_hmac_sha256(reinterpret_cast<const uint8_t*>(pin_code_.data()), pin_code_.size(),
                            client_nonce.data(), client_nonce.size(),
                            phone_auth_pub.data(), phone_auth_pub.size(),
                            expected_mac);
    if (!const_time_eq(expected_mac, phone_auth_hmac.data(), crypto::kSha256Size)) {
        std::fprintf(stderr, "[ICCOA-V2] PIN HMAC verification failed for %s\n", model.c_str());
        send_auth_result_error(hdr.sequence_id, 3);
        return;
    }

    // 2. Verify ECDSA-SHA256 signature over (phone_agree_pub || client_nonce)
    std::vector<uint8_t> verify_msg;
    verify_msg.reserve(phone_agree_pub.size() + client_nonce.size());
    verify_msg.insert(verify_msg.end(), phone_agree_pub.begin(), phone_agree_pub.end());
    verify_msg.insert(verify_msg.end(), client_nonce.begin(), client_nonce.end());
    if (!crypto::ecdsa_verify_raw64(phone_auth_pub.data(), verify_msg.data(), verify_msg.size(),
                                    phone_agree_sig.data(), phone_agree_sig.size())) {
        std::fprintf(stderr, "[ICCOA-V2] Phone ECDSA signature verification failed\n");
        send_auth_result_error(hdr.sequence_id, 3);
        return;
    }

    // 3. Generate ephemeral car P-256 ECDH keypair + 32-byte car_nonce
    if (!ensure_car_auth_key()) {
        send_auth_result_error(hdr.sequence_id, 3);
        return;
    }
    crypto::KeyPairP256 car_agree_kp;
    crypto::CryptoSession tmp_cs;
    uint8_t car_nonce[32];
    if (!tmp_cs.generate_ephemeral_keypair(&car_agree_kp) || !crypto::random_bytes(car_nonce, sizeof(car_nonce))) {
        send_auth_result_error(hdr.sequence_id, 3);
        return;
    }

    // 4. Derive 16-byte AES-GCM session key via ECDH P-256 + HKDF-SHA256("session_key")
    if (!crypto::derive_ucar_session_key(car_agree_kp.priv, phone_agree_pub.data(),
                                         client_nonce.data(), client_nonce.size(),
                                         car_nonce, sizeof(car_nonce),
                                         session_key_)) {
        std::fprintf(stderr, "[ICCOA-V2] ECDH session key derivation failed\n");
        send_auth_result_error(hdr.sequence_id, 3);
        return;
    }
    has_session_key_ = true;

    // 5. Compute response PIN HMAC & ECDSA signature
    const uint8_t* car_auth_raw64  = car_auth_kp_.pub + 1;  // skip 0x04
    const uint8_t* car_agree_raw64 = car_agree_kp.pub + 1;  // skip 0x04

    std::vector<uint8_t> nonce_pair;
    nonce_pair.reserve(64);
    nonce_pair.insert(nonce_pair.end(), car_nonce, car_nonce + 32);
    nonce_pair.insert(nonce_pair.end(), client_nonce.begin(), client_nonce.end());

    std::vector<uint8_t> auth_pair;
    auth_pair.reserve(128);
    auth_pair.insert(auth_pair.end(), car_auth_raw64, car_auth_raw64 + 64);
    auth_pair.insert(auth_pair.end(), phone_auth_pub.begin(), phone_auth_pub.end());

    uint8_t rsp_hmac[crypto::kSha256Size];
    crypto::pin_hmac_sha256(reinterpret_cast<const uint8_t*>(pin_code_.data()), pin_code_.size(),
                            nonce_pair.data(), nonce_pair.size(),
                            auth_pair.data(), auth_pair.size(),
                            rsp_hmac);

    std::vector<uint8_t> sign_msg;
    sign_msg.reserve(192);
    sign_msg.insert(sign_msg.end(), car_agree_raw64, car_agree_raw64 + 64);
    sign_msg.insert(sign_msg.end(), phone_agree_pub.begin(), phone_agree_pub.end());
    sign_msg.insert(sign_msg.end(), car_nonce, car_nonce + 32);
    sign_msg.insert(sign_msg.end(), client_nonce.begin(), client_nonce.end());

    std::vector<uint8_t> agree_sig;
    if (!crypto::ecdsa_sign_raw64(car_auth_kp_.priv, sign_msg.data(), sign_msg.size(), &agree_sig)) {
        std::fprintf(stderr, "[ICCOA-V2] Car ECDSA signing failed\n");
        send_auth_result_error(hdr.sequence_id, 3);
        return;
    }

    std::vector<uint8_t> rsp_body;
    pb_field_varint(&rsp_body, 1, 1);
    pb_field_bytes(&rsp_body, 2, car_auth_raw64, 64);
    pb_field_bytes(&rsp_body, 3, rsp_hmac, sizeof(rsp_hmac));
    pb_field_bytes(&rsp_body, 4, car_agree_raw64, 64);
    pb_field_bytes(&rsp_body, 5, agree_sig.data(), agree_sig.size());
    pb_field_bytes(&rsp_body, 6, car_nonce, sizeof(car_nonce));

    std::vector<uint8_t> wire = build_message(
        hdr.sequence_id, kIccoaFormatPb3, kIccoaMsgRes,
        kIccoaCategoryAuth, kIccoaMethodAuthResponse, hdr.reserved, rsp_body);
    if (cbs_.send_raw) cbs_.send_raw(wire.data(), wire.size());

    std::printf("[ICCOA-V2] -> AUTH_RESPONSE sent to %s (P-256 ECDH+ECDSA OK)\n",
                model.empty() ? "OPPO Phone" : model.c_str());
}

void IccoaUCarV2Session::handle_auth_confirm(const uint8_t* body, size_t body_len) {
    if (!has_session_key_) {
        std::fprintf(stderr, "[ICCOA-V2] Received AUTH_CONFIRM before key agreement\n");
        return;
    }
    PbFieldMap fields;
    if (!pb_parse(body, body_len, &fields) || fields.bytes[1].empty()) {
        std::fprintf(stderr, "[ICCOA-V2] AUTH_CONFIRM missing encrypted field 1\n");
        return;
    }
    std::vector<uint8_t> pt;
    if (!crypto::aes_gcm_decrypt_framed(session_key_, fields.bytes[1].data(), fields.bytes[1].size(), &pt)) {
        std::fprintf(stderr, "[ICCOA-V2] AUTH_CONFIRM AES-128-GCM decrypt failed\n");
        return;
    }
    connection_info_.assign(reinterpret_cast<const char*>(pt.data()), pt.size());
    confirmed_ = true;
    std::printf("[ICCOA-V2] AUTH_CONFIRM verified! connection_info=%s\n", connection_info_.c_str());
    if (cbs_.on_authenticated) cbs_.on_authenticated(connection_info_);
}

void IccoaUCarV2Session::handle_get_config_request(const IccoaUCarHeader& hdr) {
    uint32_t w = cfg_.width > 0 ? cfg_.width : 1280;
    uint32_t h = cfg_.height > 0 ? cfg_.height : 480;
    uint32_t dpi = cfg_.dpi > 0 ? cfg_.dpi : 240;
    uint32_t fps = cfg_.fps > 0 ? cfg_.fps : 30;
    const uint8_t custom_field[2] = {0x00, 0x01};
    static const char* kSdkVer = "v1.2.12-202301290958-5a25c0f";

    std::vector<uint8_t> body;
    pb_field_bytes(&body, 1, car_id_, sizeof(car_id_));
    pb_field_varint(&body, 2, w);
    pb_field_varint(&body, 3, h);
    pb_field_varint(&body, 4, dpi);
    pb_field_varint(&body, 5, w);
    pb_field_varint(&body, 6, h);
    pb_field_varint(&body, 7, fps);
    pb_field_varint(&body, 8, 1);
    pb_field_varint(&body, 11, 149);
    pb_field_varint(&body, 12, 1);
    pb_field_varint(&body, 13, 1);
    pb_field_bytes(&body, 16, custom_field, sizeof(custom_field));
    pb_field_bytes(&body, 17, reinterpret_cast<const uint8_t*>(kSdkVer), std::strlen(kSdkVer));

    if (has_session_key_) {
        std::vector<uint8_t> enc_body;
        if (crypto::aes_gcm_encrypt_framed(session_key_, body.data(), body.size(), &enc_body)) {
            body.swap(enc_body);
        }
    }

    std::vector<uint8_t> wire = build_message(
        hdr.sequence_id, kIccoaFormatPb3, kIccoaMsgRes,
        kIccoaCategoryControl, kIccoaMethodGetConfigRes, hdr.reserved, body);
    if (cbs_.send_raw) cbs_.send_raw(wire.data(), wire.size());
    std::printf("[ICCOA-V2] -> GET_UCAR_CONFIG_RESPONSE (%ux%u@%ufps dpi=%u)\n", w, h, fps, dpi);
}

void IccoaUCarV2Session::send_heartbeat() {
    std::vector<uint8_t> body;
    uint64_t ts_ms = static_cast<uint64_t>(std::time(nullptr)) * 1000ULL;
    pb_field_varint(&body, 1, ts_ms);
    if (has_session_key_) {
        std::vector<uint8_t> enc;
        if (crypto::aes_gcm_encrypt_framed(session_key_, body.data(), body.size(), &enc)) {
            body.swap(enc);
        }
    }
    std::vector<uint8_t> wire = build_message(
        tx_seq_++, kIccoaFormatPb3, kIccoaMsgSend,
        kIccoaCategoryControl, kIccoaMethodHeartbeat, 0, body);
    if (cbs_.send_raw) cbs_.send_raw(wire.data(), wire.size());
}

void IccoaUCarV2Session::handle_message(const IccoaUCarHeader& hdr,
                                        const uint8_t* body, size_t body_len) {
    if (hdr.category == kIccoaCategoryAuth && hdr.data_format == kIccoaFormatPb3) {
        if (hdr.method == kIccoaMethodAuthRequest) {
            handle_auth_request(hdr, body, body_len);
        } else if (hdr.method == kIccoaMethodAuthConfirm) {
            handle_auth_confirm(body, body_len);
        }
        return;
    }

    if (hdr.category == kIccoaCategoryControl) {
        if (hdr.method == kIccoaMethodGetConfigReq && hdr.message_type == kIccoaMsgReq) {
            handle_get_config_request(hdr);
        } else if (hdr.method == kIccoaMethodHeartbeat) {
            send_heartbeat();
        } else if (hdr.method == kIccoaMethodDisconnect) {
            std::printf("[ICCOA-V2] <- SESSION_DISCONNECT\n");
            on_disconnected();
        }
    }
}

} // namespace protocol
} // namespace carlink
