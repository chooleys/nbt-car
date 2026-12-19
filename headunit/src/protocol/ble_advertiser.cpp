#include "ble_advertiser.hpp"

#include <cstring>

namespace carlink {
namespace protocol {

namespace {

// Bluetooth Core Spec AD Types
static const uint8_t kAdTypeFlags        = 0x01;
static const uint8_t kAdTypeUuid16All    = 0x03;
static const uint8_t kAdTypeShortName    = 0x08;
static const uint8_t kAdTypeCompleteName = 0x09;
static const uint8_t kAdTypeMfgSpecific  = 0xFF;

// HCI LE Controller Opcodes (OGF = 0x08 -> upper 6 bits = 0x2000)
static const uint16_t kHciLeSetAdvParams  = 0x2006;
static const uint16_t kHciLeSetAdvData    = 0x2008;
static const uint16_t kHciLeSetScanRsp    = 0x2009;
static const uint16_t kHciLeSetAdvEnable  = 0x200A;

void append_tlv_u8(std::vector<uint8_t>& buf, uint8_t tag, uint8_t v) {
    buf.push_back(tag);
    buf.push_back(0x00);
    buf.push_back(0x01);
    buf.push_back(v);
}

void append_tlv_u16(std::vector<uint8_t>& buf, uint8_t tag, uint16_t v) {
    buf.push_back(tag);
    buf.push_back(0x00);
    buf.push_back(0x02);
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFU));
    buf.push_back(static_cast<uint8_t>(v & 0xFFU));
}

void append_tlv_str(std::vector<uint8_t>& buf, uint8_t tag, const std::string& s) {
    uint16_t len = static_cast<uint16_t>(s.size());
    buf.push_back(tag);
    buf.push_back(static_cast<uint8_t>((len >> 8) & 0xFFU));
    buf.push_back(static_cast<uint8_t>(len & 0xFFU));
    buf.insert(buf.end(), s.begin(), s.end());
}

std::vector<uint8_t> build_hci_31byte_data_cmd(uint16_t opcode, const std::vector<uint8_t>& data) {
    // HCI Command Packet: [0x01][opcode_lo][opcode_hi][param_len=32][data_len][31 bytes padded]
    std::vector<uint8_t> pkt(4 + 32, 0x00);
    pkt[0] = 0x01; // HCI Command packet indicator
    pkt[1] = static_cast<uint8_t>(opcode & 0xFFU);
    pkt[2] = static_cast<uint8_t>((opcode >> 8) & 0xFFU);
    pkt[3] = 32;   // 1 byte length + 31 bytes payload
    size_t copy_len = data.size() > 31 ? 31 : data.size();
    pkt[4] = static_cast<uint8_t>(copy_len);
    if (copy_len > 0) {
        std::memcpy(pkt.data() + 5, data.data(), copy_len);
    }
    return pkt;
}

} // namespace

std::vector<uint8_t> BleAdvertiser::build_adv_data(const BleAdvConfig& cfg) {
    std::vector<uint8_t> ad;
    ad.reserve(31);

    // 1. Flags: LE General Discoverable Mode (0x02) | BR/EDR Not Supported (0x04) = 0x06
    ad.push_back(0x02);
    ad.push_back(kAdTypeFlags);
    ad.push_back(0x06);

    // 2. Complete 16-bit Service UUIDs: 0xFFF1 (little-endian on air)
    ad.push_back(0x03);
    ad.push_back(kAdTypeUuid16All);
    ad.push_back(static_cast<uint8_t>(kIccoaServiceUuid16 & 0xFFU));
    ad.push_back(static_cast<uint8_t>((kIccoaServiceUuid16 >> 8) & 0xFFU));

    // 3. Manufacturer Specific Data (AD Type 0xFF):
    //    [CompanyID_LE(2)] [ProtoVer(1)] [PairingState(1)] [Capabilities_BE(2)] [BT_MAC(6)]
    //    Total data = 12 bytes -> AD Length = 13 (1 type + 12 data)
    //    Total ADV packet = 3 + 4 + 14 = 21 bytes (<= 31 bytes)
    ad.push_back(13);
    ad.push_back(kAdTypeMfgSpecific);
    ad.push_back(static_cast<uint8_t>(kIccoaCompanyId & 0xFFU));
    ad.push_back(static_cast<uint8_t>((kIccoaCompanyId >> 8) & 0xFFU));
    ad.push_back(kIccoaProtoVersion);
    ad.push_back(cfg.pairing_state);
    ad.push_back(static_cast<uint8_t>((cfg.capabilities >> 8) & 0xFFU));
    ad.push_back(static_cast<uint8_t>(cfg.capabilities & 0xFFU));
    for (int i = 0; i < 6; ++i) {
        ad.push_back(cfg.bt_mac[i]);
    }

    return ad;
}

std::vector<uint8_t> BleAdvertiser::build_scan_rsp_data(const BleAdvConfig& cfg) {
    std::vector<uint8_t> sr;
    sr.reserve(31);

    // Max 29 bytes for name (1 byte len + 1 byte AD type + <=29 bytes name = 31 bytes)
    bool truncated = cfg.device_name.size() > 29;
    size_t name_len = truncated ? 29 : cfg.device_name.size();

    sr.push_back(static_cast<uint8_t>(name_len + 1));
    sr.push_back(truncated ? kAdTypeShortName : kAdTypeCompleteName);
    sr.insert(sr.end(), cfg.device_name.begin(), cfg.device_name.begin() + name_len);
    return sr;
}

std::vector<uint8_t> BleAdvertiser::build_hci_set_adv_params(uint16_t interval_ms) {
    // Convert ms to 0.625ms units (interval_units = ms * 8 / 5), clamped to [0x0020, 0x4000]
    uint16_t units = static_cast<uint16_t>((static_cast<uint32_t>(interval_ms) * 8U) / 5U);
    if (units < 0x0020) units = 0x0020;
    if (units > 0x4000) units = 0x4000;

    std::vector<uint8_t> pkt(4 + 15, 0x00);
    pkt[0] = 0x01; // HCI Command
    pkt[1] = static_cast<uint8_t>(kHciLeSetAdvParams & 0xFFU);
    pkt[2] = static_cast<uint8_t>((kHciLeSetAdvParams >> 8) & 0xFFU);
    pkt[3] = 15;   // Param length
    // Adv_Interval_Min & Max
    pkt[4] = static_cast<uint8_t>(units & 0xFFU);
    pkt[5] = static_cast<uint8_t>((units >> 8) & 0xFFU);
    pkt[6] = static_cast<uint8_t>(units & 0xFFU);
    pkt[7] = static_cast<uint8_t>((units >> 8) & 0xFFU);
    pkt[8] = 0x00;  // ADV_IND (connectable undirected)
    pkt[9] = 0x00;  // Own_Address_Type = Public
    pkt[10] = 0x00; // Peer_Address_Type = Public
    // Peer_Address[11..16] = 0
    pkt[17] = 0x07; // Channel Map: all 3 adv channels (37, 38, 39)
    pkt[18] = 0x00; // Filter Policy: allow scan/connect from any
    return pkt;
}

std::vector<uint8_t> BleAdvertiser::build_hci_set_adv_data(const std::vector<uint8_t>& adv_data) {
    return build_hci_31byte_data_cmd(kHciLeSetAdvData, adv_data);
}

std::vector<uint8_t> BleAdvertiser::build_hci_set_scan_rsp_data(const std::vector<uint8_t>& scan_rsp) {
    return build_hci_31byte_data_cmd(kHciLeSetScanRsp, scan_rsp);
}

std::vector<uint8_t> BleAdvertiser::build_hci_set_adv_enable(bool enable) {
    std::vector<uint8_t> pkt(5, 0x00);
    pkt[0] = 0x01;
    pkt[1] = static_cast<uint8_t>(kHciLeSetAdvEnable & 0xFFU);
    pkt[2] = static_cast<uint8_t>((kHciLeSetAdvEnable >> 8) & 0xFFU);
    pkt[3] = 0x01;
    pkt[4] = enable ? 0x01 : 0x00;
    return pkt;
}

std::vector<uint8_t> BleAdvertiser::encode_gatt_wifi_handover(const WifiHandoverInfo& info) {
    // TLV Tags for GATT Wi-Fi Handover Characteristic:
    // 0x01: Mode (1 = SoftAP, 2 = P2P)
    // 0x02: SSID (UTF-8)
    // 0x03: PSK (UTF-8)
    // 0x04: Gateway IPv4 string
    // 0x05: Control TCP port (u16 BE)
    // 0x06: RTSP TCP port (u16 BE)
    // 0x07: Wi-Fi Channel (u16 BE)
    std::vector<uint8_t> out;
    out.reserve(128);
    append_tlv_u8(out, 0x01, info.use_soft_ap ? 0x01 : 0x02);
    append_tlv_str(out, 0x02, info.ssid);
    append_tlv_str(out, 0x03, info.psk);
    append_tlv_str(out, 0x04, info.gateway_ip);
    append_tlv_u16(out, 0x05, info.control_port);
    append_tlv_u16(out, 0x06, info.rtsp_port);
    append_tlv_u16(out, 0x07, info.channel);
    return out;
}

} // namespace protocol
} // namespace carlink
