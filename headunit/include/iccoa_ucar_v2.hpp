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
// Verified OPPO ColorOS / ICCOA CarLink UCar Wire Protocol (TCP :57209)
// 20-byte Big-Endian Header + Protobuf 3 Body + CRC-16/MODBUS
//   [0..3]   uint32 BE total length (20 + body_len)
//   [4..7]   uint32 BE sequence_id
//   [8..11]  uint32 BE unix timestamp (seconds)
//   [12]     uint8 flags: bit0=source(0=CAR,1=PHONE), bits1..2=format(1=PB3), bits3..4=type
//   [13]     uint8 category (1=CONTROL, 3=AUTH)
//   [14..15] uint16 BE method
//   [16..17] uint16 BE reserved
//   [18..19] uint16 BE crc16_modbus(header[0..17])
// ============================================================================
static const uint16_t kIccoaAuthPort         = 57209;
static const size_t   kIccoaHeaderSize       = 20;
static const uint8_t  kIccoaSourceCar        = 0;
static const uint8_t  kIccoaFormatPb3        = 1;
static const uint8_t  kIccoaMsgSend          = 0;
static const uint8_t  kIccoaMsgReq           = 1;
static const uint8_t  kIccoaMsgRes           = 2;
static const uint8_t  kIccoaMsgNotify        = 3;

static const uint8_t  kIccoaCategoryControl  = 1;
static const uint8_t  kIccoaCategoryAuth     = 3;

static const uint16_t kIccoaMethodHeartbeat        = 1;
static const uint16_t kIccoaMethodDisconnect       = 7;
static const uint16_t kIccoaMethodGetConfigReq     = 24;
static const uint16_t kIccoaMethodGetConfigRes     = 25;

static const uint16_t kIccoaMethodAuthRequest      = 1;
static const uint16_t kIccoaMethodAuthResponse     = 2;
static const uint16_t kIccoaMethodAuthConfirm      = 3;

struct IccoaUCarHeader {
    uint32_t length;
    uint32_t sequence_id;
    uint32_t timestamp;
    uint8_t  source;
    uint8_t  data_format;
    uint8_t  message_type;
    uint8_t  category;
    uint16_t method;
    uint16_t reserved;
};

struct IccoaV2Callbacks {
    std::function<bool(const uint8_t*, size_t)> send_raw;
    std::function<void(const std::string& connection_info)> on_authenticated;
    std::function<void()> on_disconnected;
};

class IccoaUCarV2Session {
public:
    IccoaUCarV2Session(const DaemonConfig& cfg, const IccoaV2Callbacks& cbs);

    void on_connected();
    void on_disconnected();
    void on_bytes_received(const uint8_t* data, size_t len);
    void send_heartbeat();

    bool is_confirmed() const { return confirmed_; }
    const std::string& pin_code() const { return pin_code_; }
    const std::string& connection_info() const { return connection_info_; }

    static bool parse_header(const uint8_t* data, size_t len, IccoaUCarHeader* out_hdr);
    static std::vector<uint8_t> build_message(uint32_t sequence_id,
                                              uint8_t data_format,
                                              uint8_t message_type,
                                              uint8_t category,
                                              uint16_t method,
                                              uint16_t reserved,
                                              const std::vector<uint8_t>& body);

private:
    bool ensure_car_auth_key();
    void handle_message(const IccoaUCarHeader& hdr, const uint8_t* body, size_t body_len);
    void handle_auth_request(const IccoaUCarHeader& hdr, const uint8_t* body, size_t body_len);
    void handle_auth_confirm(const uint8_t* body, size_t body_len);
    void handle_get_config_request(const IccoaUCarHeader& hdr);
    void send_auth_result_error(uint32_t sequence_id, uint32_t result_code);

    DaemonConfig         cfg_;
    IccoaV2Callbacks     cbs_;
    std::vector<uint8_t> rx_buf_;
    std::string          pin_code_;
    uint8_t              car_id_[6];
    crypto::KeyPairP256  car_auth_kp_;
    bool                 car_auth_loaded_;
    bool                 has_session_key_;
    bool                 confirmed_;
    uint8_t              session_key_[crypto::kAes128KeySize];
    std::string          connection_info_;
    uint32_t             tx_seq_;
};

} // namespace protocol
} // namespace carlink
