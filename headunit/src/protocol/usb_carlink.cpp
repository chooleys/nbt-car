#include "usb_carlink.hpp"

#include <cstdio>
#include <cstring>
#include <sstream>
#include <unistd.h>

#ifdef __QNX_NBT_EVO__
#include <sys/usbdi.h>
#endif

namespace carlink {
namespace protocol {

namespace {

// Build ICCOA 15-byte primary service data (UUID 0x0001) + 0xFCFB ADV PDU (<= 31 bytes)
std::vector<uint8_t> build_iccoa_adv_pdu(uint8_t serial) {
    // AD1: Flags (3B) = 02 01 06
    // AD2: Complete 16-bit Service UUID 0xFCFB (4B) = 03 03 FB FC
    // AD3: Service Data 16-bit UUID 0x0001 + 15B ICCOA primary payload (19B):
    //      [len=18, type=0x16, 0x01, 0x00, major=1, minor=0, serial, car_id(6B), model_id(4B), vendor(2B)]
    std::vector<uint8_t> pdu;
    pdu.reserve(31);
    pdu.push_back(0x02); pdu.push_back(0x01); pdu.push_back(0x06);
    pdu.push_back(0x03); pdu.push_back(0x03); pdu.push_back(0xFB); pdu.push_back(0xFC);

    pdu.push_back(18);   // length of type + uuid16 + 15B data
    pdu.push_back(0x16); // Service Data - 16-bit UUID
    pdu.push_back(0x01); pdu.push_back(0x00); // UUID 0x0001
    pdu.push_back(0x01); // major = 1
    pdu.push_back(0x00); // minor = 0
    pdu.push_back(serial);
    // 6-byte car_id ("BMWID6")
    pdu.push_back(0x42); pdu.push_back(0x4D); pdu.push_back(0x57);
    pdu.push_back(0x49); pdu.push_back(0x44); pdu.push_back(0x36);
    // 4-byte model_id (0x00010001)
    pdu.push_back(0x00); pdu.push_back(0x01); pdu.push_back(0x00); pdu.push_back(0x01);
    // 2-byte vendor_data (0x0001)
    pdu.push_back(0x00); pdu.push_back(0x01);
    return pdu;
}

// Build ICCOA 16-byte fixed-width Car Name Scan Response PDU (UUID 0x0002)
std::vector<uint8_t> build_iccoa_scan_rsp_pdu(const std::string& car_name) {
    std::vector<uint8_t> pdu;
    pdu.reserve(31);
    // AD1: Service Data 16-bit UUID 0x0002 + 16-byte NUL-padded UTF-8 name (20B)
    pdu.push_back(19);
    pdu.push_back(0x16);
    pdu.push_back(0x02); pdu.push_back(0x00);
    for (size_t i = 0; i < 16; ++i) {
        pdu.push_back(i < car_name.size() ? static_cast<uint8_t>(car_name[i]) : 0x00);
    }
    return pdu;
}

#ifdef __QNX_NBT_EVO__
bool send_usb_hci_cmd(struct usbd_device* dev, uint16_t opcode, const uint8_t* params, uint8_t plen) {
    if (!dev) return false;
    struct usbd_urb* urb = usbd_alloc_urb(nullptr);
    if (!urb) return false;

    size_t total = 3u + plen;
    uint8_t* buf = static_cast<uint8_t*>(usbd_alloc(total));
    if (!buf) {
        usbd_free_urb(urb);
        return false;
    }
    buf[0] = static_cast<uint8_t>(opcode & 0xFFU);
    buf[1] = static_cast<uint8_t>((opcode >> 8) & 0xFFU);
    buf[2] = plen;
    if (plen > 0 && params) {
        std::memcpy(buf + 3, params, plen);
    }

    struct usbd_pipe* ctrl_pipe = nullptr;
    usbd_descriptors_t ep0;
    std::memset(&ep0, 0, sizeof(ep0));
    ep0.endpoint.bLength = sizeof(usbd_endpoint_descriptor_t);
    ep0.endpoint.bDescriptorType = USB_DESC_ENDPOINT;
    ep0.endpoint.bEndpointAddress = 0;
    ep0.endpoint.bmAttributes = USB_ATTRIB_CONTROL;
    ep0.endpoint.wMaxPacketSize = 64;

    bool ok = false;
    if (usbd_open_pipe(dev, &ep0, &ctrl_pipe) == EOK && ctrl_pipe) {
        // USB Bluetooth HCI Class Request: bmRequestType=0x20 (Host->Dev, Class, Device), bRequest=0
        if (usbd_setup_vendor(urb, URB_DIR_OUT, 0x00,
                              USB_TYPE_CLASS | USB_RECIPIENT_DEVICE,
                              0, 0, buf, static_cast<uint32_t>(total)) == EOK) {
            ok = (usbd_io(urb, ctrl_pipe, nullptr, nullptr, 1500) == EOK);
        }
        usbd_close_pipe(ctrl_pipe);
    }
    usbd_free(buf);
    usbd_free_urb(urb);
    return ok;
}

bool send_aoa_control(struct usbd_device* dev, uint16_t req, uint16_t val, uint16_t idx,
                      uint32_t dir, void* data, uint32_t len) {
    if (!dev) return false;
    struct usbd_urb* urb = usbd_alloc_urb(nullptr);
    if (!urb) return false;
    void* dma = (len > 0) ? usbd_alloc(len) : nullptr;
    if (len > 0 && !dma) {
        usbd_free_urb(urb);
        return false;
    }
    if (dir == URB_DIR_OUT && data && len > 0) {
        std::memcpy(dma, data, len);
    }

    struct usbd_pipe* ctrl_pipe = nullptr;
    usbd_descriptors_t ep0;
    std::memset(&ep0, 0, sizeof(ep0));
    ep0.endpoint.bLength = sizeof(usbd_endpoint_descriptor_t);
    ep0.endpoint.bDescriptorType = USB_DESC_ENDPOINT;
    ep0.endpoint.bEndpointAddress = 0;
    ep0.endpoint.bmAttributes = USB_ATTRIB_CONTROL;
    ep0.endpoint.wMaxPacketSize = 64;

    bool ok = false;
    if (usbd_open_pipe(dev, &ep0, &ctrl_pipe) == EOK && ctrl_pipe) {
        if (usbd_setup_vendor(urb, dir, req,
                              USB_TYPE_VENDOR | USB_RECIPIENT_DEVICE,
                              val, idx, dma, len) == EOK) {
            if (usbd_io(urb, ctrl_pipe, nullptr, nullptr, 2000) == EOK) {
                if (dir == URB_DIR_IN && data && len > 0) {
                    std::memcpy(data, dma, len);
                }
                ok = true;
            }
        }
        usbd_close_pipe(ctrl_pipe);
    }
    if (dma) usbd_free(dma);
    usbd_free_urb(urb);
    return ok;
}

bool configure_usb_ble_iccoa_adv(struct usbd_device* dev, const std::string& car_name, uint8_t serial) {
    // 1. HCI_Reset (0x0C03)
    if (!send_usb_hci_cmd(dev, 0x0C03, nullptr, 0)) return false;
    ::usleep(60000);

    // 2. HCI_LE_Set_Advertising_Parameters (0x2006): 100ms connectable undirected ADV
    uint8_t adv_params[15] = {
        0xA0, 0x00, // min interval (100ms)
        0xA0, 0x00, // max interval (100ms)
        0x00,       // ADV_IND (connectable undirected)
        0x00,       // own addr type = public
        0x00,       // peer addr type
        0, 0, 0, 0, 0, 0,
        0x07,       // channels 37/38/39
        0x00        // filter policy = allow all
    };
    send_usb_hci_cmd(dev, 0x2006, adv_params, sizeof(adv_params));

    // 3. HCI_LE_Set_Advertising_Data (0x2008): ICCOA 0xFCFB + 0x0001
    std::vector<uint8_t> adv = build_iccoa_adv_pdu(serial);
    uint8_t adv_cmd[32];
    std::memset(adv_cmd, 0, sizeof(adv_cmd));
    adv_cmd[0] = static_cast<uint8_t>(adv.size() <= 31 ? adv.size() : 31);
    std::memcpy(adv_cmd + 1, adv.data(), adv_cmd[0]);
    send_usb_hci_cmd(dev, 0x2008, adv_cmd, sizeof(adv_cmd));

    // 4. HCI_LE_Set_Scan_Response_Data (0x2009): ICCOA 0x0002 car name
    std::vector<uint8_t> rsp = build_iccoa_scan_rsp_pdu(car_name);
    uint8_t rsp_cmd[32];
    std::memset(rsp_cmd, 0, sizeof(rsp_cmd));
    rsp_cmd[0] = static_cast<uint8_t>(rsp.size() <= 31 ? rsp.size() : 31);
    std::memcpy(rsp_cmd + 1, rsp.data(), rsp_cmd[0]);
    send_usb_hci_cmd(dev, 0x2009, rsp_cmd, sizeof(rsp_cmd));

    // 5. HCI_LE_Set_Advertise_Enable (0x200A) = 1
    uint8_t enable = 1;
    return send_usb_hci_cmd(dev, 0x200A, &enable, 1);
}

bool try_trigger_oppo_aoa(struct usbd_device* dev) {
    uint16_t proto = 0;
    if (!send_aoa_control(dev, 51, 0, 0, URB_DIR_IN, &proto, sizeof(proto)) || proto < 1) {
        return false;
    }
    const char* strs[6] = {
        "ICCOA",
        "CarLink",
        "BMW ID6 OPPO Car+",
        "1.0",
        "https://iccoa.cn",
        "BMWID60001"
    };
    for (uint16_t i = 0; i < 6; ++i) {
        send_aoa_control(dev, 52, 0, i, URB_DIR_OUT,
                         const_cast<char*>(strs[i]),
                         static_cast<uint32_t>(std::strlen(strs[i]) + 1));
    }
    return send_aoa_control(dev, 53, 0, 0, URB_DIR_OUT, nullptr, 0);
}
#endif

} // namespace

struct UsbCarlinkManager::Impl {
#ifdef __QNX_NBT_EVO__
    struct usbd_connection* conn;
    struct usbd_device*     ble_dev;
    struct usbd_device*     aoa_dev;
#endif
    UsbCarlinkManager* owner;
    Impl()
        :
#ifdef __QNX_NBT_EVO__
          conn(nullptr),
          ble_dev(nullptr),
          aoa_dev(nullptr),
#endif
          owner(nullptr) {}
};

#ifdef __QNX_NBT_EVO__
static UsbCarlinkManager::Impl* g_usb_impl = nullptr;

static void on_usb_insertion(struct usbd_connection* conn, usbd_device_instance_t* inst) {
    if (!g_usb_impl || !inst) return;
    struct usbd_device* dev = nullptr;
    if (usbd_attach(conn, inst, 0, &dev) != EOK || !dev) return;

    usbd_device_descriptor_t* dd = usbd_device_descriptor(dev, nullptr);
    if (!dd) {
        usbd_detach(dev);
        return;
    }

    uint16_t vid = dd->idVendor;
    uint16_t pid = dd->idProduct;
    uint8_t cls = dd->bDeviceClass;
    uint8_t sub = dd->bDeviceSubClass;
    uint8_t pro = dd->bDeviceProtocol;

    // 1. Standard USB Bluetooth HCI Adapter (Wireless ICCOA BLE 0xFCFB advertiser!)
    bool is_bt_hci = (cls == 0xE0 && sub == 0x01 && pro == 0x01) ||
                     (vid == 0x0A12 && pid == 0x0001) || // CSR8510
                     (vid == 0x0BDA && (pid == 0x8771 || pid == 0xB85B || pid == 0x8761)); // RTL8761B/BU
    if (is_bt_hci) {
        std::printf("[USB-BLE] Detected USB Bluetooth HCI dongle %04X:%04X -> starting ICCOA 0xFCFB BLE ADV\n",
                    vid, pid);
        if (configure_usb_ble_iccoa_adv(dev, "BMW-CarLink", 1)) {
            g_usb_impl->ble_dev = dev;
            std::printf("[USB-BLE] ICCOA 0xFCFB BLE advertising ACTIVE on USB dongle %04X:%04X!\n", vid, pid);
            return;
        }
        std::fprintf(stderr, "[USB-BLE] HCI LE ADV init failed on %04X:%04X\n", vid, pid);
        usbd_detach(dev);
        return;
    }

    // 2. Google Android Open Accessory (already switched)
    if (vid == 0x18D1 && (pid == 0x2D00 || pid == 0x2D01)) {
        std::printf("[USB-AOA] OPPO/Android phone connected in AOA mode (%04X:%04X)!\n", vid, pid);
        g_usb_impl->aoa_dev = dev;
        return;
    }

    // 3. OPPO / OnePlus / realme Android phone (VID 0x22D9 OPPO, 0x2A70 OnePlus, 0x18D1 Google)
    if (vid == 0x22D9 || vid == 0x2A70) {
        std::printf("[USB-AOA] Detected OPPO/OnePlus phone %04X:%04X -> sending ICCOA AOA switch\n", vid, pid);
        if (try_trigger_oppo_aoa(dev)) {
            std::printf("[USB-AOA] AOA switch accepted by phone, awaiting 18D1:2D01 re-enumeration\n");
        }
        usbd_detach(dev);
        return;
    }

    // Not ours (leave hubs, USB flash drives, iPhones untouched for BMW's vdev-medialaunch!)
    usbd_detach(dev);
}

static void on_usb_removal(struct usbd_connection* conn, usbd_device_instance_t* inst) {
    (void)conn;
    (void)inst;
    if (!g_usb_impl) return;
    if (g_usb_impl->ble_dev) {
        usbd_detach(g_usb_impl->ble_dev);
        g_usb_impl->ble_dev = nullptr;
        std::printf("[USB-BLE] USB Bluetooth dongle removed\n");
    }
    if (g_usb_impl->aoa_dev) {
        usbd_detach(g_usb_impl->aoa_dev);
        g_usb_impl->aoa_dev = nullptr;
        std::printf("[USB-AOA] Phone detached\n");
    }
}
#endif

UsbCarlinkManager::UsbCarlinkManager(const DaemonConfig& cfg, const UsbCarlinkCallbacks& cbs)
    : cfg_(cfg),
      cbs_(cbs),
      started_(false),
      ble_active_(false),
      aoa_connected_(false),
      last_ble_refresh_sec_(0),
      ble_serial_(1),
      impl_(new Impl()) {
    impl_->owner = this;
}

UsbCarlinkManager::~UsbCarlinkManager() {
    stop();
    delete impl_;
    impl_ = nullptr;
}

bool UsbCarlinkManager::start() {
    if (started_) return true;
#ifdef __QNX_NBT_EVO__
    g_usb_impl = impl_;
    usbd_device_ident_t ident;
    ident.vendor   = USBD_CONNECT_WILDCARD;
    ident.device   = USBD_CONNECT_WILDCARD;
    ident.dclass   = USBD_CONNECT_WILDCARD;
    ident.subclass = USBD_CONNECT_WILDCARD;
    ident.protocol = USBD_CONNECT_WILDCARD;

    usbd_funcs_t funcs;
    std::memset(&funcs, 0, sizeof(funcs));
    funcs.nentries  = _USBDI_NFUNCS;
    funcs.insertion = &on_usb_insertion;
    funcs.removal   = &on_usb_removal;

    usbd_connect_parm_t parm;
    std::memset(&parm, 0, sizeof(parm));
    parm.path         = nullptr; // default /dev/io-usb/io-usb
    parm.vusb         = USB_VERSION;
    parm.vusbd        = USBD_VERSION;
    parm.ident        = &ident;
    parm.funcs        = &funcs;
    parm.connect_wait = 1;

    int rc = usbd_connect(&parm, &impl_->conn);
    if (rc != EOK) {
        std::fprintf(stderr, "[USB] usbd_connect failed (rc=%d) - USB BLE/AOA inactive\n", rc);
        g_usb_impl = nullptr;
        return false;
    }
    started_ = true;
    std::printf("[USB] QNX libusbdi monitor active (supports USB BLE 5.0 ICCOA ADV + OPPO USB AOA)\n");
    return true;
#else
    started_ = true;
    return true;
#endif
}

void UsbCarlinkManager::stop() {
    if (!started_) return;
#ifdef __QNX_NBT_EVO__
    if (impl_->ble_dev) {
        usbd_detach(impl_->ble_dev);
        impl_->ble_dev = nullptr;
    }
    if (impl_->aoa_dev) {
        usbd_detach(impl_->aoa_dev);
        impl_->aoa_dev = nullptr;
    }
    if (impl_->conn) {
        usbd_disconnect(impl_->conn);
        impl_->conn = nullptr;
    }
    g_usb_impl = nullptr;
#endif
    started_ = false;
    ble_active_ = false;
    aoa_connected_ = false;
}

void UsbCarlinkManager::on_timer_tick(uint64_t now_sec) {
    if (!started_) return;
#ifdef __QNX_NBT_EVO__
    ble_active_ = (impl_->ble_dev != nullptr);
    aoa_connected_ = (impl_->aoa_dev != nullptr);
    // Rotate ICCOA BLE serial every 30s (MiAuto watchdog rule so OPPO Car+ always re-discovers)
    if (impl_->ble_dev && (last_ble_refresh_sec_ == 0 || now_sec - last_ble_refresh_sec_ >= 30)) {
        last_ble_refresh_sec_ = now_sec;
        ble_serial_ = static_cast<uint8_t>((ble_serial_ + 1) & 0xFFU);
        if (ble_serial_ == 0) ble_serial_ = 1;
        configure_usb_ble_iccoa_adv(impl_->ble_dev, cfg_.device_name, ble_serial_);
    }
#else
    (void)now_sec;
#endif
}

bool UsbCarlinkManager::probe_usb(std::string* out_report) {
#ifdef __QNX_NBT_EVO__
    usbd_connect_parm_t parm;
    std::memset(&parm, 0, sizeof(parm));
    parm.vusb         = USB_VERSION;
    parm.vusbd        = USBD_VERSION;
    parm.connect_wait = 1;

    struct usbd_connection* conn = nullptr;
    int rc = usbd_connect(&parm, &conn);
    if (rc != EOK || !conn) {
        if (out_report) *out_report = "usbd_connect failed (io-usb not reachable)";
        return false;
    }

    std::ostringstream oss;
    int found = 0;
    for (uint8_t bus = 0; bus < 4; ++bus) {
        for (uint8_t devno = 1; devno < 16; ++devno) {
            usbd_device_instance_t inst;
            std::memset(&inst, 0, sizeof(inst));
            inst.path  = bus;
            inst.devno = devno;
            inst.config = 1;
            inst.iface = 0;
            inst.alternate = 0;
            struct usbd_device* dev = nullptr;
            if (usbd_attach(conn, &inst, 0, &dev) == EOK && dev) {
                usbd_device_descriptor_t* dd = usbd_device_descriptor(dev, nullptr);
                if (dd) {
                    char line[128];
                    std::snprintf(line, sizeof(line), "bus%u/dev%u=%04X:%04X(cls=%02X/%02X/%02X) ",
                                  bus, devno, dd->idVendor, dd->idProduct,
                                  dd->bDeviceClass, dd->bDeviceSubClass, dd->bDeviceProtocol);
                    oss << line;
                    found++;
                }
                usbd_detach(dev);
            }
        }
    }
    usbd_disconnect(conn);
    if (out_report) {
        *out_report = found > 0 ? oss.str() : "io-usb OK (no external USB device attached)";
    }
    return true;
#else
    if (out_report) *out_report = "non-QNX host";
    return true;
#endif
}

} // namespace protocol
} // namespace carlink
