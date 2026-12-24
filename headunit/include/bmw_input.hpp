#pragma once

#include "carlink_ipc.hpp"
#include "carlife_hu.hpp"

#include <stdint.h>
#include <functional>
#include <string>

namespace carlink {

struct BmwInputCallbacks {
    // True when CarLife+ surface 1283 is actively visible on the central display
    std::function<bool()> is_overlay_visible;
    // True when CarLife+ session is active (even if minimized to background, for MFL media skip / voice)
    std::function<bool()> is_streaming;
    // True when CarLife+ owns A2I Entertainment audio (0x1d0); false when native BMW Bluetooth AVRCP owns cluster list
    std::function<bool()> is_a2i_audio_active;
    // Ground-truth playback state: true while audible CarLife+ MEDIA PCM is actively playing
    std::function<bool()> is_media_playing;

    // Multi-touch event in physical panel pixels (0..panel_w-1, 0..panel_h-1)
    // motion_action uses Android MotionEvent action codes:
    //   0 = ACTION_DOWN, 1 = ACTION_UP, 2 = ACTION_MOVE,
    //   5 | (idx << 8) = ACTION_POINTER_DOWN, 6 | (idx << 8) = ACTION_POINTER_UP
    std::function<void(int motion_action, int px0, int py0, int px1, int py1)> on_touch_action;

    // Android KeyEvent keycode (4=BACK, 3=HOME, 19..23=DPAD, 85=PLAY_PAUSE, 87=NEXT, 88=PREV)
    std::function<void(int android_keycode)> on_hard_key;

    // Driver pressed physical MENU on iDrive console while CarLife+ is on screen -> exit to native ID6
    std::function<void()> on_exit_to_idrive;

    // Driver pressed console MEDIA(4) / NAV(5) / MAP(6) while CarLife+ is visible -> keep CarLife+ on screen
    std::function<void(int slot)> on_console_app_key;

    // BMW AudioMaster amplifier volume changed (MOST FBlock 0x20 fkt 0x0C08) -> 0..100%
    std::function<void(int volume_pct)> on_volume_changed;

    // Driver pressed steering-wheel Voice Assistant (PTT) button (MOST FBlock 0x15 fkt 0x512)
    std::function<void(bool is_long_press)> on_voice_button;

    // Reverse gear / PDC safety preemption (MOST FBlock 0x05 fkt 0x228 gear + 0x621 speed)
    // preempt=true on Reverse gear; preempt=false when Park, speed > 15 km/h, or 10s after leaving R
    std::function<void(bool preempt)> on_rvc_preempt;

    // Original BMW MOST Vehicle Telemetry -> CarLife+ Navigation feedback
    std::function<void(int32_t speed_kmh, uint64_t ts_ms)> on_car_speed;
    std::function<void(const protocol::CarlifeCarGpsData& gps)> on_car_gps;
    std::function<void(int32_t carlife_gear)> on_car_gear;
};

/**
 * Native BMW NBT EVO (ID5/ID6) Hardware Input & Volume Capture Manager:
 *  1. Touchscreen Forwarder (UDP 0.0.0.0:30567, PDU magic 0xB0048002):
 *     - Binds UDP 30567 (SO_REUSEADDR/SO_REUSEPORT) ONLY while CarLife+ surface 1283 is visible,
 *       and immediately closes the socket when hidden so native iDrive touchscreen works normally.
 *  2. Observe-Only MOST Bus iDrive Controller (0xE5), Steering Wheel MFL (0x15), & AudioMaster (0x20):
 *     - Runtime dlopen("/opt/sys/lib/libsys_dsi_colibry.cpp-ne.so.8") attached to
 *       MOSTSubSystem.DSYSMOSTServer (4.5) in strictly read/observe-only mode.
 *     - Decodes CCS35up & CCS rotary knob, 4-way tilt, center push, MENU/BACK/OPTIONS/MEDIA keys,
 *       MFL prev/next track (fkt 0x511/0xC07), MFL Voice Assistant PTT button (fkt 0x512), and
 *       real-time BMW amplifier master volume level (0x20/0x0C08).
 */
class BmwInputManager {
public:
    BmwInputManager(const DaemonConfig& cfg, bool has_touchscreen, const BmwInputCallbacks& cbs);
    ~BmwInputManager();

    bool start();
    void stop();

    // Periodic timer tick (fires instant long-press feedback & 6WA cluster nav auto-timeout)
    void on_timer_tick();

    // Update or clear BMW F-series 6WA half-LCD instrument cluster (Nav + Cruise Digital Speed + Temp + Fuel + Batt + Alt)
    void update_cluster_nav(bool active, int32_t next_turn, int32_t remain_dist_m,
                            int32_t total_dist_m, int32_t remain_time_s,
                            const std::string& road_name);
    void update_cluster_assist(bool active, int32_t assistant_type, int32_t camera_speed, int32_t remain_dist_m);
    void set_cluster_fuel(int fuel_pct, int range_km);
    void set_cluster_battery(int battery_pct);
    void set_cluster_ext_temp(int temp_c_x10);
    void set_cluster_streaming(bool streaming);
    void set_cluster_enabled(bool enabled);
    void set_rvc_auto_yield_enabled(bool enabled);
    void set_car_sensor_feed_enabled(bool enabled);
    void clear_cluster_nav();
    bool is_cluster_hud_ready(uint16_t* out_host_addr = nullptr) const;

    // Read-only diagnostic check for Colibry DSI symbols & UDP 30567 availability
    static bool probe_input(std::string* out_report);

private:
    struct Impl;
    Impl* impl_;
};

} // namespace carlink
