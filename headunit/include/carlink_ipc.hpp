#pragma once

#include <stdint.h>

namespace carlink {

// Coexistence-safe paths (completely isolated from NBT-AAD's /opt/aa & /var/opt/aa)
static const char* kInstallDir      = "/opt/carlink";
static const char* kRuntimeDir      = "/var/opt/carlink";
static const char* kDefaultConfig   = "/var/opt/carlink/carlink.ini";
static const char* kIpcSocketPath   = "/var/opt/carlink/ipc.sock";
static const char* kPidFilePath     = "/var/opt/carlink/nbt-carlinkd.pid";
// Flat RAM state/log files in QNX /dev/shmem (QNX /dev/shmem forbids subdirectories)
static const char* kShmemStateFile  = "/dev/shmem/nbt-carlink-state";
static const char* kShmemLogFile    = "/dev/shmem/nbt-carlink.log";
static const char* kShmemDayNight   = "/dev/shmem/nbt-carlink-daynight";
static const char* kShmemFuel       = "/dev/shmem/nbt-carlink-fuel";
static const char* kShmemBattery    = "/dev/shmem/nbt-carlink-battery";
static const char* kShmemTemp       = "/dev/shmem/nbt-carlink-temp";
static const char* kShmemGps        = "/dev/shmem/nbt-carlink-gps";

// HMI <-> Daemon IPC opcodes (binary fixed header + payload over AF_UNIX)
enum IpcOpcode : uint16_t {
    IPC_PING               = 0x0001,
    IPC_PONG               = 0x0002,
    IPC_HMI_SHOW           = 0x0101, // User entered "OPPO Car+" menu in ID6
    IPC_HMI_HIDE           = 0x0102, // User switched back to native ID6 menu
    IPC_HMI_RVC_PREEMPT    = 0x0103, // Reverse camera / PDC active -> immediately yield video & audio
    IPC_HMI_RVC_RELEASE    = 0x0104, // Reverse camera exited -> restore projection surface
    IPC_HMI_CALL_PREEMPT   = 0x0105, // Native HFP phone call active -> yield audio focus
    IPC_HMI_CALL_RELEASE   = 0x0106,

    // iDrive rotary controller (ZBE) & Steering Wheel (MFL) input events
    IPC_INPUT_ROTATE       = 0x0201, // arg0: signed detent delta (+1 CW, -1 CCW)
    IPC_INPUT_PRESS        = 0x0202, // arg0: KeyCode, arg1: 1=down, 0=up
    IPC_INPUT_TILT         = 0x0203, // arg0: direction (1=UP, 2=DOWN, 3=LEFT, 4=RIGHT)

    // Daemon -> HMI status push
    IPC_STATUS_UPDATE      = 0x0301, // arg0: SessionState, payload: device name / 6-digit PIN

    // HMI -> Daemon live settings & BMW CDS vehicle telemetry push
    IPC_SETTINGS_RELOAD    = 0x0401, // User toggled an option in ID6 Settings -> hot-reload carlink.ini
    IPC_CAR_DAYNIGHT       = 0x0402, // arg0: 1=day, 2=night (BMW CDS vehicle.dayNightChangeOver)
    IPC_CAR_FUEL           = 0x0403, // arg0: fuel_pct (0..100), arg1: range_km (or -1)
    IPC_CAR_BATTERY        = 0x0404, // arg0: 12V IBS battery SOC percent (0..100, BMW CDS sensors.battery)
    IPC_CAR_TEMP           = 0x0405, // arg0: exterior ambient temp in tenths of C (e.g. 225 = 22.5 C)
    IPC_CAR_GPS_POS        = 0x0406, // arg0: lat_e6 (deg*1e6), arg1: lon_e6 (deg*1e6) from CDS navigation.GPSPosition
    IPC_CAR_GPS_EXT        = 0x0407, // arg0: altitude_m (or -99999), arg1: heading_cw_deg (0..359 or -1) from CDS GPSExtendedInfo
    IPC_CAR_SPEED          = 0x0408, // arg0: speed_kmh from CDS driving.speedActual (backup/complement to MOST 05/00 0x621)
};

enum KeyCode : int32_t {
    KEY_IDRIVE_PUSH        = 1,
    KEY_IDRIVE_BACK        = 2,
    KEY_IDRIVE_OPTION      = 3,
    KEY_IDRIVE_MENU        = 4,
    KEY_MFL_VOICE          = 10,
    KEY_MFL_NEXT           = 11,
    KEY_MFL_PREV           = 12,
    KEY_MFL_TEL            = 13,
};

enum SessionState : int32_t {
    STATE_IDLE             = 0,
    STATE_ADVERTISING      = 1, // Waiting for OPPO Car+ discovery / pairing
    STATE_PAIRING_PIN      = 2, // Displaying 6-digit PIN on ID6 HMI
    STATE_WIFI_HANDOVER    = 3, // Waiting for Wi-Fi AP/P2P socket connect
    STATE_STREAMING        = 4, // Active H.264 video + audio projection
    STATE_SUSPENDED_RVC    = 5, // Preempted by reverse camera / PDC
};

#pragma pack(push, 1)
struct IpcMessage {
    uint32_t magic;        // 'CLNK' = 0x434C4E4B
    uint16_t opcode;       // IpcOpcode
    uint16_t payload_len;  // 0..128 bytes
    int32_t  arg0;
    int32_t  arg1;
    char     payload[128];
};
#pragma pack(pop)

static const uint32_t kIpcMagic = 0x434C4E4BU;

struct DaemonConfig {
    char     device_name[64];
    char     wifi_iface[32];
    char     wifi_ssid[64];
    char     wifi_psk[64];
    uint16_t control_port;     // Default 57219 (UCar control channel)
    uint16_t rtsp_port;        // Default 7236 (WFD / RTSP media channel)
    uint32_t width;            // 0 = auto-detect from QNX Screen (e.g. 1280 for F30 8.8")
    uint32_t height;           // 0 = auto-detect from QNX Screen (e.g. 480 for F30 8.8")
    uint32_t fps;              // Default 30
    uint32_t dpi;              // Default 160
    int      knob_mode;             // 0 = focus/key events, 1 = virtual cursor fallback
    int      audio_backend;         // 0 = BT A2DP passthrough, 1 = QNX ALSA/PCM mixer
    int      log_level;             // 0 = ERROR, 1 = WARN, 2 = INFO, 3 = DEBUG
    // Live user-toggleable features (persisted in carlink.ini & ID6 Settings menu)
    int      hud_6wa_enable;        // 1 = Show nav/cruise/fuel/speed-limit/lanes on 6WA cluster
    int      rvc_auto_yield;        // 1 = Auto-yield CarLife+ on Reverse gear for RVC/PDC
    int      car_gps_speed_feed;    // 1 = Feed BMW MOST speed + shark-fin GPS to CarLife+ nav
    int      auto_start_fullscreen; // 1 = Auto-start daemon & auto-present fullscreen on connect
    int      auto_day_night;        // 1 = Auto-switch CarLife+ & 6WA day/night via headlight sensor
    int      fuel_tank_liters;      // Tank capacity in liters for CDS sensors.fuel -> % (F30/F35 = 60L)
    int      wifi_ssh_enable;       // 0 = OFF (default), 1 = Enable wfd0/uap0 port 22 PF rule + sshd
};

bool load_config(const char* path, DaemonConfig* out_cfg);

} // namespace carlink
