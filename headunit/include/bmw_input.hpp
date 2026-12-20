#pragma once

#include "carlink_ipc.hpp"

#include <stdint.h>
#include <functional>
#include <string>

namespace carlink {

struct BmwInputCallbacks {
    // True when CarLife+ surface 1283 is actively visible on the central display
    std::function<bool()> is_overlay_visible;
    // True when CarLife+ session is active (even if minimized to background, for MFL media skip)
    std::function<bool()> is_streaming;

    // Multi-touch event in physical panel pixels (0..panel_w-1, 0..panel_h-1)
    // motion_action uses Android MotionEvent action codes:
    //   0 = ACTION_DOWN, 1 = ACTION_UP, 2 = ACTION_MOVE,
    //   5 | (idx << 8) = ACTION_POINTER_DOWN, 6 | (idx << 8) = ACTION_POINTER_UP
    std::function<void(int motion_action, int px0, int py0, int px1, int py1)> on_touch_action;

    // Android KeyEvent keycode (4=BACK, 3=HOME, 19..23=DPAD, 85=PLAY_PAUSE, 87=NEXT, 88=PREV)
    std::function<void(int android_keycode)> on_hard_key;

    // Driver pressed physical MENU on iDrive console while CarLife+ is on screen -> exit to native ID6
    std::function<void()> on_exit_to_idrive;
};

/**
 * Native BMW NBT EVO (ID5/ID6) Hardware Input Capture Manager:
 *  1. Touchscreen Forwarder (UDP 0.0.0.0:30567, PDU magic 0xB0048002):
 *     - Binds UDP 30567 (SO_REUSEADDR/SO_REUSEPORT) ONLY while CarLife+ surface 1283 is visible,
 *       and immediately closes the socket when hidden so native iDrive touchscreen works normally.
 *     - Calls connect() to the touch controller peer on first 0xB0048002 datagram (cached in
 *       /var/opt/carlink/touch-peer) so 3D gesture camera PDUs still route to HmiMain3D.
 *     - Reassembles single- and multi-datagram 12-record touch frames (800x480 / 1280x480 / 1440x540),
 *       supports 1-finger & 2-finger pinch gestures + 400ms stuck-finger release.
 *  2. Observe-Only MOST Bus iDrive Controller (FBlock 0xE5) & Steering Wheel (FBlock 0x15) Listener:
 *     - Runtime dlopen("/opt/sys/lib/libsys_dsi_colibry.cpp-ne.so.8") attached to
 *       MOSTSubSystem.DSYSMOSTServer (4.5) in strictly read/observe-only mode.
 *     - Decodes both CCS35up (fkt 0xC46/0xC47/0xC4F) and older CCS (fkt 0xC10/0xC20) rotary knob,
 *       4-way tilt, center push, MENU/BACK/OPTIONS/MEDIA console keys, plus MFL (fkt 0x511/0xC07)
 *       steering-wheel previous/next track keys.
 */
class BmwInputManager {
public:
    BmwInputManager(const DaemonConfig& cfg, bool has_touchscreen, const BmwInputCallbacks& cbs);
    ~BmwInputManager();

    bool start();
    void stop();

    // Read-only diagnostic check for Colibry DSI symbols & UDP 30567 availability
    static bool probe_input(std::string* out_report);

private:
    struct Impl;
    Impl* impl_;
};

} // namespace carlink
