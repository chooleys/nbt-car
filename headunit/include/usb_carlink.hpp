#pragma once

#include "carlink_ipc.hpp"

#include <stdint.h>
#include <functional>
#include <string>
#include <vector>

namespace carlink {
namespace protocol {

struct UsbCarlinkCallbacks {
    std::function<void(const uint8_t* data, size_t len)> on_aoa_data;
    std::function<void(bool connected, const std::string& desc)> on_aoa_state;
    std::function<void(bool active, const std::string& desc)> on_usb_ble_state;
};

/**
 * Dual-mode QNX 6.5.0 libusbdi Manager for BMW NBT EVO armrest USB ports:
 *   1. Wireless Mode (USB BLE 5.0 HCI Dongle):
 *      Auto-detects any standard USB Bluetooth HCI adapter (class 0xE0/0x01/0x01),
 *      sends HCI LE Advertising commands for ICCOA CarLink (UUID 0xFCFB + 0001 + 0002)
 *      with 30-second serial rotation so OPPO Car+ auto-discovers BMW 5GHz wfd0/uap0.
 *   2. Wired Mode (USB AOA - zero extra hardware):
 *      Auto-detects OPPO/OnePlus/realme phones plugged into BMW USB port, triggers
 *      Android Open Accessory switch (VID 0x18D1 PID 0x2D00/0x2D01), and opens
 *      Bulk IN/OUT pipes for ICCOA CarLink transport.
 */
class UsbCarlinkManager {
public:
    UsbCarlinkManager(const DaemonConfig& cfg, const UsbCarlinkCallbacks& cbs);
    ~UsbCarlinkManager();

    bool start();
    void stop();
    void on_timer_tick(uint64_t now_sec);

    bool is_usb_ble_active() const { return ble_active_; }
    bool is_aoa_connected() const { return aoa_connected_; }

    // Read-only diagnostic enumeration of USB devices on hu-omap
    static bool probe_usb(std::string* out_report);

    struct Impl;

private:
    DaemonConfig        cfg_;
    UsbCarlinkCallbacks cbs_;
    bool                started_;
    bool                ble_active_;
    bool                aoa_connected_;
    uint64_t            last_ble_refresh_sec_;
    uint8_t             ble_serial_;

    Impl* impl_;
};

} // namespace protocol
} // namespace carlink
