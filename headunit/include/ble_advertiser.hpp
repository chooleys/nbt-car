#pragma once

#include <stdint.h>
#include <string>
#include <vector>

namespace carlink {
namespace protocol {

// ICCOA CarLink BLE Advertising constants (observed across OPPO Car+ / Xiaomi CarWith / vivo Jovi)
static const uint16_t kIccoaCompanyId         = 0xFCFB; // Manufacturer Specific Data Company ID
static const uint16_t kIccoaServiceUuid16     = 0xFFF1; // Short discovery service UUID
static const uint8_t  kIccoaProtoVersion      = 0x01;

// Capability bitmask advertised inside Manufacturer Specific Data
enum BleCapabilityFlags : uint16_t {
    BLE_CAP_WIFI_5G_AP   = 0x0001, // Prefer Head-Unit 5GHz SoftAP handover (best for QNX 6.5.0)
    BLE_CAP_WIFI_P2P     = 0x0002, // Wi-Fi Direct P2P capable
    BLE_CAP_TOUCHSCREEN  = 0x0004, // Clear this bit on non-touch F30!
    BLE_CAP_ROTARY_KNOB  = 0x0008, // BMW iDrive ZBE rotary controller present
    BLE_CAP_BT_A2DP_SINK = 0x0010, // Route media over native BMW BT A2DP
    BLE_CAP_NIGHT_MODE   = 0x0020, // Supports auto day/night theme switch
};

struct BleAdvConfig {
    std::string device_name;     // e.g. "BMW-320Li-CarLink"
    uint8_t     bt_mac[6];       // Head-unit Bluetooth MAC (for Classic BT / A2DP auto-pair)
    uint16_t    capabilities;    // Bitmask of BleCapabilityFlags
    uint8_t     pairing_state;   // 0 = idle/reconnectable, 1 = actively discoverable
    uint16_t    adv_interval_ms; // Default 100ms (0x00A0 in 0.625ms units)
};

struct WifiHandoverInfo {
    std::string ssid;
    std::string psk;
    std::string gateway_ip;      // e.g. "192.168.43.1" or NBT CarPlay AP IP
    uint16_t    control_port;    // Default 57219
    uint16_t    rtsp_port;       // Default 7236
    uint16_t    channel;         // 5GHz channel e.g. 36 / 149
    bool        use_soft_ap;     // true = AP mode, false = P2P
};

/**
 * Builds standard BLE Advertising Data (<=31 bytes), Scan Response (<=31 bytes),
 * raw HCI LE command packets (for QNX HCI / USB-BLE transport), and GATT Wi-Fi
 * handover TLV payloads.
 */
class BleAdvertiser {
public:
    static std::vector<uint8_t> build_adv_data(const BleAdvConfig& cfg);
    static std::vector<uint8_t> build_scan_rsp_data(const BleAdvConfig& cfg);

    // HCI LE command packet builders (Packet Type 0x01 + OGF 0x08 LE Controller Commands)
    static std::vector<uint8_t> build_hci_set_adv_params(uint16_t interval_ms);
    static std::vector<uint8_t> build_hci_set_adv_data(const std::vector<uint8_t>& adv_data);
    static std::vector<uint8_t> build_hci_set_scan_rsp_data(const std::vector<uint8_t>& scan_rsp);
    static std::vector<uint8_t> build_hci_set_adv_enable(bool enable);

    // Encode Wi-Fi AP/P2P handover credentials served via CarLink GATT characteristic
    static std::vector<uint8_t> encode_gatt_wifi_handover(const WifiHandoverInfo& info);
};

} // namespace protocol
} // namespace carlink
