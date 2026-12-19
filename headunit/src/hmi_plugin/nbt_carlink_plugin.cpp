#include "carlink_ipc.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <fcntl.h>
#include <new>
#include <signal.h>
#include <string>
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
 * Live BMW NBT EVO (ID5/ID6) HmiMain3D PluginApp: libNbtCarlink.so
 *
 * Deployed to: /opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so
 * Paired with: NbtCarlink.manifest (Etch ID 211), NbtCarlink.xml (entryButtonFocusID=32753),
 *              NbtCarlink_ALL_Texts.zip, NbtCarlink_ALL_Images.zip.
 *
 * - Uses QNX spawn() (thread-safe inside HmiMain3D, never fork()) to auto-start nbt-carlinkd.
 * - Full interactive Settings page (State 14): checkboxes 83/87/91, PF buttons 411/412/413,
 *   and live status + BMW 5GHz Wi-Fi Hotspot SSID/Passphrase display on label model 430!
 */
namespace {

static const char* const kHmiLogFile     = "/dev/shmem/nbt-carlink-hmi.log";
static const char* const kDisableFlag    = "/opt/carlink/app.disable";
static const char* const kAutoStartFlag  = "/var/opt/carlink/auto_start.off";
static const size_t      kPluginAppSz    = 0x200;

// Verified BMW PluginApp vtable slots (libAppFramework.A.so)
static const size_t kSlotOnError    = 21;
static const size_t kSlotOnInit     = 22;
static const size_t kSlotOnFinalize = 23;

// Matching NbtCarlink.xml IDs
static const unsigned kActStart       = 21;
static const unsigned kActStop        = 22;
static const unsigned kActRestart     = 23;
static const unsigned kActAutoStart   = 83;
static const unsigned kModelAutoStart = 84;
static const unsigned kActKnobMode    = 87;
static const unsigned kModelKnobMode  = 88;
static const unsigned kActUseWfd      = 91;
static const unsigned kModelUseWfd    = 92;
static const unsigned kActPfInstall   = 411;
static const unsigned kActPfCheck     = 412;
static const unsigned kActPfUninstall = 413;
static const unsigned kModelStatus    = 430;

static const unsigned kEventShowProj  = 52; // focusEvent 52 -> hmiState 13 (fullscreen inert)
static const unsigned kStateProj      = 13;
static const unsigned kStateSettings  = 14;
static const unsigned kHandlerFocus   = 1;

struct BmwBasicString {
    char* m_data;
};

struct BmwActionDelegate {
    void* object;
    bool (*stub)(void* object, const void* parcel);
};

// Exact BMW libAppFramework / libCoreFramework C++ ABI function pointers (ARM Itanium EABI)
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
typedef void (*fn_update_bool_t)(void* self, unsigned model_id, bool value);
typedef void (*fn_update_str_t)(void* self, unsigned model_id, const BmwBasicString* text);
typedef void (*fn_parcel_read_bool_t)(const void* parcel, bool* out_val);

struct BmwApi {
    fn_bstr_ctor_t        bstr_ctor;
    fn_bstr_dtor_t        bstr_dtor;
    fn_plugin_ctor_t      plugin_ctor;
    fn_plugin_on_init_t   plugin_on_init;
    fn_plugin_on_fin_t    plugin_on_fin;
    fn_add_handler1_t     add_handler1;
    fn_add_handler2_t     add_handler2;
    fn_trigger_event_t    trigger_event;
    fn_update_bool_t      update_bool;
    fn_update_str_t       update_str;
    fn_parcel_read_bool_t parcel_read_bool;
};

BmwApi g_api = {};
void*  g_app = nullptr;
void*  g_vtbl[40] = {};
int    g_ipc_fd = -1;

bool   g_auto_start  = true;
bool   g_knob_cursor = false;
bool   g_use_wfd     = false;
char   g_last_pf_msg[96] = "";

void hmi_log(const char* msg) {
    FILE* fp = std::fopen(kHmiLogFile, "a");
    if (fp) {
        std::fprintf(fp, "[%ld] %s\n", static_cast<long>(std::time(nullptr)), msg);
        std::fclose(fp);
    }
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

std::string trim_str(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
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

bool read_bmw_wifi_ap(std::string* out_ssid, std::string* out_pass) {
    static const char* const kPaths[] = {
        "/var/opt/conn/carplay/iap2.cfg",
        "/fs/sda1/opt/conn/carplay/iap2.cfg",
        "/var/opt/conn/carplay/iap2_Wifi.cfg"
    };
    for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); ++i) {
        FILE* fp = std::fopen(kPaths[i], "r");
        if (!fp) continue;
        char line[256];
        bool in_wifi = false;
        std::string ssid, pass;
        while (std::fgets(line, sizeof(line), fp)) {
            std::string s = trim_str(line);
            if (s.empty() || s[0] == '#' || s[0] == ';') continue;
            if (s[0] == '[') {
                in_wifi = (s == "[WiFi]" || s == "[Wifi]" || s == "[wifi]");
                continue;
            }
            if (!in_wifi) continue;
            size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            std::string k = trim_str(s.substr(0, eq));
            std::string v = trim_str(s.substr(eq + 1));
            if (k == "SSID") ssid = v;
            else if (k == "Passphrase") pass = v;
        }
        std::fclose(fp);
        if (!ssid.empty()) {
            if (out_ssid) *out_ssid = ssid;
            if (out_pass) *out_pass = pass;
            return true;
        }
    }
    return false;
}

void load_settings_from_disk() {
    g_auto_start  = !file_exists(kAutoStartFlag);
    g_knob_cursor = false;
    g_use_wfd     = false;

    FILE* fp = std::fopen(carlink::kDefaultConfig, "r");
    if (!fp) return;
    char line[256];
    while (std::fgets(line, sizeof(line), fp)) {
        std::string s = trim_str(line);
        if (s.empty() || s[0] == '#' || s[0] == ';' || s[0] == '[') continue;
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim_str(s.substr(0, eq));
        std::string v = trim_str(s.substr(eq + 1));
        if (k == "knob_mode") g_knob_cursor = (std::atoi(v.c_str()) != 0);
        else if (k == "wifi_iface") g_use_wfd = (v == "wfd0");
    }
    std::fclose(fp);
}

void save_ini_key(const char* key, const char* val) {
    std::string content;
    bool replaced = false;
    FILE* fp = std::fopen(carlink::kDefaultConfig, "r");
    if (fp) {
        char line[256];
        while (std::fgets(line, sizeof(line), fp)) {
            std::string s = trim_str(line);
            size_t eq = s.find('=');
            if (eq != std::string::npos && trim_str(s.substr(0, eq)) == key) {
                content += std::string(key) + " = " + val + "\n";
                replaced = true;
            } else {
                content += line;
            }
        }
        std::fclose(fp);
    }
    if (!replaced) {
        content += std::string(key) + " = " + val + "\n";
    }
    ::mkdir(carlink::kRuntimeDir, 0755);
    FILE* out = std::fopen(carlink::kDefaultConfig, "w");
    if (out) {
        std::fwrite(content.data(), 1, content.size(), out);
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

void ensure_daemon_running() {
    if (ensure_ipc_connected()) return;
    if (!file_exists("/opt/carlink/nbt-carlinkd")) return;

    ::mkdir(carlink::kRuntimeDir, 0755);
    int in_fd  = ::open("/dev/null", O_RDONLY);
    int out_fd = ::open("/var/opt/carlink/carlink.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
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

void refresh_settings_ui(void* self) {
    load_settings_from_disk();
    set_model_bool(self, kModelAutoStart, g_auto_start);
    set_model_bool(self, kModelKnobMode, g_knob_cursor);
    set_model_bool(self, kModelUseWfd, g_use_wfd);

    bool running = ensure_ipc_connected();
    std::string ssid, pass;
    bool has_ap = read_bmw_wifi_ap(&ssid, &pass);

    char status[256];
    if (g_last_pf_msg[0] != '\0') {
        std::snprintf(status, sizeof(status), "%s | %s | Wi-Fi: %s / %s",
                      running ? "Service: ON" : "Service: OFF",
                      g_last_pf_msg,
                      has_ap ? ssid.c_str() : "uap0",
                      has_ap ? pass.c_str() : "(see app)");
    } else {
        std::snprintf(status, sizeof(status), "%s | Wi-Fi: %s | Key: %s",
                      running ? "Service: RUNNING" : "Service: STOPPED",
                      has_ap ? ssid.c_str() : "uap0 (172.16.224.1)",
                      has_ap ? pass.c_str() : "(check iap2.cfg)");
    }
    set_model_str(self, kModelStatus, status);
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
    std::string trimmed = trim_str(out);
    if (trimmed.empty()) trimmed = label;
    std::snprintf(g_last_pf_msg, sizeof(g_last_pf_msg), "%s", trimmed.c_str());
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
    g_api.update_bool = reinterpret_cast<fn_update_bool_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp11updateModelEjb"));
    g_api.update_str = reinterpret_cast<fn_update_str_t>(
        ::dlsym(RTLD_DEFAULT, "_ZN3bmw9PluginApp11updateModelEjRKNS_11BasicStringIcEE"));
    g_api.parcel_read_bool = reinterpret_cast<fn_parcel_read_bool_t>(
        ::dlsym(RTLD_DEFAULT, "_ZNK3bmw6Parcel8readBoolERb"));

    return g_api.bstr_ctor && g_api.bstr_dtor && g_api.plugin_ctor &&
           g_api.plugin_on_init && g_api.plugin_on_fin && g_api.add_handler1;
}

bool on_act_start(void* self, const void* /*parcel*/) {
    hmi_log("Action 21: Start OPPO Car+");
    ensure_daemon_running();
    write_shmem_state("FOREGROUND");
    send_ipc_event(carlink::IPC_HMI_SHOW);
    if (g_api.trigger_event && self) {
        g_api.trigger_event(self, kEventShowProj);
    }
    return true;
}

bool on_act_stop(void* self, const void* /*parcel*/) {
    hmi_log("Action 22: Force Stop");
    stop_daemon();
    refresh_settings_ui(self);
    return true;
}

bool on_act_restart(void* self, const void* parcel) {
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
    hmi_log(g_auto_start ? "Setting AutoStart -> ON" : "Setting AutoStart -> OFF");
    set_model_bool(self, kModelAutoStart, g_auto_start);
    return true;
}

bool on_act_knob_mode(void* self, const void* /*parcel*/) {
    g_knob_cursor = !g_knob_cursor;
    save_ini_key("knob_mode", g_knob_cursor ? "1" : "0");
    hmi_log(g_knob_cursor ? "Setting KnobMode -> CURSOR(1)" : "Setting KnobMode -> FOCUS(0)");
    set_model_bool(self, kModelKnobMode, g_knob_cursor);
    return true;
}

bool on_act_use_wfd(void* self, const void* /*parcel*/) {
    g_use_wfd = !g_use_wfd;
    save_ini_key("wifi_iface", g_use_wfd ? "wfd0" : "uap0");
    hmi_log(g_use_wfd ? "Setting WiFi -> wfd0" : "Setting WiFi -> uap0");
    set_model_bool(self, kModelUseWfd, g_use_wfd);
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

bool on_settings_focus(void* self, const void* parcel) {
    bool focused = true;
    if (g_api.parcel_read_bool && parcel) {
        g_api.parcel_read_bool(parcel, &focused);
    }
    if (focused) {
        refresh_settings_ui(self);
    }
    return true;
}

bool on_proj_focus(void* /*self*/, const void* parcel) {
    bool focused = true;
    if (g_api.parcel_read_bool && parcel) {
        g_api.parcel_read_bool(parcel, &focused);
    }
    hmi_log(focused ? "State 13 focus: SHOW" : "State 13 focus: HIDE");
    write_shmem_state(focused ? "FOREGROUND" : "BACKGROUND");
    send_ipc_event(focused ? carlink::IPC_HMI_SHOW : carlink::IPC_HMI_HIDE);
    return true;
}

void reg_action(void* self, unsigned id, bool (*fn)(void*, const void*)) {
    if (g_api.add_handler1) {
        BmwActionDelegate d = {self, fn};
        g_api.add_handler1(self, id, &d);
    }
}

bool app_on_init(void* self) {
    hmi_log("app_on_init invoked by HmiMain3D (v0.9.1)");
    reg_action(self, kActStart,       &on_act_start);
    reg_action(self, kActStop,        &on_act_stop);
    reg_action(self, kActRestart,     &on_act_restart);
    reg_action(self, kActAutoStart,   &on_act_auto_start);
    reg_action(self, kActKnobMode,    &on_act_knob_mode);
    reg_action(self, kActUseWfd,      &on_act_use_wfd);
    reg_action(self, kActPfInstall,   &on_act_pf_install);
    reg_action(self, kActPfCheck,     &on_act_pf_check);
    reg_action(self, kActPfUninstall, &on_act_pf_uninstall);

    if (g_api.add_handler2) {
        BmwActionDelegate d_proj = {self, &on_proj_focus};
        g_api.add_handler2(self, kStateProj, kHandlerFocus, &d_proj);
        BmwActionDelegate d_set = {self, &on_settings_focus};
        g_api.add_handler2(self, kStateSettings, kHandlerFocus, &d_set);
    }

    bool ok = g_api.plugin_on_init(self);
    load_settings_from_disk();
    if (ok && g_auto_start) {
        ensure_daemon_running();
    }
    if (ok) {
        refresh_settings_ui(self);
    }
    write_shmem_state(ok ? "READY" : "INIT_FAIL");
    hmi_log(ok ? "base PluginApp::onInit -> OK (OPPO Car+ menu + settings active)" : "base PluginApp::onInit -> FALSE");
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
    if (g_ipc_fd >= 0) {
        ::close(g_ipc_fd);
        g_ipc_fd = -1;
    }
    if (g_api.plugin_on_fin && self) {
        g_api.plugin_on_fin(self);
    }
}

void* create_nbt_carlink_app(void* dispatcher, const void* params, const void* config) {
    if (file_exists(kDisableFlag)) {
        hmi_log("Disabled by /opt/carlink/app.disable");
        return nullptr;
    }
    if (!resolve_bmw_api()) {
        hmi_log("Required libAppFramework/libCoreFramework symbols not found; safely skipping");
        return nullptr;
    }
    void* mem = ::operator new(kPluginAppSz, std::nothrow);
    if (!mem) return nullptr;
    std::memset(mem, 0, kPluginAppSz);

    BmwBasicString app_name = {nullptr};
    g_api.bstr_ctor(&app_name, "NbtCarlink");
    g_api.plugin_ctor(mem, dispatcher, &app_name, 0, 9, 1, params, config);
    g_api.bstr_dtor(&app_name);

    void** base_vtbl = *reinterpret_cast<void***>(mem);
    if (!base_vtbl) {
        ::operator delete(mem);
        return nullptr;
    }
    for (size_t i = 0; i < 40; ++i) {
        g_vtbl[i] = base_vtbl[i];
    }
    g_vtbl[kSlotOnError]    = reinterpret_cast<void*>(&app_on_error);
    g_vtbl[kSlotOnInit]     = reinterpret_cast<void*>(&app_on_init);
    g_vtbl[kSlotOnFinalize] = reinterpret_cast<void*>(&app_on_finalize);
    *reinterpret_cast<void***>(mem) = g_vtbl;

    g_app = mem;
    hmi_log("create_nbt_carlink_app constructed successfully (v0.9.1)");
    return mem;
}

void destroy_nbt_carlink_app(void* app) {
    if (!app) return;
    hmi_log("destroy_nbt_carlink_app called");
    if (g_app == app) g_app = nullptr;
    ::operator delete(app);
}

} // namespace

// Exact 24-byte BMW HmiMain3D PluginApp descriptor (verified against libNbtAad.so & ActiveSeating)
extern "C" __attribute__((visibility("default")))
struct {
    unsigned    magic;
    unsigned    ver_major;
    unsigned    ver_minor;
    const char* name;
    void* (*create)(void* dispatcher, const void* params, const void* config);
    void  (*destroy)(void* app);
} pluginAppInfo = {
    1u,
    0u,
    9u,
    "NbtCarlink",
    &create_nbt_carlink_app,
    &destroy_nbt_carlink_app
};
