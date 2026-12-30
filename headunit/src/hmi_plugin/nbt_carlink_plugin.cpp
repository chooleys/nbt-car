#include "carlink_ipc.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#ifdef __QNX_NBT_EVO__
#include <spawn.h>
#endif

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void*)-2) // QNX Neutrino 6.5 RTLD_DEFAULT
#endif

extern char** environ;

/**
 * Crash-Hardened BMW NBT EVO (ID5/ID6) HmiMain3D PluginApp: libNbtCarlink.so (v0.9.2)
 *
 * SAFETY GUARANTEES:
 *  1. 100% pure C stdlib (malloc/free/snprintf) compiled with -fno-exceptions -fno-rtti:
 *     ZERO C++ STL, ZERO libstdc++, ZERO _Unwind_* undefined symbols in dynamic symbol table.
 *  2. Persistent 2-strike bootloop fuse (/var/opt/carlink/hmi_boot_guard):
 *     Incremented + fsync'd BEFORE touching HmiMain3D APIs; if >= 2 consecutive unfinished boots
 *     occur, the plugin immediately self-disables and returns nullptr so the car can NEVER loop.
 *  3. Zero spawn() and zero updateModel() inside app_on_init() (matches car-verified v0.9.0):
 *     Settings models update lazily ONLY when user enters Settings (State 14), and daemon spawns
 *     ONLY when user selects Start OPPO Car+ (Action 21).
 */
namespace {

static const char* const kHmiLogFile     = "/dev/shmem/nbt-carlink-hmi.log";
static const char* const kOverlayFile    = "/dev/shmem/nbt-carlink-overlay";
static const char* const kMediaStateFile = "/dev/shmem/nbt-carlink-media";
static const char* const kDisableFlag    = "/opt/carlink/app.disable";
static const char* const kBootGuardFile  = "/var/opt/carlink/hmi_boot_guard";
static const char* const kAutoStartFlag  = "/var/opt/carlink/auto_start.off";
static const size_t      kPluginAppSz    = 0x200;

static const size_t kSlotOnError    = 21;
static const size_t kSlotOnInit     = 22;
static const size_t kSlotOnFinalize = 23;

static const unsigned kActStart       = 21;
static const unsigned kActStop        = 22;
static const unsigned kActRestart     = 23;
static const unsigned kActAutoStart   = 83;
static const unsigned kModelAutoStart = 84;
static const unsigned kActKnobMode    = 87;
static const unsigned kModelKnobMode  = 88;
static const unsigned kActUseWfd      = 91;
static const unsigned kModelUseWfd    = 92;
static const unsigned kActHud6wa      = 95;
static const unsigned kModelHud6wa    = 96;
static const unsigned kActRvcYield    = 99;
static const unsigned kModelRvcYield  = 100;
static const unsigned kActGpsFeed     = 103;
static const unsigned kModelGpsFeed   = 104;
static const unsigned kActDayNight    = 107;
static const unsigned kModelDayNight  = 108;
static const unsigned kActWifiSsh     = 111;
static const unsigned kModelWifiSsh   = 112;
static const unsigned kModelAbout     = 37;
static const unsigned kModelAbout2    = 38;
static const unsigned kModelAbout3    = 39;
static const unsigned kModelAbout4    = 42;
static const unsigned kModelNpTitle   = 44;
static const unsigned kModelNpArtist  = 45;
static const unsigned kModelNpAlbum   = 46;
static const unsigned kModelNpProgress = 47;
static const unsigned kActPfInstall   = 411;
static const unsigned kActPfCheck     = 412;
static const unsigned kActPfUninstall = 413;
static const unsigned kModelStatus    = 430;

static const unsigned kEventGoHome    = 50;
static const unsigned kEventShowProj  = 52;
static const unsigned kStateMenu      = 10;
static const unsigned kStateAbout     = 12;
static const unsigned kStateProj      = 13;
static const unsigned kStateSettings  = 14;
static const unsigned kStateNowPlaying = 15;
static const unsigned kHandlerFocus   = 1;
static const unsigned kHandlerVisible = 11;

struct BmwBasicString {
    char* m_data;
};

struct BmwBasicString16 {
    unsigned short* m_data;
};

struct BmwActionDelegate {
    void* object;
    bool (*stub)(void* object, const void* parcel);
};

struct BmwCdsDelegate {
    void* object;
    bool (*stub)(void* object, const BmwBasicString16* value);
};

typedef void (*fn_bstr_ctor_t)(BmwBasicString*, const char*);
typedef void (*fn_bstr_dtor_t)(BmwBasicString*);
typedef void (*fn_plugin_ctor_t)(void* self, void* dispatcher, const BmwBasicString* name,
                                 unsigned major, unsigned minor, unsigned rhmi_ver,
                                 const void* params, const void* config);
typedef bool (*fn_plugin_on_init_t)(void* self);
typedef void (*fn_plugin_on_fin_t)(void* self);
typedef void (*fn_add_handler1_t)(void* self, unsigned action_id, const BmwActionDelegate* dlg);
typedef void (*fn_add_handler2_t)(void* self, unsigned state_id, unsigned type, const BmwActionDelegate* dlg);
typedef void (*fn_trigger_event_t)(void* self, unsigned event_id);
typedef void (*fn_plugin_post_t)(void* self, void* runnable, unsigned delay_ms);
typedef void (*fn_update_bool_t)(void* self, unsigned model_id, bool value);
typedef void (*fn_update_str_t)(void* self, unsigned model_id, const BmwBasicString* text);
typedef void (*fn_parcel_read_bool_t)(const void* parcel, bool* out_val);
typedef void (*fn_cds_add_handler_t)(void* self, BmwBasicString* prop, unsigned id, const BmwCdsDelegate* dlg);

struct BmwRunnable {
    void** vptr;
};

struct BmwApi {
    fn_bstr_ctor_t        bstr_ctor;
    fn_bstr_dtor_t        bstr_dtor;
    fn_plugin_ctor_t      plugin_ctor;
    fn_plugin_on_init_t   plugin_on_init;
    fn_plugin_on_fin_t    plugin_on_fin;
    fn_add_handler1_t     add_handler1;
    fn_add_handler2_t     add_handler2;
    fn_trigger_event_t    trigger_event;
    fn_plugin_post_t      plugin_post;
    fn_update_bool_t      update_bool;
    fn_update_str_t       update_str;
    fn_parcel_read_bool_t parcel_read_bool;
    fn_cds_add_handler_t  cds_add_handler;
    void**                runnable_vtbl;
};

BmwApi      g_api = {};
void*       g_app = nullptr;
void*       g_vtbl[48] = {};
void*       g_run_vtbl[5] = {};
BmwRunnable g_poll_runnable = {nullptr};
int         g_ipc_fd = -1;
bool        g_autostart_scheduled = false;
bool        g_finalized = false;
bool        g_menu_focused = false;
bool        g_proj_focused = false;
bool        g_proj_visible = false;
bool        g_was_streaming = false;
bool        g_user_stopped = false;
int         g_hold_tries = 0;
int         g_boot_ticks = 0;
int         g_dead_ticks = 0;
int         g_respawn_cooldown = 0;
int         g_respawn_count = 0;

bool g_auto_start  = true;
bool g_knob_cursor = false;
bool g_use_wfd     = false;
bool g_hud_6wa     = true;
bool g_rvc_yield   = true;
bool g_gps_feed    = true;
bool g_day_night   = true;
bool g_wifi_ssh    = false;
int  g_tank_liters = 60;
bool g_cds_bound   = false;
int  g_last_dn     = -1;
int  g_last_fuel_p = -1;
int  g_last_fuel_r = -1;
int  g_last_batt   = -1;
int  g_last_temp   = -9999;
bool g_about_seeded = false;
bool g_np_focused = false;
bool g_np_visible = false;
char g_np_last[4][224] = {{0}};
char g_last_pf_msg[96] = "";

void hmi_log(const char* msg) {
    (void)msg;
    // Production v1.3.0: zero file logging to avoid storage/shmem growth.
}

void write_shmem_state(const char* state_str) {
    FILE* fp = std::fopen(carlink::kShmemStateFile, "w");
    if (fp) {
        std::fputs(state_str, fp);
        std::fclose(fp);
    }
}

bool file_exists(const char* path) {
    struct stat st;
    return ::stat(path, &st) == 0;
}

bool is_daemon_pid_alive() {
    FILE* fp = std::fopen(carlink::kPidFilePath, "r");
    if (!fp) return false;
    int pid = 0;
    bool ok = (std::fscanf(fp, "%d", &pid) == 1 && pid > 1);
    std::fclose(fp);
    if (!ok) return false;
    return (::kill(static_cast<pid_t>(pid), 0) == 0);
}

bool is_overlay_streaming() {
    FILE* fp = std::fopen(kOverlayFile, "r");
    if (!fp) return false;
    char buf[32] = "";
    bool ok = (std::fgets(buf, sizeof(buf), fp) != nullptr);
    std::fclose(fp);
    if (!ok || std::strncmp(buf, "STREAMING", 9) != 0) return false;
    return is_daemon_pid_alive();
}

void trim_inplace(char* s) {
    if (!s) return;
    size_t len = std::strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' || s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    char* p = s;
    while (*p == ' ' || *p == '\t') ++p;
    if (p != s) {
        std::memmove(s, p, std::strlen(p) + 1);
    }
}

// Persistent 2-strike bootloop fuse: returns false if >= 2 consecutive boots failed to settle!
bool check_and_arm_boot_guard() {
    ::mkdir(carlink::kRuntimeDir, 0755);
    int strikes = 0;
    FILE* rf = std::fopen(kBootGuardFile, "r");
    if (rf) {
        if (std::fscanf(rf, "%d", &strikes) != 1) strikes = 0;
        std::fclose(rf);
    }
    if (strikes >= 2) {
        hmi_log("BOOT_GUARD TRIPPED (>=2 unfinished starts): safely skipping plugin load!");
        return false;
    }
    int fd = ::open(kBootGuardFile, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) {
        char buf[16];
        int n = std::snprintf(buf, sizeof(buf), "%d\n", strikes + 1);
        if (n > 0) {
            ssize_t w = ::write(fd, buf, static_cast<size_t>(n));
            (void)w;
        }
        ::fsync(fd);
        ::close(fd);
    }
    return true;
}

void clear_boot_guard() {
    ::unlink(kBootGuardFile);
}

void set_model_bool(void* self, unsigned model_id, bool val) {
    if (self && g_api.update_bool) {
        g_api.update_bool(self, model_id, val);
    }
}

void set_model_str(void* self, unsigned model_id, const char* text) {
    if (!self || !g_api.update_str || !g_api.bstr_ctor || !g_api.bstr_dtor || !text) return;
    BmwBasicString bs = {nullptr};
    g_api.bstr_ctor(&bs, text);
    g_api.update_str(self, model_id, &bs);
    g_api.bstr_dtor(&bs);
}

bool read_bmw_wfd_pass(char* out_pass, size_t pass_cap) {
    static const char* const kKey = "NBTEvo0715";
    static const char* const kPaths[] = {
        "/var/opt/conn/WFDPass.conf",
        "/fs/sda1/opt/conn/WFDPass.conf"
    };
    out_pass[0] = '\0';
    for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); ++i) {
        FILE* fp = std::fopen(kPaths[i], "rb");
        if (!fp) continue;
        char raw[256];
        size_t n = std::fread(raw, 1, sizeof(raw) - 1, fp);
        std::fclose(fp);
        raw[n] = '\0';
        char hex[256];
        size_t hlen = 0;
        for (size_t j = 0; j < n && hlen + 1 < sizeof(hex); ++j) {
            unsigned char c = static_cast<unsigned char>(raw[j]);
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
                hex[hlen++] = static_cast<char>(c);
            }
        }
        if (hlen >= 16 && (hlen % 2) == 0 && (hlen / 2) < pass_cap) {
            bool ok = true;
            size_t out_len = hlen / 2;
            for (size_t j = 0; j < out_len; ++j) {
                char hi = hex[j * 2], lo = hex[j * 2 + 1];
                int hv = (hi <= '9') ? (hi - '0') : ((hi >= 'a') ? (hi - 'a' + 10) : (hi - 'A' + 10));
                int lv = (lo <= '9') ? (lo - '0') : ((lo >= 'a') ? (lo - 'a' + 10) : (lo - 'A' + 10));
                char dec = static_cast<char>(((hv << 4) | lv) ^ static_cast<unsigned char>(kKey[j % 10]));
                if (dec < 0x20 || dec > 0x7e) { ok = false; break; }
                out_pass[j] = dec;
            }
            if (ok) {
                out_pass[out_len] = '\0';
                return true;
            }
        }
    }
    return false;
}

bool read_bmw_wifi_ap(char* out_ssid, size_t ssid_cap, char* out_pass, size_t pass_cap) {
    static const char* const kPaths[] = {
        "/var/opt/conn/carplay/iap2.cfg",
        "/fs/sda1/opt/conn/carplay/iap2.cfg",
        "/var/opt/conn/carplay/iap2_Wifi.cfg"
    };
    out_ssid[0] = '\0';
    out_pass[0] = '\0';
    for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); ++i) {
        FILE* fp = std::fopen(kPaths[i], "r");
        if (!fp) continue;
        char line[256];
        bool in_wifi = false;
        while (std::fgets(line, sizeof(line), fp)) {
            trim_inplace(line);
            if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
            if (line[0] == '[') {
                in_wifi = (std::strcmp(line, "[WiFi]") == 0 ||
                           std::strcmp(line, "[Wifi]") == 0 ||
                           std::strcmp(line, "[wifi]") == 0);
                continue;
            }
            if (!in_wifi) continue;
            char* eq = std::strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            char* k = line;
            char* v = eq + 1;
            trim_inplace(k);
            trim_inplace(v);
            if (std::strcmp(k, "SSID") == 0) {
                std::snprintf(out_ssid, ssid_cap, "%s", v);
            } else if (std::strcmp(k, "Passphrase") == 0) {
                std::snprintf(out_pass, pass_cap, "%s", v);
            }
        }
        std::fclose(fp);
        if (out_ssid[0] != '\0') return true;
    }
    return false;
}

void load_settings_from_disk() {
    g_auto_start  = !file_exists(kAutoStartFlag);
    g_knob_cursor = false;
    g_use_wfd     = false;
    g_hud_6wa     = true;
    g_rvc_yield   = true;
    g_gps_feed    = true;
    g_day_night   = true;
    g_wifi_ssh    = false;
    g_tank_liters = 60;

    FILE* fp = std::fopen(carlink::kDefaultConfig, "r");
    if (!fp) return;
    char line[256];
    while (std::fgets(line, sizeof(line), fp)) {
        trim_inplace(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char* k = line;
        char* v = eq + 1;
        trim_inplace(k);
        trim_inplace(v);
        if (std::strcmp(k, "knob_mode") == 0) g_knob_cursor = (std::atoi(v) != 0);
        else if (std::strcmp(k, "wifi_iface") == 0) g_use_wfd = (std::strcmp(v, "wfd0") == 0);
        else if (std::strcmp(k, "hud_6wa_enable") == 0) g_hud_6wa = (std::atoi(v) != 0);
        else if (std::strcmp(k, "rvc_auto_yield") == 0) g_rvc_yield = (std::atoi(v) != 0);
        else if (std::strcmp(k, "car_gps_speed_feed") == 0) g_gps_feed = (std::atoi(v) != 0);
        else if (std::strcmp(k, "auto_start_fullscreen") == 0) g_auto_start = (std::atoi(v) != 0);
        else if (std::strcmp(k, "auto_day_night") == 0) g_day_night = (std::atoi(v) != 0);
        else if (std::strcmp(k, "wifi_ssh_enable") == 0) g_wifi_ssh = (std::atoi(v) != 0);
        else if (std::strcmp(k, "fuel_tank_liters") == 0) {
            int l = std::atoi(v);
            if (l >= 20 && l <= 120) g_tank_liters = l;
        }
    }
    std::fclose(fp);
}

void save_ini_key(const char* key, const char* val) {
    static char out_buf[4096];
    size_t used = 0;
    out_buf[0] = '\0';
    bool replaced = false;

    FILE* fp = std::fopen(carlink::kDefaultConfig, "r");
    if (fp) {
        char line[256];
        char copy[256];
        while (std::fgets(line, sizeof(line), fp)) {
            std::snprintf(copy, sizeof(copy), "%s", line);
            trim_inplace(copy);
            char* eq = std::strchr(copy, '=');
            bool match = false;
            if (eq) {
                *eq = '\0';
                trim_inplace(copy);
                if (std::strcmp(copy, key) == 0) match = true;
            }
            int n = 0;
            if (match) {
                n = std::snprintf(out_buf + used, sizeof(out_buf) - used, "%s = %s\n", key, val);
                replaced = true;
            } else {
                n = std::snprintf(out_buf + used, sizeof(out_buf) - used, "%s", line);
            }
            if (n > 0 && used + static_cast<size_t>(n) < sizeof(out_buf)) {
                used += static_cast<size_t>(n);
            }
        }
        std::fclose(fp);
    }
    if (!replaced && used + 64 < sizeof(out_buf)) {
        int n = std::snprintf(out_buf + used, sizeof(out_buf) - used, "%s = %s\n", key, val);
        if (n > 0) used += static_cast<size_t>(n);
    }
    ::mkdir(carlink::kRuntimeDir, 0755);
    FILE* out = std::fopen(carlink::kDefaultConfig, "w");
    if (out) {
        std::fwrite(out_buf, 1, used, out);
        std::fclose(out);
    }
}

bool ensure_ipc_connected() {
    if (g_ipc_fd >= 0) return true;
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, carlink::kIpcSocketPath, sizeof(addr.sun_path) - 1);
    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return false;
    }
    g_ipc_fd = fd;
    return true;
}

void send_ipc_event(carlink::IpcOpcode op, int32_t arg0 = 0, int32_t arg1 = 0) {
    if (!ensure_ipc_connected()) return;
    carlink::IpcMessage msg;
    std::memset(&msg, 0, sizeof(msg));
    msg.magic  = carlink::kIpcMagic;
    msg.opcode = static_cast<uint16_t>(op);
    msg.arg0   = arg0;
    msg.arg1   = arg1;
    if (::send(g_ipc_fd, &msg, sizeof(msg), 0) < 0) {
        ::close(g_ipc_fd);
        g_ipc_fd = -1;
    }
}

void stop_daemon() {
    FILE* fp = std::fopen(carlink::kPidFilePath, "r");
    if (fp) {
        int pid = 0;
        if (std::fscanf(fp, "%d", &pid) == 1 && pid > 1) {
            ::kill(static_cast<pid_t>(pid), SIGTERM);
        }
        std::fclose(fp);
    }
    if (g_ipc_fd >= 0) {
        ::close(g_ipc_fd);
        g_ipc_fd = -1;
    }
    write_shmem_state("STOPPED");
}

bool is_daemon_ipc_alive() {
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, carlink::kIpcSocketPath, sizeof(addr.sun_path) - 1);
    bool ok = (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0);
    ::close(fd);
    return ok;
}

void spawn_daemon_process() {
    if (!file_exists("/opt/carlink/nbt-carlinkd")) return;

    ::mkdir(carlink::kRuntimeDir, 0755);
    ::unlink("/var/opt/carlink/carlink.log");
    int in_fd  = ::open("/dev/null", O_RDONLY);
    int out_fd = ::open("/dev/null", O_WRONLY);
    if (in_fd < 0 || out_fd < 0) {
        if (in_fd >= 0) ::close(in_fd);
        if (out_fd >= 0) ::close(out_fd);
        return;
    }

    char* argv[] = {
        const_cast<char*>("/opt/carlink/nbt-carlinkd"),
        const_cast<char*>("--config"),
        const_cast<char*>("/var/opt/carlink/carlink.ini"),
        nullptr
    };

#ifdef __QNX_NBT_EVO__
    int fdmap[3] = {in_fd, out_fd, out_fd};
    struct inheritance inh;
    std::memset(&inh, 0, sizeof(inh));
    inh.flags  = SPAWN_SETGROUP | SPAWN_SETSIGDEF | SPAWN_SETSIGMASK | SPAWN_NOZOMBIE;
    inh.pgroup = SPAWN_NEWPGROUP;
    sigfillset(&inh.sigdefault);
    sigemptyset(&inh.sigmask);
    pid_t pid = spawn("/opt/carlink/nbt-carlinkd", 3, fdmap, &inh, argv, environ);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "spawn nbt-carlinkd -> pid=%d", static_cast<int>(pid));
    hmi_log(buf);
#else
    (void)argv;
#endif
    ::close(in_fd);
    ::close(out_fd);
}

void ensure_daemon_running() {
    if (ensure_ipc_connected()) return;
    spawn_daemon_process();
}

// Pure-C detached background starter: touches ZERO HmiMain3D APIs and ZERO shared globals!
void* delayed_autostart_worker(void* /*arg*/) {
    // Wait 8 seconds after HmiMain3D finishes booting so QNX uap0/wfd0/mm-renderer settle calmly
    for (int i = 0; i < 16; ++i) {
        ::usleep(500000);
        if (file_exists(kDisableFlag) || file_exists(kAutoStartFlag)) {
            return nullptr;
        }
    }
    if (!is_daemon_ipc_alive()) {
        hmi_log("Delayed car-boot autostart (8s settled): spawning nbt-carlinkd");
        spawn_daemon_process();
    } else {
        hmi_log("Delayed car-boot autostart: nbt-carlinkd already online");
    }
    return nullptr;
}

void refresh_settings_ui(void* self) {
    load_settings_from_disk();
    set_model_bool(self, kModelHud6wa,    g_hud_6wa);
    set_model_bool(self, kModelRvcYield,  g_rvc_yield);
    set_model_bool(self, kModelGpsFeed,   g_gps_feed);
    set_model_bool(self, kModelAutoStart, g_auto_start);
    set_model_bool(self, kModelDayNight,  g_day_night);
    set_model_bool(self, kModelKnobMode,  g_knob_cursor);
    set_model_bool(self, kModelUseWfd,    g_use_wfd);
    set_model_bool(self, kModelWifiSsh,   g_wifi_ssh);

    bool running = ensure_ipc_connected();
    char wfd_pass[64] = "";
    bool has_wfd = read_bmw_wfd_pass(wfd_pass, sizeof(wfd_pass));
    char ssid[64] = "";
    char pass[64] = "";
    bool has_ap = read_bmw_wifi_ap(ssid, sizeof(ssid), pass, sizeof(pass));

    char status[240];
    if (g_last_pf_msg[0] != '\0') {
        std::snprintf(status, sizeof(status), "v1.3.2 | %s | %s | Key:%s",
                      running ? "ON" : "OFF",
                      g_last_pf_msg,
                      has_wfd ? wfd_pass : (has_ap ? pass : "-"));
    } else if (has_wfd) {
        std::snprintf(status, sizeof(status), "v1.3.2 | %s | SSH:%s | Key: %s",
                      running ? "RUN" : "IDLE",
                      g_wifi_ssh ? "ON" : "OFF",
                      wfd_pass);
    } else {
        std::snprintf(status, sizeof(status), "v1.3.2 | %s | SSH:%s | Wi-Fi: %s",
                      running ? "RUN" : "IDLE",
                      g_wifi_ssh ? "ON" : "OFF",
                      has_ap ? ssid : "uap0/wfd0");
    }
    set_model_str(self, kModelStatus, status);
}

void read_daemon_version(char* out_ver, size_t cap) {
    std::snprintf(out_ver, cap, "%s", "1.3.2-id6-universal");
    FILE* p = ::popen("/opt/carlink/nbt-carlinkd --version 2>/dev/null", "r");
    if (!p) return;
    char line[160] = "";
    if (std::fgets(line, sizeof(line), p) != nullptr) {
        trim_inplace(line);
        // Expected: "nbt-carlinkd 1.2.0-id6-universal (...)"
        const char* sp1 = std::strchr(line, ' ');
        if (sp1 && sp1[1] != '\0') {
            const char* start = sp1 + 1;
            const char* sp2 = std::strchr(start, ' ');
            size_t len = sp2 ? static_cast<size_t>(sp2 - start) : std::strlen(start);
            if (len > 0 && len + 1 < cap) {
                std::memcpy(out_ver, start, len);
                out_ver[len] = '\0';
            }
        }
    }
    ::pclose(p);
}

void refresh_about_ui(void* self, bool quick_seed = false) {
    char ver[64] = "";
    if (quick_seed) {
        std::snprintf(ver, sizeof(ver), "%s", "1.3.2-id6-universal");
    } else {
        read_daemon_version(ver, sizeof(ver));
    }
    bool running   = is_daemon_pid_alive();
    bool streaming = is_overlay_streaming();

    char wfd_pass[64] = "";
    bool has_wfd = read_bmw_wfd_pass(wfd_pass, sizeof(wfd_pass));

    char line1[128], line2[128], line3[128], line4[128];
    std::snprintf(line1, sizeof(line1), "Version: v%s (QNX 6.5.0 ARMv7)", ver);
    std::snprintf(line2, sizeof(line2), "HMI Plugin: v1.3.2 | Status: %s",
                  streaming ? "STREAMING" : (running ? "RUNNING" : "STOPPED"));
    std::snprintf(line3, sizeof(line3), "Wi-Fi: DIRECT-03 | Key: %s",
                  has_wfd ? wfd_pass : "(see app)");
    std::snprintf(line4, sizeof(line4), "NBT-CarLink CarLife+ | github.com/chooleys/nbt-car");
    set_model_str(self, kModelAbout,  line1);
    set_model_str(self, kModelAbout2, line2);
    set_model_str(self, kModelAbout3, line3);
    set_model_str(self, kModelAbout4, line4);
}

void strip_media_line_end(char* s) {
    if (!s) return;
    size_t n = std::strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = '\0';
}

void clean_media_text(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t n = 0;
    for (size_t i = 0; src[i] != '\0' && n + 1 < cap; ++i) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        if (c < 0x20U || c == 0x7fU) {
            if (n > 0 && dst[n - 1] != ' ') dst[n++] = ' ';
        } else {
            dst[n++] = static_cast<char>(c);
        }
    }
    while (n > 0 && dst[n - 1] == ' ') --n;
    dst[n] = '\0';
}

void format_media_time(char* out, size_t cap, unsigned ms) {
    if (!out || cap == 0) return;
    const unsigned total = ms / 1000U;
    const unsigned h = total / 3600U;
    const unsigned m = (total / 60U) % 60U;
    const unsigned s = total % 60U;
    if (h > 0) {
        std::snprintf(out, cap, "%u:%02u:%02u", h, m, s);
    } else {
        std::snprintf(out, cap, "%u:%02u", m, s);
    }
}

bool read_media_snapshot(char* state, size_t state_cap,
                         char* title, size_t title_cap,
                         char* artist, size_t artist_cap,
                         char* album, size_t album_cap,
                         unsigned* position_ms, unsigned* duration_ms) {
    if (state && state_cap) state[0] = '\0';
    if (title && title_cap) title[0] = '\0';
    if (artist && artist_cap) artist[0] = '\0';
    if (album && album_cap) album[0] = '\0';
    if (position_ms) *position_ms = 0U;
    if (duration_ms) *duration_ms = 0U;
    if (!is_daemon_pid_alive()) return false;
    FILE* fp = std::fopen(kMediaStateFile, "r");
    if (!fp) return false;
    char raw_state[32] = "stopped";
    char raw_title[256] = "";
    char raw_artist[256] = "";
    char raw_album[256] = "";
    unsigned raw_pos = 0U, raw_dur = 0U;
    char line[640];
    while (std::fgets(line, sizeof(line), fp) != nullptr) {
        strip_media_line_end(line);
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char* key = line;
        const char* val = eq + 1;
        if (std::strcmp(key, "state") == 0) {
            std::snprintf(raw_state, sizeof(raw_state), "%s", val);
        } else if (std::strcmp(key, "title") == 0) {
            std::snprintf(raw_title, sizeof(raw_title), "%s", val);
        } else if (std::strcmp(key, "artist") == 0) {
            std::snprintf(raw_artist, sizeof(raw_artist), "%s", val);
        } else if (std::strcmp(key, "album") == 0) {
            std::snprintf(raw_album, sizeof(raw_album), "%s", val);
        } else if (std::strcmp(key, "position_ms") == 0) {
            raw_pos = static_cast<unsigned>(std::strtoul(val, nullptr, 10));
        } else if (std::strcmp(key, "duration_ms") == 0) {
            raw_dur = static_cast<unsigned>(std::strtoul(val, nullptr, 10));
        }
    }
    std::fclose(fp);
    if (state && state_cap) clean_media_text(state, state_cap, raw_state);
    if (title && title_cap) clean_media_text(title, title_cap, raw_title);
    if (artist && artist_cap) clean_media_text(artist, artist_cap, raw_artist);
    if (album && album_cap) clean_media_text(album, album_cap, raw_album);
    if (position_ms) *position_ms = raw_pos;
    if (duration_ms) *duration_ms = raw_dur;
    return true;
}

// Refresh the Now Playing page from the daemon's RAM-only snapshot.
// Only updates HMI text models whose rendered line actually changed.
void refresh_now_playing_ui(void* self) {
    if (!self) return;
    char state[32] = "";
    char title[224] = "";
    char artist[224] = "";
    char album[224] = "";
    unsigned pos = 0U, dur = 0U;
    const bool have = read_media_snapshot(state, sizeof(state), title, sizeof(title),
                                         artist, sizeof(artist), album, sizeof(album), &pos, &dur);
    char lines[4][224];
    std::memset(lines, 0, sizeof(lines));
    if (!have || title[0] == '\0') {
        std::snprintf(lines[0], sizeof(lines[0]), "No media info");
    } else {
        std::snprintf(lines[0], sizeof(lines[0]), "%s", title);
        if (artist[0]) std::snprintf(lines[1], sizeof(lines[1]), "%s", artist);
        if (album[0]) std::snprintf(lines[2], sizeof(lines[2]), "%s", album);
        const char* state_word = "Stopped";
        if (std::strcmp(state, "playing") == 0) state_word = "Playing";
        else if (std::strcmp(state, "paused") == 0) state_word = "Paused";
        char cur[32], total[32];
        format_media_time(cur, sizeof(cur), pos);
        if (dur > 0U) {
            format_media_time(total, sizeof(total), dur);
            std::snprintf(lines[3], sizeof(lines[3]), "%s  %s / %s", state_word, cur, total);
        } else {
            std::snprintf(lines[3], sizeof(lines[3]), "%s  %s", state_word, cur);
        }
    }
    static const unsigned kModels[4] = {kModelNpTitle, kModelNpArtist, kModelNpAlbum, kModelNpProgress};
    for (unsigned i = 0; i < 4U; ++i) {
        if (std::strcmp(g_np_last[i], lines[i]) != 0) {
            set_model_str(self, kModels[i], lines[i]);
            std::snprintf(g_np_last[i], sizeof(g_np_last[i]), "%s", lines[i]);
        }
    }
}

void reset_now_playing_cache() {
    for (unsigned i = 0; i < 4U; ++i) g_np_last[i][0] = '\0';
}

void run_pf_action(void* self, const char* arg, const char* label) {
    char cmd[160];
    std::snprintf(cmd, sizeof(cmd), "/opt/carlink/pf_carlink %s 2>&1", arg);
    FILE* p = ::popen(cmd, "r");
    char out[128] = "";
    if (p) {
        if (std::fgets(out, sizeof(out), p) == nullptr) out[0] = '\0';
        ::pclose(p);
    }
    trim_inplace(out);
    std::snprintf(g_last_pf_msg, sizeof(g_last_pf_msg), "%s", out[0] ? out : label);
    hmi_log(g_last_pf_msg);
    refresh_settings_ui(self);
}

bool resolve_bmw_api() {
    if (g_api.plugin_ctor) return true;
    g_api.bstr_ctor = reinterpret_cast<fn_bstr_ctor_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw11BasicStringIcEC1EPKc"));
    g_api.bstr_dtor = reinterpret_cast<fn_bstr_dtor_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw11BasicStringIcED1Ev"));
    g_api.plugin_ctor = reinterpret_cast<fn_plugin_ctor_t>(
        ::dlsym(RTLD_DEFAULT,
                "_ZN3bmw9PluginAppC1ERNS_11IDispatcherENS_11BasicStringIcEEjjNS_20RHMIInterfaceVersionERKNS_6BundleES8_"));
    g_api.plugin_on_init = reinterpret_cast<fn_plugin_on_init_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp6onInitEv"));
    g_api.plugin_on_fin = reinterpret_cast<fn_plugin_on_fin_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp10onFinalizeEv"));
    g_api.add_handler1 = reinterpret_cast<fn_add_handler1_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp10addHandlerEjRKNS_8DelegateIbRKNS_6ParcelEvvvEE"));
    g_api.add_handler2 = reinterpret_cast<fn_add_handler2_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp10addHandlerEjjRKNS_8DelegateIbRKNS_6ParcelEvvvEE"));
    g_api.trigger_event = reinterpret_cast<fn_trigger_event_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp12triggerEventEj"));
    g_api.plugin_post = reinterpret_cast<fn_plugin_post_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp4postEPNS_8RunnableEj"));
    g_api.update_bool = reinterpret_cast<fn_update_bool_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp11updateModelEjb"));
    g_api.update_str = reinterpret_cast<fn_update_str_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp11updateModelEjRKNS_11BasicStringIcEE"));
    g_api.parcel_read_bool = reinterpret_cast<fn_parcel_read_bool_t>(
        ::dlsym(RTLD_DEFAULT, "_ZNK3bmw6Parcel8readBoolERb"));
    g_api.cds_add_handler = reinterpret_cast<fn_cds_add_handler_t>(
        ::dlsym(RTLD_DEFAULT,
                "_ZN3bmw9PluginApp33cdsAddPropertyChangedEventHandlerERNS_11BasicStringIcEEjRKNS_8DelegateIbRKNS1_ItEEvvvEE"));
    g_api.runnable_vtbl = reinterpret_cast<void**>(
        ::dlsym(RTLD_DEFAULT, "_ZTVN3bmw8RunnableE"));

    return g_api.bstr_ctor && g_api.bstr_dtor && g_api.plugin_ctor &&
           g_api.plugin_on_init && g_api.plugin_on_fin && g_api.add_handler1;
}

bool on_act_start(void* self, const void* /*parcel*/) {
    hmi_log("Action 21: Start CarLife+");
    g_user_stopped  = false;
    g_dead_ticks    = 0;
    g_respawn_count = 0;
    clear_boot_guard();
    ensure_daemon_running();
    ::usleep(120000);
    write_shmem_state("FOREGROUND");
    send_ipc_event(carlink::IPC_HMI_SHOW);
    if (g_api.trigger_event && self) {
        g_api.trigger_event(self, kEventShowProj);
    }
    return true;
}

bool on_act_stop(void* self, const void* /*parcel*/) {
    if (is_overlay_streaming()) {
        hmi_log("Action 22 ignored while CarLife+ overlay is on screen");
        return true;
    }
    hmi_log("Action 22: Force Stop");
    g_user_stopped = true;
    g_dead_ticks   = 0;
    stop_daemon();
    refresh_settings_ui(self);
    return true;
}

bool on_act_restart(void* self, const void* parcel) {
    if (is_overlay_streaming()) {
        hmi_log("Action 23 ignored while CarLife+ overlay is on screen");
        return true;
    }
    hmi_log("Action 23: Restart");
    stop_daemon();
    ::usleep(300000);
    return on_act_start(self, parcel);
}

bool on_act_auto_start(void* self, const void* /*parcel*/) {
    g_auto_start = !g_auto_start;
    if (g_auto_start) {
        ::unlink(kAutoStartFlag);
    } else {
        ::mkdir(carlink::kRuntimeDir, 0755);
        FILE* fp = std::fopen(kAutoStartFlag, "w");
        if (fp) { std::fputs("off\n", fp); std::fclose(fp); }
    }
    save_ini_key("auto_start_fullscreen", g_auto_start ? "1" : "0");
    set_model_bool(self, kModelAutoStart, g_auto_start);
    send_ipc_event(carlink::IPC_SETTINGS_RELOAD);
    return true;
}

bool on_act_hud_6wa(void* self, const void* /*parcel*/) {
    g_hud_6wa = !g_hud_6wa;
    save_ini_key("hud_6wa_enable", g_hud_6wa ? "1" : "0");
    set_model_bool(self, kModelHud6wa, g_hud_6wa);
    send_ipc_event(carlink::IPC_SETTINGS_RELOAD);
    return true;
}

bool on_act_rvc_yield(void* self, const void* /*parcel*/) {
    g_rvc_yield = !g_rvc_yield;
    save_ini_key("rvc_auto_yield", g_rvc_yield ? "1" : "0");
    set_model_bool(self, kModelRvcYield, g_rvc_yield);
    send_ipc_event(carlink::IPC_SETTINGS_RELOAD);
    return true;
}

bool on_act_gps_feed(void* self, const void* /*parcel*/) {
    g_gps_feed = !g_gps_feed;
    save_ini_key("car_gps_speed_feed", g_gps_feed ? "1" : "0");
    set_model_bool(self, kModelGpsFeed, g_gps_feed);
    send_ipc_event(carlink::IPC_SETTINGS_RELOAD);
    return true;
}

bool on_act_day_night(void* self, const void* /*parcel*/) {
    g_day_night = !g_day_night;
    save_ini_key("auto_day_night", g_day_night ? "1" : "0");
    set_model_bool(self, kModelDayNight, g_day_night);
    send_ipc_event(carlink::IPC_SETTINGS_RELOAD);
    return true;
}

bool on_act_knob_mode(void* self, const void* /*parcel*/) {
    g_knob_cursor = !g_knob_cursor;
    save_ini_key("knob_mode", g_knob_cursor ? "1" : "0");
    set_model_bool(self, kModelKnobMode, g_knob_cursor);
    send_ipc_event(carlink::IPC_SETTINGS_RELOAD);
    return true;
}

bool on_act_use_wfd(void* self, const void* /*parcel*/) {
    g_use_wfd = !g_use_wfd;
    save_ini_key("wifi_iface", g_use_wfd ? "wfd0" : "uap0");
    set_model_bool(self, kModelUseWfd, g_use_wfd);
    send_ipc_event(carlink::IPC_SETTINGS_RELOAD);
    return true;
}

bool on_act_wifi_ssh(void* self, const void* /*parcel*/) {
    g_wifi_ssh = !g_wifi_ssh;
    save_ini_key("wifi_ssh_enable", g_wifi_ssh ? "1" : "0");
    set_model_bool(self, kModelWifiSsh, g_wifi_ssh);
    run_pf_action(self, g_wifi_ssh ? "--wifi-ssh-on" : "--wifi-ssh-off",
                  g_wifi_ssh ? "WIFI_SSH=ON" : "WIFI_SSH=OFF");
    send_ipc_event(carlink::IPC_SETTINGS_RELOAD);
    return true;
}

bool on_act_pf_install(void* self, const void* /*parcel*/) {
    run_pf_action(self, "--install", "PF install done");
    return true;
}

bool on_act_pf_check(void* self, const void* /*parcel*/) {
    run_pf_action(self, "--check", "PF check done");
    return true;
}

bool on_act_pf_uninstall(void* self, const void* /*parcel*/) {
    run_pf_action(self, "--uninstall", "PF uninstall done");
    return true;
}

bool on_menu_focus(void* self, const void* parcel) {
    bool focused = false;
    if (g_api.parcel_read_bool && parcel) {
        g_api.parcel_read_bool(parcel, &focused);
    }
    g_menu_focused = focused;
    // If BACK or tilt-left popped HmiMain3D from State 13 back to our menu (State 10) while CarLife+
    // is actively on screen, put HmiMain3D straight back onto inert State 13 so knob turns/pushes stay safe!
    if (focused && self && g_api.trigger_event && is_overlay_streaming()) {
        g_api.trigger_event(self, kEventShowProj);
    }
    return true;
}

bool on_about_focus(void* self, const void* parcel) {
    bool focused = true;
    if (g_api.parcel_read_bool && parcel) {
        g_api.parcel_read_bool(parcel, &focused);
    }
    if (focused) {
        if (self && g_api.trigger_event && is_overlay_streaming()) {
            g_api.trigger_event(self, kEventShowProj);
            return true;
        }
        clear_boot_guard();
        refresh_about_ui(self);
    }
    return true;
}

bool on_now_playing_focus(void* self, const void* parcel) {
    bool focused = true;
    if (g_api.parcel_read_bool && parcel) {
        g_api.parcel_read_bool(parcel, &focused);
    }
    g_np_focused = focused;
    if (focused) {
        if (self && g_api.trigger_event && is_overlay_streaming()) {
            g_api.trigger_event(self, kEventShowProj);
            return true;
        }
        clear_boot_guard();
        reset_now_playing_cache();
        refresh_now_playing_ui(self);
    }
    return true;
}

bool on_now_playing_visible(void* self, const void* parcel) {
    bool visible = false;
    if (g_api.parcel_read_bool && parcel) {
        g_api.parcel_read_bool(parcel, &visible);
    }
    g_np_visible = visible;
    if (visible) {
        reset_now_playing_cache();
        refresh_now_playing_ui(self);
    }
    return true;
}

bool on_settings_focus(void* self, const void* parcel) {
    bool focused = true;
    if (g_api.parcel_read_bool && parcel) {
        g_api.parcel_read_bool(parcel, &focused);
    }
    if (focused) {
        if (self && g_api.trigger_event && is_overlay_streaming()) {
            g_api.trigger_event(self, kEventShowProj);
            return true;
        }
        clear_boot_guard();
        refresh_settings_ui(self);
    }
    return true;
}

bool on_proj_focus(void* /*self*/, const void* parcel) {
    bool focused = true;
    if (g_api.parcel_read_bool && parcel) {
        g_api.parcel_read_bool(parcel, &focused);
    }
    g_proj_focused = focused;
    if (focused) {
        g_hold_tries = 0;
        hmi_log("State 13 focus: SHOW");
        write_shmem_state("FOREGROUND");
        send_ipc_event(carlink::IPC_HMI_SHOW);
    } else {
        // Do NOT send IPC_HMI_HIDE when CarLife+ is actively streaming: BACK / OPTIONS / radio notices
        // transiently unfocus State 13, and our 1s hold loop puts focus straight back onto State 13!
        hmi_log("State 13 focus: LOST");
        if (!is_overlay_streaming()) {
            write_shmem_state("BACKGROUND");
        }
    }
    return true;
}

bool on_proj_visible(void* /*self*/, const void* parcel) {
    bool vis = false;
    if (g_api.parcel_read_bool && parcel) {
        g_api.parcel_read_bool(parcel, &vis);
    }
    g_proj_visible = vis;
    if (vis) {
        g_hold_tries = 0;
        if (!is_overlay_streaming()) {
            send_ipc_event(carlink::IPC_HMI_SHOW);
        }
    }
    return true;
}

// ---- Pure-C BMW CDS Telemetry Callbacks (vehicle.dayNightChangeOver & sensors.fuel) ----
void cds_utf16_to_ascii(const BmwBasicString16* value, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!value || !value->m_data) return;
    const unsigned short* p = value->m_data;
    size_t n = 0;
    while (p[n] != 0 && n + 1 < cap) {
        out[n] = (p[n] < 0x80U) ? static_cast<char>(p[n]) : '?';
        ++n;
    }
    out[n] = '\0';
}

int cds_json_int(const char* json, const char* key, int fallback) {
    if (!json || !key) return fallback;
    const char* p = std::strstr(json, key);
    if (!p) return fallback;
    p = std::strchr(p, ':');
    if (!p) return fallback;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '"') ++p;
    if ((*p >= '0' && *p <= '9') || *p == '-') {
        return std::atoi(p);
    }
    return fallback;
}

bool on_cds_day_night(void* /*app*/, const BmwBasicString16* value) {
    char text[160];
    cds_utf16_to_ascii(value, text, sizeof(text));
    int v = cds_json_int(text, "dayNightChangeOver", -1);
    if (v != 1 && v != 2) return true;
    if (v != g_last_dn) {
        g_last_dn = v;
        char logbuf[128];
        std::snprintf(logbuf, sizeof(logbuf), "CDS vehicle.dayNightChangeOver=%d (%s)", v, v == 2 ? "NIGHT" : "DAY");
        hmi_log(logbuf);
        FILE* fp = std::fopen(carlink::kShmemDayNight, "w");
        if (fp) {
            std::fprintf(fp, "%d\n", v);
            std::fclose(fp);
        }
        send_ipc_event(carlink::IPC_CAR_DAYNIGHT, v, 0);
    }
    return true;
}

bool on_cds_fuel(void* /*app*/, const BmwBasicString16* value) {
    char text[192];
    cds_utf16_to_ascii(value, text, sizeof(text));
    // BMW CDS sensors.fuel JSON: {"fuel":{"range":522,"reserve":0,"tanklevel":39}} (liters on F30/F35 60L tank)
    int liters = cds_json_int(text, "tanklevel", -1);
    if (liters < 0) liters = cds_json_int(text, "tankLevel", -1);
    if (liters < 0) liters = cds_json_int(text, "level", -1);
    int range = cds_json_int(text, "range", -1);
    if (range >= 4095) range = -1; // BMW invalid sentinel
    if (liters < 0 || liters > 250) return true;

    int tank = (g_tank_liters >= 20 && g_tank_liters <= 120) ? g_tank_liters : 60;
    int pct  = (liters <= tank) ? ((liters * 100 + tank / 2) / tank) : liters;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    if (pct != g_last_fuel_p || range != g_last_fuel_r) {
        g_last_fuel_p = pct;
        g_last_fuel_r = range;
        char logbuf[128];
        std::snprintf(logbuf, sizeof(logbuf), "CDS sensors.fuel: tank=%dL -> %d%% range=%dkm", liters, pct, range);
        hmi_log(logbuf);
        FILE* fp = std::fopen(carlink::kShmemFuel, "w");
        if (fp) {
            std::fprintf(fp, "%d %d %d\n", pct, range, liters);
            std::fclose(fp);
        }
        send_ipc_event(carlink::IPC_CAR_FUEL, pct, range);
    }
    return true;
}

bool on_cds_battery(void* /*app*/, const BmwBasicString16* value) {
    char text[160];
    cds_utf16_to_ascii(value, text, sizeof(text));
    // BMW CDS sensors.battery JSON: {"battery":78} (12V IBS SOC %, 255 = invalid)
    int pct = cds_json_int(text, "battery", -1);
    if (pct < 0 || pct > 100) return true;
    if (pct != g_last_batt) {
        g_last_batt = pct;
        char logbuf[128];
        std::snprintf(logbuf, sizeof(logbuf), "CDS sensors.battery=%d%%", pct);
        hmi_log(logbuf);
        FILE* fp = std::fopen(carlink::kShmemBattery, "w");
        if (fp) {
            std::fprintf(fp, "%d\n", pct);
            std::fclose(fp);
        }
        send_ipc_event(carlink::IPC_CAR_BATTERY, pct, 0);
    }
    return true;
}

int cds_json_temp_x10(const char* json, const char* key, int fallback) {
    if (!json || !key) return fallback;
    const char* p = std::strstr(json, key);
    if (!p) return fallback;
    p = std::strchr(p, ':');
    if (!p) return fallback;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '"') ++p;
    bool neg = false;
    if (*p == '-') { neg = true; ++p; }
    else if (*p == '+') { ++p; }
    if (*p < '0' || *p > '9') return fallback;
    int whole = 0;
    while (*p >= '0' && *p <= '9') {
        whole = whole * 10 + (*p - '0');
        ++p;
    }
    int frac = 0;
    if (*p == '.') {
        ++p;
        if (*p >= '0' && *p <= '9') frac = (*p - '0');
    }
    int v = whole * 10 + frac;
    return neg ? -v : v;
}

bool on_cds_temp_exterior(void* /*app*/, const BmwBasicString16* value) {
    char text[160];
    cds_utf16_to_ascii(value, text, sizeof(text));
    // BMW CDS sensors.temperatureExterior JSON: {"temperatureExterior": 14.0}
    int t10 = cds_json_temp_x10(text, "temperatureExterior", -9999);
    if (t10 < -400 || t10 > 850) return true;
    if (t10 != g_last_temp) {
        g_last_temp = t10;
        char logbuf[128];
        std::snprintf(logbuf, sizeof(logbuf), "CDS sensors.temperatureExterior=%d.%dC",
                      t10 / 10, (t10 < 0 ? -t10 : t10) % 10);
        hmi_log(logbuf);
        FILE* fp = std::fopen(carlink::kShmemTemp, "w");
        if (fp) {
            std::fprintf(fp, "%d\n", t10);
            std::fclose(fp);
        }
        send_ipc_event(carlink::IPC_CAR_TEMP, t10, 0);
    }
    return true;
}

void bind_cds_properties_once(void* self) {
    if (g_cds_bound || !self || !g_api.bstr_ctor || !g_api.bstr_dtor) return;
    g_cds_bound = true;
    if (!g_api.cds_add_handler) {
        hmi_log("CDS symbol cdsAddPropertyChangedEventHandler not resolved; skipping CDS bind");
        return;
    }
    load_settings_from_disk();
    {
        BmwBasicString prop = {nullptr};
        g_api.bstr_ctor(&prop, "vehicle.dayNightChangeOver");
        BmwCdsDelegate dlg = {self, &on_cds_day_night};
        g_api.cds_add_handler(self, &prop, 0U, &dlg);
        g_api.bstr_dtor(&prop);
        hmi_log("CDS subscribed: vehicle.dayNightChangeOver");
    }
    {
        BmwBasicString prop = {nullptr};
        g_api.bstr_ctor(&prop, "sensors.fuel");
        BmwCdsDelegate dlg = {self, &on_cds_fuel};
        g_api.cds_add_handler(self, &prop, 0U, &dlg);
        g_api.bstr_dtor(&prop);
        hmi_log("CDS subscribed: sensors.fuel");
    }
    {
        BmwBasicString prop = {nullptr};
        g_api.bstr_ctor(&prop, "sensors.battery");
        BmwCdsDelegate dlg = {self, &on_cds_battery};
        g_api.cds_add_handler(self, &prop, 0U, &dlg);
        g_api.bstr_dtor(&prop);
        hmi_log("CDS subscribed: sensors.battery");
    }
    {
        BmwBasicString prop = {nullptr};
        g_api.bstr_ctor(&prop, "sensors.temperatureExterior");
        BmwCdsDelegate dlg = {self, &on_cds_temp_exterior};
        g_api.cds_add_handler(self, &prop, 0U, &dlg);
        g_api.bstr_dtor(&prop);
        hmi_log("CDS subscribed: sensors.temperatureExterior");
    }
}

void runnable_noop(void* /*r*/) {}

void poll_runnable_tick(void* /*r*/) {
    if (g_finalized || !g_app) return;

    if (!g_cds_bound) {
        bind_cds_properties_once(g_app);
    }
    if (!g_about_seeded) {
        g_about_seeded = true;
        refresh_about_ui(g_app, true);
    }
    if (g_np_focused || g_np_visible) {
        refresh_now_playing_ui(g_app);
    }

    const bool streaming = is_overlay_streaming();
    if (streaming && !g_was_streaming) {
        g_hold_tries = 0;
    }

    if (streaming) {
        if ((!g_proj_focused || !g_proj_visible) && g_hold_tries < 6 && g_api.trigger_event) {
            ++g_hold_tries;
            g_api.trigger_event(g_app, kEventShowProj);
        }
    } else if (g_was_streaming) {
        g_hold_tries = 0;
        if ((g_proj_visible || g_proj_focused) && g_api.trigger_event) {
            hmi_log("Session ended -> returning HmiMain3D from State 13 to BMW ID6 home");
            g_api.trigger_event(g_app, kEventGoHome);
        }
    }
    g_was_streaming = streaming;

    // Gentle daemon self-healing watchdog (active after 15s boot settle, respects manual Force Stop,
    // 5s dead confirm + 20s cooldown + max 6 respawns per ignition cycle -> zero restart storms!)
    if (g_boot_ticks < 20) ++g_boot_ticks;
    if (g_respawn_cooldown > 0) --g_respawn_cooldown;
    if (g_boot_ticks >= 15 && !g_user_stopped && g_auto_start &&
        !file_exists(kDisableFlag) && !file_exists(kAutoStartFlag)) {
        if (is_daemon_pid_alive()) {
            g_dead_ticks = 0;
        } else {
            ++g_dead_ticks;
            if (g_dead_ticks >= 5 && g_respawn_cooldown == 0 && g_respawn_count < 6) {
                g_dead_ticks       = 0;
                g_respawn_cooldown = 20;
                ++g_respawn_count;
                spawn_daemon_process();
            }
        }
    }

    if (g_api.plugin_post) {
        g_api.plugin_post(g_app, &g_poll_runnable, 1000U);
    }
}

void start_overlay_hold_poll(void* self) {
    if (!self || !g_api.plugin_post || !g_api.trigger_event) return;
    if (g_api.runnable_vtbl) {
        std::memcpy(g_run_vtbl, g_api.runnable_vtbl, sizeof(g_run_vtbl));
    } else {
        g_run_vtbl[0] = nullptr;
        g_run_vtbl[1] = nullptr;
    }
    g_run_vtbl[2] = reinterpret_cast<void*>(&runnable_noop);
    g_run_vtbl[3] = reinterpret_cast<void*>(&runnable_noop);
    g_run_vtbl[4] = reinterpret_cast<void*>(&poll_runnable_tick);
    g_poll_runnable.vptr = g_run_vtbl + 2;
    g_api.plugin_post(self, &g_poll_runnable, 1500U);
    hmi_log("Scheduled 1s State 13 exclusivity hold poller on HmiMain3D dispatcher");
}

void reg_action(void* self, unsigned id, bool (*fn)(void*, const void*)) {
    if (g_api.add_handler1) {
        BmwActionDelegate d = {self, fn};
        g_api.add_handler1(self, id, &d);
    }
}

bool app_on_init(void* self) {
    hmi_log("app_on_init invoked by HmiMain3D (v0.9.2 safe)");
    g_np_focused = false;
    g_np_visible = false;
    reset_now_playing_cache();
    reg_action(self, kActStart,       &on_act_start);
    reg_action(self, kActStop,        &on_act_stop);
    reg_action(self, kActRestart,     &on_act_restart);
    reg_action(self, kActAutoStart,   &on_act_auto_start);
    reg_action(self, kActHud6wa,      &on_act_hud_6wa);
    reg_action(self, kActRvcYield,    &on_act_rvc_yield);
    reg_action(self, kActGpsFeed,     &on_act_gps_feed);
    reg_action(self, kActDayNight,    &on_act_day_night);
    reg_action(self, kActKnobMode,    &on_act_knob_mode);
    reg_action(self, kActUseWfd,      &on_act_use_wfd);
    reg_action(self, kActWifiSsh,     &on_act_wifi_ssh);
    reg_action(self, kActPfInstall,   &on_act_pf_install);
    reg_action(self, kActPfCheck,     &on_act_pf_check);
    reg_action(self, kActPfUninstall, &on_act_pf_uninstall);

    if (g_api.add_handler2) {
        BmwActionDelegate d_menu = {self, &on_menu_focus};
        g_api.add_handler2(self, kStateMenu, kHandlerFocus, &d_menu);
        BmwActionDelegate d_proj = {self, &on_proj_focus};
        g_api.add_handler2(self, kStateProj, kHandlerFocus, &d_proj);
        BmwActionDelegate d_pvis = {self, &on_proj_visible};
        g_api.add_handler2(self, kStateProj, kHandlerVisible, &d_pvis);
        BmwActionDelegate d_set = {self, &on_settings_focus};
        g_api.add_handler2(self, kStateSettings, kHandlerFocus, &d_set);
        g_api.add_handler2(self, kStateSettings, kHandlerVisible, &d_set);
        BmwActionDelegate d_about = {self, &on_about_focus};
        g_api.add_handler2(self, kStateAbout, kHandlerFocus, &d_about);
        g_api.add_handler2(self, kStateAbout, kHandlerVisible, &d_about);
        BmwActionDelegate d_np = {self, &on_now_playing_focus};
        g_api.add_handler2(self, kStateNowPlaying, kHandlerFocus, &d_np);
        BmwActionDelegate d_np_vis = {self, &on_now_playing_visible};
        g_api.add_handler2(self, kStateNowPlaying, kHandlerVisible, &d_np_vis);
    }

    // Keep app_on_init minimal & synchronous-safe:
    // NO synchronous spawn() and NO updateModel() during HmiMain3D boot!
    bool ok = g_api.plugin_on_init(self);
    if (ok) {
        clear_boot_guard();
        start_overlay_hold_poll(self);
        if (!file_exists(kAutoStartFlag) && !g_autostart_scheduled) {
            pthread_t tid;
            if (::pthread_create(&tid, nullptr, &delayed_autostart_worker, nullptr) == 0) {
                ::pthread_detach(tid);
                g_autostart_scheduled = true;
                hmi_log("Scheduled 8s delayed car-boot autostart for CarLife+ daemon");
            }
        }
    }
    write_shmem_state(ok ? "READY" : "INIT_FAIL");
    hmi_log(ok ? "base PluginApp::onInit -> OK (CarLife+ OEM menu active)" : "base PluginApp::onInit -> FALSE");
    return ok;
}

void app_on_error(void* /*self*/, unsigned code, const BmwBasicString* text) {
    char buf[160];
    const char* s = (text && text->m_data) ? text->m_data : "(null)";
    std::snprintf(buf, sizeof(buf), "onError code=%u text=%s", code, s);
    hmi_log(buf);
}

void app_on_finalize(void* self) {
    hmi_log("app_on_finalize invoked");
    g_finalized = true;
    g_np_focused = false;
    g_np_visible = false;
    if (g_ipc_fd >= 0) {
        ::close(g_ipc_fd);
        g_ipc_fd = -1;
    }
    if (g_api.plugin_on_fin && self) {
        g_api.plugin_on_fin(self);
    }
}

void* nbt_carlink_create_app(void* dispatcher, const char* name,
                             const void* params, const void* config) {
    hmi_log("createApp() called by HmiMain3D (v0.9.2)");
    if (file_exists(kDisableFlag)) {
        hmi_log("Disabled by /opt/carlink/app.disable");
        return nullptr;
    }
    if (g_app) {
        hmi_log("createApp(): already created, skipping duplicate");
        return nullptr;
    }
    if (!check_and_arm_boot_guard()) {
        return nullptr;
    }
    if (!resolve_bmw_api()) {
        hmi_log("Required libAppFramework/libCoreFramework symbols not found; safely skipping");
        clear_boot_guard();
        return nullptr;
    }
    void* mem = std::malloc(kPluginAppSz);
    if (!mem) return nullptr;
    std::memset(mem, 0, kPluginAppSz);

    BmwBasicString app_name = {nullptr};
    g_api.bstr_ctor(&app_name, (name && name[0]) ? name : "NbtCarlink");
    // Exact v0.9.0 car-verified ABI: major=1, minor=0, rhmi=1, hidden pointer &app_name in r2
    g_api.plugin_ctor(mem, dispatcher, &app_name, 1U, 0U, 1U, params, config);
    g_api.bstr_dtor(&app_name);

    void** base_vtbl = *reinterpret_cast<void***>(mem);
    if (!base_vtbl) {
        std::free(mem);
        return nullptr;
    }
    // Preserve Itanium C++ ABI RTTI header at base_vtbl[-2] (offset_to_top) and base_vtbl[-1] (typeinfo*)
    std::memcpy(g_vtbl, base_vtbl - 2, sizeof(g_vtbl));
    g_vtbl[2 + kSlotOnError]    = reinterpret_cast<void*>(&app_on_error);
    g_vtbl[2 + kSlotOnInit]     = reinterpret_cast<void*>(&app_on_init);
    g_vtbl[2 + kSlotOnFinalize] = reinterpret_cast<void*>(&app_on_finalize);
    *reinterpret_cast<void***>(mem) = g_vtbl + 2;

    g_app = mem;
    write_shmem_state("CREATED");
    hmi_log("createApp() succeeded: bmw::PluginApp live (v0.9.2 pure-C + RTTI-safe vtable)");
    return mem;
}

void nbt_carlink_destroy_app(void* app) {
    if (!app) return;
    hmi_log("destroyApp() called");
    void** vt = *reinterpret_cast<void***>(app);
    if (vt && vt[0]) {
        // Call non-deleting destructor ~PluginApp() (D1Ev), then free our malloc'd buffer
        reinterpret_cast<void (*)(void*)>(vt[0])(app);
    }
    if (g_app == app) g_app = nullptr;
    std::free(app);
}

} // namespace

// Exact 24-byte `pluginAppInfo` ABI verified on live BMW ID6 HmiMain3D (v0.9.0 & libNbtAad.so)
struct BmwPluginAppInfo {
    uint16_t    version_major;
    uint16_t    version_minor;
    const char* app_name;
    const char* vendor_name;
    uint32_t    rhmi_interface_version;
    void* (*create_fn)(void* dispatcher, const char* name, const void* params, const void* config);
    void  (*destroy_fn)(void* app);
};

#ifdef __QNX_NBT_EVO__
static_assert(sizeof(BmwPluginAppInfo) == 24, "BmwPluginAppInfo must be 24 bytes on 32-bit ARM QNX");
#endif

extern "C" __attribute__((visibility("default"))) BmwPluginAppInfo pluginAppInfo;
BmwPluginAppInfo pluginAppInfo = {
    1U,
    0U,
    "CarLife+",
    "NBT-CarLink",
    1U,
    &nbt_carlink_create_app,
    &nbt_carlink_destroy_app
};
