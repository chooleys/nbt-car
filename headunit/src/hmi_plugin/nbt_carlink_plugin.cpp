#include "carlink_ipc.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <fcntl.h>
#include <new>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void*)-2) // QNX Neutrino 6.5 RTLD_DEFAULT
#endif

/**
 * Live BMW NBT EVO (ID5/ID6) HmiMain3D PluginApp: libNbtCarlink.so
 *
 * Deployed to: /opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so
 * Paired with: NbtCarlink.manifest (Etch ID 211), NbtCarlink.xml (entryButtonFocusID=32753),
 *              NbtCarlink_ALL_Texts.zip, NbtCarlink_ALL_Images.zip.
 *
 * Resolves BMW libAppFramework.A.so / libCoreFramework.A.so symbols dynamically via
 * dlsym(RTLD_DEFAULT, ...) so no proprietary build-time .so is needed and unknown
 * firmware variants degrade safely (returning nullptr instead of crashing HmiMain3D).
 */
namespace {

static const char* const kHmiLogFile   = "/dev/shmem/nbt-carlink-hmi.log";
static const char* const kDisableFlag  = "/opt/carlink/app.disable";
static const size_t      kPluginAppSz  = 0x200;

// Verified BMW PluginApp vtable slots (libAppFramework.A.so)
static const size_t kSlotOnError    = 21;
static const size_t kSlotOnInit     = 22;
static const size_t kSlotOnFinalize = 23;

// Matching NbtCarlink.xml IDs
static const unsigned kActStart      = 21;
static const unsigned kActStop       = 22;
static const unsigned kActRestart    = 23;
static const unsigned kEventShowProj = 52; // focusEvent 52 -> hmiState 13 (fullscreen inert)
static const unsigned kStateProj     = 13;
static const unsigned kHandlerFocus  = 1;

struct BmwBasicString {
    char* m_data;
};

struct BmwActionDelegate {
    void* object;
    bool (*stub)(void* object, const void* parcel);
};

// Exact BMW libAppFramework / libCoreFramework C++ ABI function pointers (ARM Itanium EABI)
// NOTE: bmw::BasicString<char> has a non-trivial destructor, so ARM Itanium ABI passes it by
// invisible pointer (const BmwBasicString*) in r2!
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
    fn_parcel_read_bool_t parcel_read_bool;
};

BmwApi g_api = {};
void*  g_app = nullptr;
void*  g_vtbl[40] = {};
int    g_ipc_fd = -1;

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

    pid_t pid = ::fork();
    if (pid == 0) {
        int log_fd = ::open("/var/opt/carlink/carlink.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
        if (log_fd >= 0) {
            ::dup2(log_fd, STDOUT_FILENO);
            ::dup2(log_fd, STDERR_FILENO);
            if (log_fd > 2) ::close(log_fd);
        }
        ::execl("/opt/carlink/nbt-carlinkd", "nbt-carlinkd",
                "--config", "/var/opt/carlink/carlink.ini", static_cast<char*>(nullptr));
        ::_exit(127);
    }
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

bool on_act_stop(void* /*self*/, const void* /*parcel*/) {
    hmi_log("Action 22: Force Stop");
    stop_daemon();
    return true;
}

bool on_act_restart(void* self, const void* parcel) {
    hmi_log("Action 23: Restart");
    stop_daemon();
    ::usleep(300000);
    return on_act_start(self, parcel);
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

bool app_on_init(void* self) {
    hmi_log("app_on_init invoked by HmiMain3D");
    if (g_api.add_handler1) {
        BmwActionDelegate d_start   = {self, &on_act_start};
        BmwActionDelegate d_stop    = {self, &on_act_stop};
        BmwActionDelegate d_restart = {self, &on_act_restart};
        g_api.add_handler1(self, kActStart, &d_start);
        g_api.add_handler1(self, kActStop, &d_stop);
        g_api.add_handler1(self, kActRestart, &d_restart);
    }
    if (g_api.add_handler2) {
        BmwActionDelegate d_focus = {self, &on_proj_focus};
        g_api.add_handler2(self, kStateProj, kHandlerFocus, &d_focus);
    }
    bool ok = g_api.plugin_on_init(self);
    write_shmem_state(ok ? "READY" : "INIT_FAIL");
    hmi_log(ok ? "base PluginApp::onInit -> OK (OPPO Car+ menu active)" : "base PluginApp::onInit -> FALSE");
    return ok;
}

void app_on_error(void* /*self*/, unsigned code, const BmwBasicString* text) {
    char buf[160];
    const char* s = (text && text->m_data) ? text->m_data : "(null)";
    std::snprintf(buf, sizeof(buf), "onError code=%u text=%s", code, s);
    hmi_log(buf);
}

void app_on_finalize(void* self) {
    hmi_log("app_on_finalize");
    if (g_ipc_fd >= 0) {
        ::close(g_ipc_fd);
        g_ipc_fd = -1;
    }
    write_shmem_state("STOPPED");
    if (g_api.plugin_on_fin) g_api.plugin_on_fin(self);
}

void* nbt_carlink_create_app(void* dispatcher, const char* name,
                             const void* params, const void* config) {
    hmi_log("createApp() called by HmiMain3D");
    if (file_exists(kDisableFlag)) {
        hmi_log("Disabled via /opt/carlink/app.disable");
        return nullptr;
    }
    if (g_app) return nullptr;
    if (!resolve_bmw_api()) {
        hmi_log("BMW AppFramework symbols not present in host process; safely returning nullptr");
        return nullptr;
    }

    void* mem = ::operator new(kPluginAppSz);
    std::memset(mem, 0, kPluginAppSz);

    BmwBasicString app_name = {nullptr};
    g_api.bstr_ctor(&app_name, (name && name[0]) ? name : "NbtCarlink");
    // Pass &app_name (non-trivial BasicString<char> is passed via hidden pointer in ARM Itanium ABI)
    g_api.plugin_ctor(mem, dispatcher, &app_name, 1U, 0U, 1U, params, config);
    g_api.bstr_dtor(&app_name);

    void** base_vtbl = *reinterpret_cast<void***>(mem);
    if (!base_vtbl) {
        ::operator delete(mem);
        return nullptr;
    }
    std::memcpy(g_vtbl, base_vtbl - 2, sizeof(g_vtbl));
    g_vtbl[2 + kSlotOnError]    = reinterpret_cast<void*>(&app_on_error);
    g_vtbl[2 + kSlotOnInit]     = reinterpret_cast<void*>(&app_on_init);
    g_vtbl[2 + kSlotOnFinalize] = reinterpret_cast<void*>(&app_on_finalize);
    *reinterpret_cast<void***>(mem) = g_vtbl + 2;

    g_app = mem;
    write_shmem_state("CREATED");
    hmi_log("createApp() succeeded: bmw::PluginApp live!");
    return mem;
}

void nbt_carlink_destroy_app(void* app) {
    hmi_log("destroyApp()");
    if (!app) return;
    void** vt = *reinterpret_cast<void***>(app);
    if (vt && vt[1]) {
        reinterpret_cast<void (*)(void*)>(vt[1])(app);
    }
    if (app == g_app) g_app = nullptr;
}

} // namespace

extern "C" {

// Exact 24-byte `pluginAppInfo` ABI verified against BMW ID6 HmiMain3D & libNbtAad.so
struct BmwPluginAppInfo {
    uint16_t    version_major;
    uint16_t    version_minor;
    const char* app_name;
    const char* vendor_name;
    uint32_t    rhmi_interface_version;
    void* (*create_fn)(void*, const char*, const void*, const void*);
    void  (*destroy_fn)(void*);
};

__attribute__((visibility("default")))
BmwPluginAppInfo pluginAppInfo = {
    1U,
    0U,
    "OPPO Car+",
    "NBT-CarLink",
    1U,
    &nbt_carlink_create_app,
    &nbt_carlink_destroy_app
};

} // extern "C"
