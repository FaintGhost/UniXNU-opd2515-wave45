// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPPO Pad Mini (OPD2515 / SM8845P): iPadOS 27 (24A446) direct BSD ifnet & IO80211
// registry bridge for WCN7750 SNOC Wi-Fi (`en0`) and software AWDL (`awdl0`).
//
// iPadOS 27 does not ship macOS IONetworkingFamily/IOEthernetController; instead,
// matching UniXNU-sheng/liuqin, we allocate BSD Ethernet/Wi-Fi ifnets directly
// via ifnet_allocate_extended() + bpf_attach() and publish late-registered
// IONetworkStack / IO80211Controller / IO80211Interface IOKit entries so iPadOS 27
// wifid, configd, Settings Wi-Fi, and AirDrop discover `en0` and `awdl0` natively.
//
// Build rule: compiled with __mod_init_func stripped; static init runs lazily via
// OSMetaClass::preModLoad / postModLoad inside opd2515_wifi_ifnet27_static_init().
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include "Opd2515WifiScan.h"
#include "Opd2515WifiAwdlIoucRing.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSerialize.h>
#include <mach/kmod.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_ether.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
extern "C" {
#include <net/bpf.h>
}
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
#include <sys/sockio.h>
#include <stdint.h>
#include <string.h>

#ifndef IFEF_AWDL
#define IFEF_AWDL 0x20000000u
#endif

#include "Opd2515Wifi.h"
#include "Opd2515WifiAwdlBridge.h"

extern kmod_info_t g_kernel_kmod_info;

extern "C" {
void sm8845_usbcon_printf(const char *fmt, ...) __printflike(1, 2);
void opd2515_wifi_get_mac(uint8_t out[6]);
int  opd2515_wifi_kev_post(struct kev_msg *msg) __asm__("_kev_post_msg");
void proc_selfname(char *buf, int size);
void opd2515_wifi_ifnet27_ctors(void) __asm__("__GLOBAL__sub_I_Opd2515WifiIfnet27.cpp");
void opd2515_wifi_ifnet27_static_init(void);
}

class IO80211Controller : public IOService {
    OSDeclareDefaultStructors(IO80211Controller)
};
OSDefineMetaClassAndStructors(IO80211Controller, IOService)

class IONetworkInterface : public IOService {
    OSDeclareDefaultStructors(IONetworkInterface)
};
OSDefineMetaClassAndStructors(IONetworkInterface, IOService)

class IO80211Interface : public IONetworkInterface {
    OSDeclareDefaultStructors(IO80211Interface)
public:
    IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) override;
};
OSDefineMetaClassAndStructors(IO80211Interface, IONetworkInterface)

class IO80211P2PInterface : public IO80211Interface {
    OSDeclareDefaultStructors(IO80211P2PInterface)
};
OSDefineMetaClassAndStructors(IO80211P2PInterface, IO80211Interface)

class IONetworkStackUserClient : public IOUserClient {
    OSDeclareDefaultStructors(IONetworkStackUserClient)
public:
    IOReturn setProperties(OSObject *) override {
        return kIOReturnSuccess;
    }
    IOReturn clientClose() override {
        terminate();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(IONetworkStackUserClient, IOUserClient)

class IONetworkStack : public IOService {
    OSDeclareDefaultStructors(IONetworkStack)
public:
    IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *, IOUserClient **handler) override {
        IONetworkStackUserClient *client = OSTypeAlloc(IONetworkStackUserClient);
        if (!client || !client->initWithTask(task, security, type)) {
            OSSafeReleaseNULL(client);
            return kIOReturnNoMemory;
        }
        if (!client->attach(this)) {
            client->release();
            return kIOReturnError;
        }
        if (!client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        static uint32_t sStackOpens = 0;
        if (sStackOpens < 4u) {
            ++sStackOpens;
            sm8845_usbcon_printf("[wifi-if27] IONetworkStack opened (type=%u)\r\n", unsigned(type));
        }
        *handler = client;
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(IONetworkStack, IOService)

namespace {

using OutputFn    = int (*)(void *mbuf);
using IoctlFn     = int (*)(unsigned long cmd, void *data);
using KernelReqFn = int (*)(unsigned long cmd, void *req, void *buf, uint32_t cap);

struct If27State {
    ifnet_t     ifp = nullptr;
    uint8_t     mac[6] = {};
    bool        macValid = false;
    bool        attached = false;
    bool        published = false;
    volatile uint32_t linkUp = 0u;
    OutputFn    output = nullptr;
    IoctlFn     ioctl = nullptr;
    KernelReqFn kreq = nullptr;
};

If27State gWifi;
If27State gAwdl;
IO80211Controller *gController = nullptr;
volatile uint32_t gMetaRegistered = 0;

void deriveUniqueMac(uint8_t out[6], uint64_t salt) {
    static const uint8_t kFallback[6] = { 0x02u, 0x25u, 0x15u, 0x77u, 0x50u, 0x01u };
    memcpy(out, kFallback, 6u);
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    if (id && id->getLength() >= 8u) {
        uint64_t ecid = 0;
        memcpy(&ecid, id->getBytesNoCopy(), 8u);
        if (ecid != 0ULL) {
            uint64_t h = ecid ^ salt;
            h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ULL;
            h = (h ^ (h >> 27)) * 0x94d049bb133111ebULL;
            h = h ^ (h >> 31);
            out[0] = static_cast<uint8_t>((h & 0xFEu) | 0x02u);
            out[1] = static_cast<uint8_t>((h >> 8) & 0xFFu);
            out[2] = static_cast<uint8_t>((h >> 16) & 0xFFu);
            out[3] = static_cast<uint8_t>((h >> 24) & 0xFFu);
            out[4] = static_cast<uint8_t>((h >> 32) & 0xFFu);
            out[5] = static_cast<uint8_t>((h >> 40) & 0xFFu);
        }
    }
    if (chosen) chosen->release();
}

void ensureWifiMac() {
    if (gWifi.macValid) return;
    uint8_t fwMac[6] = {};
    opd2515_wifi_get_mac(fwMac);
    bool nonZero = false;
    for (unsigned i = 0; i < 6u; ++i) {
        if (fwMac[i] != 0u) { nonZero = true; break; }
    }
    if (nonZero) {
        memcpy(gWifi.mac, fwMac, 6u);
    } else {
        deriveUniqueMac(gWifi.mac, 0x574946494d414331ULL);
    }
    gWifi.macValid = true;
}

void ensureAwdlMac() {
    if (gAwdl.macValid) return;
    ensureWifiMac();
    memcpy(gAwdl.mac, gWifi.mac, 6u);
    gAwdl.mac[0] = static_cast<uint8_t>((gAwdl.mac[0] | 0x02u) & 0xFEu);
    gAwdl.mac[5] ^= 0x01u;
    gAwdl.macValid = true;
}

void ifEventStub(ifnet_t, const struct kev_msg *) {}

errno_t wifiIfOutput(ifnet_t, mbuf_t m) {
    OutputFn fn = __atomic_load_n(&gWifi.output, __ATOMIC_ACQUIRE);
    if (!fn) {
        if (m) mbuf_freem(m);
        return ENETDOWN;
    }
    return fn(m);
}

void postDlLinkEvent(const char *ifName, uint32_t unit, bool up) {
    struct net_event_data payload;
    memset(&payload, 0, sizeof(payload));
    payload.if_family = IFNET_FAMILY_ETHERNET;
    payload.if_unit = unit;
    strlcpy(payload.if_name, ifName, sizeof(payload.if_name));
    struct kev_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.vendor_code = KEV_VENDOR_APPLE;
    msg.kev_class = KEV_NETWORK_CLASS;
    msg.kev_subclass = KEV_DL_SUBCLASS;
    msg.event_code = up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF;
    msg.dv[0].data_length = sizeof(payload);
    msg.dv[0].data_ptr = &payload;
    (void)opd2515_wifi_kev_post(&msg);
}

errno_t wifiIfIoctl(ifnet_t, unsigned long cmd, void *data) {
    IoctlFn fn = __atomic_load_n(&gWifi.ioctl, __ATOMIC_ACQUIRE);
    if (fn) {
        const int rc = fn(cmd, data);
        if (rc != EOPNOTSUPP) return rc;
    }
    switch (cmd) {
    case SIOCGIFMEDIA: {
        if (!data) return EINVAL;
        auto *m = static_cast<struct ifmediareq *>(data);
        const bool up = __atomic_load_n(&gWifi.linkUp, __ATOMIC_ACQUIRE) != 0u;
        m->ifm_current = IFM_IEEE80211 | IFM_AUTO;
        m->ifm_mask = 0;
        m->ifm_status = IFM_AVALID | (up ? IFM_ACTIVE : 0);
        m->ifm_active = IFM_IEEE80211 | IFM_AUTO;
        m->ifm_count = 1;
        return 0;
    }
    case SIOCSIFFLAGS:
    case SIOCSIFMTU:
    case SIOCADDMULTI:
    case SIOCDELMULTI:
    case SIOCSIFADDR:
    case SIOCSIFMEDIA:
        return 0;
    default:
        return EOPNOTSUPP;
    }
}

errno_t awdlIfOutput(ifnet_t, mbuf_t m) {
    OutputFn fn = __atomic_load_n(&gAwdl.output, __ATOMIC_ACQUIRE);
    if (!fn) {
        if (m) mbuf_freem(m);
        return ENETDOWN;
    }
    return fn(m);
}

errno_t awdlIfIoctl(ifnet_t, unsigned long cmd, void *data) {
    IoctlFn fn = __atomic_load_n(&gAwdl.ioctl, __ATOMIC_ACQUIRE);
    if (fn) {
        const int rc = fn(cmd, data);
        if (rc != EOPNOTSUPP) return rc;
    }
    switch (cmd) {
    case SIOCGIFMEDIA: {
        if (!data) return EINVAL;
        auto *m = static_cast<struct ifmediareq *>(data);
        const bool up = __atomic_load_n(&gAwdl.linkUp, __ATOMIC_ACQUIRE) != 0u;
        m->ifm_current = IFM_IEEE80211 | IFM_AUTO;
        m->ifm_mask = 0;
        m->ifm_status = IFM_AVALID | (up ? IFM_ACTIVE : 0);
        m->ifm_active = IFM_IEEE80211 | IFM_AUTO;
        m->ifm_count = 1;
        return 0;
    }
    case SIOCSIFFLAGS:
    case SIOCSIFMTU:
    case SIOCADDMULTI:
    case SIOCDELMULTI:
    case SIOCSIFADDR:
    case SIOCSIFMEDIA:
        return 0;
    default:
        return EOPNOTSUPP;
    }
}

IOService *publishChild(IOService *svc, IOService *provider, const char *name) {
    if (!svc || !provider || !svc->attach(provider)) {
        OSSafeReleaseNULL(svc);
        return nullptr;
    }
    svc->setName(name);
    if (!svc->start(provider)) {
        svc->detach(provider);
        svc->release();
        return nullptr;
    }
    svc->registerService();
    return svc;
}

void publishWifiRegistry() {
    if (gWifi.published) return;
    opd2515_wifi_ifnet27_static_init();
    IOService *platform = IOService::getPlatform();
    if (!platform) return;

    if (IONetworkStack *stack = OSTypeAlloc(IONetworkStack)) {
        if (!stack->init()) {
            stack->release();
        } else {
            stack->setProperty("NativeSandboxGrantProcess", "*");
            if (publishChild(stack, platform, "IONetworkStack")) {
                stack->release();
            }
        }
        // publishChild() already releases stack on failure.
    }

    IO80211Controller *ctrl = OSTypeAlloc(IO80211Controller);
    IO80211Interface *wlan = OSTypeAlloc(IO80211Interface);
    if (!ctrl || !wlan || !ctrl->init() || !wlan->init()) {
        OSSafeReleaseNULL(ctrl);
        OSSafeReleaseNULL(wlan);
        return;
    }
    if (OSData *macData = OSData::withBytes(gWifi.mac, 6u)) {
        ctrl->setProperty("IOMACAddress", macData);
        macData->release();
    }
    ctrl->setProperty("IOBuiltin", true);
    ctrl->setProperty("NativeSandboxGrantProcess", "*");
    ctrl = static_cast<IO80211Controller *>(publishChild(ctrl, platform, "Opd2515WLANController"));
    if (!ctrl) {
        wlan->release();
        return;
    }
    wlan->setProperty("IOInterfaceName", "en0");
    wlan->setProperty("BSD Name", "en0");
    wlan->setProperty("IOInterfaceNamePrefix", "en");
    if (OSNumber *t = OSNumber::withNumber(static_cast<unsigned long long>(IFT_ETHER), 32)) {
        wlan->setProperty("IOInterfaceType", t);
        t->release();
    }
    if (OSNumber *u = OSNumber::withNumber(0ULL, 32)) {
        wlan->setProperty("IOInterfaceUnit", u);
        u->release();
    }
    wlan->setProperty("IOBuiltin", true);
    wlan->setProperty("IOPrimaryInterface", true);
    wlan->setProperty("IO80211InterfaceRole", "Infrastructure");
    wlan->setProperty("NativeSandboxGrantProcess", "*");
    if (publishChild(wlan, ctrl, "Opd2515WLAN")) {
        wlan->release();
        gController = ctrl; // kept retained for optional awdl0 child
        gWifi.published = true;
    } else {
        ctrl->release();
    }
}

void publishAwdlRegistry() {
    if (gAwdl.published || !gController) return;
    IO80211P2PInterface *awdl = OSTypeAlloc(IO80211P2PInterface);
    if (!awdl || !awdl->init()) {
        OSSafeReleaseNULL(awdl);
        return;
    }
    awdl->setProperty("IOInterfaceName", "awdl0");
    awdl->setProperty("BSD Name", "awdl0");
    awdl->setProperty("IOInterfaceNamePrefix", "awdl");
    if (OSNumber *t = OSNumber::withNumber(static_cast<unsigned long long>(IFT_ETHER), 32)) {
        awdl->setProperty("IOInterfaceType", t);
        t->release();
    }
    if (OSNumber *u = OSNumber::withNumber(0ULL, 32)) {
        awdl->setProperty("IOInterfaceUnit", u);
        u->release();
    }
    awdl->setProperty("IOBuiltin", true);
    awdl->setProperty("IO80211InterfaceRole", "AWDL");
    awdl->setProperty("NativeSandboxGrantProcess", "*");
    if (publishChild(awdl, gController, "Opd2515AWDL")) {
        awdl->release();
        gAwdl.published = true;
    }
}

volatile uint32_t gQuietProbeStarted = 0;

void logIokitBusyOnce() {
    IOService *root = IOService::getServiceRoot();
    if (!root) return;
    const UInt32 busy = root->getBusyState();
    if (!busy) {
        sm8845_usbcon_printf("[wifi-if27] IOKit is quiet\r\n");
        return;
    }
    char line[140];
    int at = snprintf(line, sizeof(line), "[wifi-if27] IOKit busy=%u:", static_cast<unsigned>(busy));
    unsigned shown = 0;
    if (IORegistryIterator *it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively)) {
        while (OSObject *o = it->getNextObject()) {
            IOService *svc = OSDynamicCast(IOService, o);
            if (!svc || !svc->getBusyState()) continue;
            bool busyChild = false;
            if (OSIterator *ch = svc->getChildIterator(gIOServicePlane)) {
                while (OSObject *c = ch->getNextObject()) {
                    IOService *cs = OSDynamicCast(IOService, c);
                    if (cs && cs->getBusyState()) { busyChild = true; break; }
                }
                ch->release();
            }
            if (busyChild) continue;
            if (at < static_cast<int>(sizeof(line)) - 4) {
                at += snprintf(line + at, sizeof(line) - at, " %s(%s)",
                               svc->getName(), svc->getMetaClass()->getClassName());
            }
            if (++shown >= 6u) break;
        }
        it->release();
    }
    sm8845_usbcon_printf("%s\r\n", line);
}

void iokitQuietProbeThread(void *, wait_result_t) {
    static const uint32_t kDelaysMs[] = { 5000u, 10000u, 15000u };
    for (unsigned i = 0; i < 3u; ++i) {
        IOSleep(kDelaysMs[i]);
        logIokitBusyOnce();
    }
    thread_terminate(current_thread());
}

} // namespace

// Only inline data is dispatched. Neither the pointer nor the kernel flag
// supplied in the wire request is ever passed on to a driver.
class IO80211APIUserClient : public IOUserClient {
    OSDeclareDefaultStructors(IO80211APIUserClient)
    struct Message {
        uint32_t cmd, sent;
        uint8_t payload[0x3c00];
        opd2515_a80211::Apple80211Req request;
    };
    static_assert(sizeof(Message) == 0x3c30, "Apple80211 message layout");
    bool peer = false;
    bool closed = false, listening = false, hasWake = false;
    IOBufferMemoryDescriptor *records = nullptr, *offsets = nullptr;
    OSAsyncReference64 wake = {};
    uint16_t sequence = 0;
    IO80211APIUserClient *next = nullptr;
    static IO80211APIUserClient *listeners;
    static IOLock *eventLock;

    void unlinkLocked() {
        auto **slot = &listeners;
        while (*slot && *slot != this) slot = &(*slot)->next;
        if (*slot) *slot = next;
        next = nullptr;
        listening = false;
    }

    void stopEvents(bool closing) {
        if (!peer || !eventLock) return;
        OSAsyncReference64 old = {};
        IOLockLock(eventLock);
        if (closing) closed = true;
        unlinkLocked();
        const bool release = hasWake;
        if (release) memcpy(old, wake, sizeof(old));
        hasWake = false;
        IOLockUnlock(eventLock);
        if (release) releaseAsyncReference64(old);
    }

    IOReturn configureEvents(uint32_t selector, IOExternalMethodArguments *a) {
        if (!peer || !eventLock) return kIOReturnUnsupported;
        if (selector == 4) { stopEvents(false); return kIOReturnSuccess; }
        if (selector == 2 && (!a->asyncReference || !a->asyncReferenceCount ||
            a->asyncReferenceCount > kOSAsyncRef64Count || a->asyncWakePort == MACH_PORT_NULL))
            return kIOReturnBadArgument;
        OSAsyncReference64 old = {};
        bool release = false;
        IOReturn rc = kIOReturnSuccess;
        IOLockLock(eventLock);
        if (closed) rc = kIOReturnNotOpen;
        else if (selector == 2) {
            release = hasWake;
            if (release) memcpy(old, wake, sizeof(old));
            memset(wake, 0, sizeof(wake));
            memcpy(wake, a->asyncReference, a->asyncReferenceCount * sizeof(io_user_reference_t));
            hasWake = true;
        } else if (!listening) {
            memset(records->getBytesNoCopy(), 0, OPD_AWDL_IOUC_RING_BYTES);
            memset(offsets->getBytesNoCopy(), 0, OPD_AWDL_IOUC_STATE_BYTES);
            sequence = 0;
            next = listeners;
            listeners = this;
            listening = true;
        }
        IOLockUnlock(eventLock);
        if (release) releaseAsyncReference64(old);
        return rc;
    }

    IOReturn request(IOExternalMethodArguments *a, Message &m) {
        using namespace opd2515_a80211;
        if (auto *in = a->structureInputDescriptor) {
            if (in->getLength() != sizeof(m) || in->prepare() != kIOReturnSuccess)
                return kIOReturnBadArgument;
            const auto got = in->readBytes(0, &m, sizeof(m));
            in->complete();
            if (got != sizeof(m)) return kIOReturnVMError;
        } else {
            if (!a->structureInput || a->structureInputSize != sizeof(m)) return kIOReturnBadArgument;
            memcpy(&m, a->structureInput, sizeof(m));
        }
        const bool set = m.cmd == kSiocSa80211;
        if ((!set && m.cmd != kSiocGa80211) || m.sent > sizeof(m.payload))
            return kIOReturnBadArgument;
        auto *out = a->structureOutputDescriptor;
        const uint64_t room = out ? a->structureOutputDescriptorSize : a->structureOutputSize;
        if (!set && (!room || (out ? room > out->getLength() : !a->structureOutput)))
            return kIOReturnBadArgument;
        auto &r = m.request;
        uint32_t n = r.req_len;
        if (!n && set) n = m.sent;
        if (!n && !set && room != 4) n = room > sizeof(m.payload) ? sizeof(m.payload) : uint32_t(room);
        if (n > sizeof(m.payload) || (set && n > m.sent)) return kIOReturnBadArgument;
        r.req_data = 0;
        r.req_kernel = 1;
        r.req_len = n;
        memset(r.req_if_name, 0, sizeof(r.req_if_name));
        if (peer) memcpy(r.req_if_name, "awdl0", 5);
        else memcpy(r.req_if_name, "en0", 3);
        const auto fn = __atomic_load_n(peer ? &gAwdl.kreq : &gWifi.kreq, __ATOMIC_ACQUIRE);
        if (!fn) return kIOReturnNotReady;
        memset(m.payload + m.sent, 0, sizeof(m.payload) - m.sent);
        int rc = fn(m.cmd, &r, m.payload, n);
        // Apple80211 callers consume BSD status codes from method 0.
        if (rc || set) {
            a->structureOutputDescriptorSize = 0;
            a->structureOutputSize = 0;
            return static_cast<IOReturn>(rc);
        }
        if (r.req_len > n) return kIOReturnNoSpace;
        const void *src = r.req_len ? static_cast<const void *>(m.payload) : &r.req_val;
        const uint32_t bytes = r.req_len ? r.req_len : sizeof(r.req_val);
        if (bytes > room) return kIOReturnNoSpace;
        if (out) {
            if (out->prepare() != kIOReturnSuccess) return kIOReturnVMError;
            const auto wrote = out->writeBytes(0, src, bytes);
            out->complete();
            if (wrote != bytes) return kIOReturnVMError;
            a->structureOutputDescriptorSize = bytes;
        } else {
            memcpy(a->structureOutput, src, bytes);
            a->structureOutputSize = bytes;
        }
        return kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override {
        peer = OSDynamicCast(IO80211P2PInterface, provider) != nullptr;
        if (peer) {
            if (!eventLock) return false;
            const IOOptionBits opts = IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared);
            records = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, opts, OPD_AWDL_IOUC_RING_BYTES, page_size);
            offsets = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, opts, OPD_AWDL_IOUC_STATE_BYTES, page_size);
            if (!records || !offsets || !records->getBytesNoCopy() || !offsets->getBytesNoCopy()) return false;
        }
        return IOUserClient::start(provider);
    }
    static void initEvents() {
        if (!eventLock) eventLock = IOLockAlloc();
    }
    static void emit(uint32_t code, const void *payload, size_t len) {
        if (!eventLock) return;
        clock_sec_t sec = 0;
        clock_usec_t usec = 0;
        clock_get_calendar_microtime(&sec, &usec);
        IOLockLock(eventLock);
        for (auto *c = listeners; c; c = c->next) {
            auto *ring = static_cast<uint8_t *>(c->records->getBytesNoCopy());
            auto *state = static_cast<opd_awdl_iouc_ring_state *>(c->offsets->getBytesNoCopy());
            if (opd_awdl_iouc_ring_write(ring, OPD_AWDL_IOUC_RING_BYTES, state, &c->sequence,
                                         code, "awdl0", payload, len, sec, usec) && c->hasWake)
                c->sendAsyncResult64WithOptions(c->wake, kIOReturnSuccess, nullptr, 0, kIOUserNotifyOptionCanDrop);
        }
        IOLockUnlock(eventLock);
    }
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **mem) override {
        if (!peer || !options || !mem || (type != 1 && type != 2)) return kIOReturnBadArgument;
        IOLockLock(eventLock);
        if (!listening || closed) { IOLockUnlock(eventLock); return kIOReturnNotReady; }
        *mem = type == 1 ? records : offsets;
        *options = type == 1 ? kIOMapReadOnly : 0;
        (*mem)->retain();
        IOLockUnlock(eventLock);
        return kIOReturnSuccess;
    }
    void free() override {
        stopEvents(true);
        OSSafeReleaseNULL(records);
        OSSafeReleaseNULL(offsets);
        IOUserClient::free();
    }
    IOReturn clientClose() override {
        stopEvents(true);
        terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                            IOExternalMethodDispatch *, OSObject *, void *) override {
        if (isInactive()) return kIOReturnNotOpen;
        if (!a || a->scalarInputCount || a->scalarOutputCount) return kIOReturnBadArgument;
        if (selector >= 2 && selector <= 4) return configureEvents(selector, a);
        if (selector == 1 || selector == 5 || selector == 7) {
            if (!a->structureOutput || !a->structureOutputSize || a->structureOutputDescriptor)
                return kIOReturnBadArgument;
            *static_cast<uint8_t *>(a->structureOutput) = (selector == 1 || (selector == 5 && peer)) ? 1 : 0;
            a->structureOutputSize = 1;
            return kIOReturnSuccess;
        }
        if (selector) return kIOReturnUnsupported;
        auto *m = static_cast<Message *>(IOMallocData(sizeof(Message)));
        if (!m) return kIOReturnNoMemory;
        IOReturn result = request(a, *m);
        memset(m, 0, sizeof(Message));
        IOFreeData(m, sizeof(Message));
        return result;
    }
};
IO80211APIUserClient *IO80211APIUserClient::listeners = nullptr;
IOLock *IO80211APIUserClient::eventLock = nullptr;
OSDefineMetaClassAndStructors(IO80211APIUserClient, IOUserClient)

IOReturn IO80211Interface::newUserClient(task_t task, void *security, UInt32 type,
                                        OSDictionary *, IOUserClient **handler) {
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    if (type) return kIOReturnUnsupported;
    char pname[32] = {};
    proc_selfname(pname, sizeof(pname));
    pname[sizeof(pname) - 1] = '\0';
    const bool peer = OSDynamicCast(IO80211P2PInterface, this) != nullptr;
#if !defined(XNU_TARGET_OS_OSX) || !XNU_TARGET_OS_OSX
    // Match proven liuqin-ipados27 (24A446): force wifid/configd onto the BSD SIOCGA80211/SIOCSA80211 ioctl path.
    if (!peer) {
        static uint32_t sEn0UcRefused = 0;
        if (sEn0UcRefused < 6u) {
            ++sEn0UcRefused;
            sm8845_usbcon_printf("[wifi-if27] en0 uc type=%u proc=%s -> kIOReturnUnsupported (BSD ioctl path)\r\n",
                                 unsigned(type), pname);
        }
        return kIOReturnUnsupported;
    }
#endif
    bool allowed = security &&
        (IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator) == kIOReturnSuccess);
    if (!allowed && security) {
        static const char *const kSystemWifiProcs[] = {
            "wifid", "wifip2pd", "airportd", "sharingd",
            "configd", "WirelessRadioMan", "Preferences", "SpringBoard",
        };
        for (size_t i = 0; i < sizeof(kSystemWifiProcs) / sizeof(kSystemWifiProcs[0]); ++i) {
            if (strcmp(pname, kSystemWifiProcs[i]) == 0) {
                allowed = true;
                break;
            }
        }
    }
    if (!allowed) {
        sm8845_usbcon_printf("[wifi-if27] api open refused (privilege) proc=%s\r\n", pname);
        return kIOReturnNotPrivileged;
    }
    auto *client = OSTypeAlloc(IO80211APIUserClient);
    if (!client) return kIOReturnNoMemory;
    if (!client->initWithTask(task, security, type) || !client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnNotReady;
    }
    if (!peer) opd2515_wifi_net_on_client_opened();
    *handler = client;
    sm8845_usbcon_printf("[wifi-if27] api open peer=%u proc=%s\r\n", unsigned(peer), pname);
    return kIOReturnSuccess;
}

extern "C" {

void opd2515_wifi_publish_dt_mac(const uint8_t mac[6]) {
    if (!mac) return;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        chosen->setProperty("mac-address-wifi0", const_cast<uint8_t *>(mac), 6u);
        chosen->release();
    }
    if (IORegistryEntry *wlan = IORegistryEntry::fromPath("/arm-io/wlan", gIODTPlane)) {
        wlan->setProperty("local-mac-address", const_cast<uint8_t *>(mac), 6u);
        wlan->release();
    } else {
        static uint32_t sWarned = 0;
        if (!sWarned) {
            sWarned = 1u;
            sm8845_usbcon_printf("[wifi-if27] WARNING: /arm-io/wlan not found in IODeviceTree\r\n");
        }
    }
}

void opd2515_wifi_publish_early_dt_mac(void) {
    ensureWifiMac();
    opd2515_wifi_publish_dt_mac(gWifi.mac);
}

void opd2515_wifi_ifnet27_static_init(void) {
    if (__atomic_exchange_n(&gMetaRegistered, 1u, __ATOMIC_ACQ_REL) != 0u) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        __atomic_store_n(&gMetaRegistered, 0u, __ATOMIC_RELEASE);
        return;
    }
    opd2515_wifi_ifnet27_ctors();
    IO80211APIUserClient::initEvents();
    (void)OSMetaClass::postModLoad(handle);
}

bool opd2515_ethernet_get_mac(uint8_t out[6]) {
    if (!out) return false;
    ensureWifiMac();
    memcpy(out, gWifi.mac, 6u);
    return true;
}

bool opd2515_ethernet_wifi_attach(int (*output)(void *mbuf),
                                  int (*request)(unsigned long, void *),
                                  int (*kernelRequest)(unsigned long, void *, void *, uint32_t)) {
    if (gWifi.attached) return true;
    ensureWifiMac();
    opd2515_wifi_publish_dt_mac(gWifi.mac);
    __atomic_store_n(&gWifi.output, output, __ATOMIC_RELEASE);
    __atomic_store_n(&gWifi.ioctl, request, __ATOMIC_RELEASE);
    __atomic_store_n(&gWifi.kreq, kernelRequest, __ATOMIC_RELEASE);

    struct ifnet_init_eparams p;
    memset(&p, 0, sizeof(p));
    p.ver = IFNET_INIT_CURRENT_VERSION;
    p.len = sizeof(p);
    p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
    p.name = "en";
    p.unit = 0;
    p.family = IFNET_FAMILY_ETHERNET;
    p.subfamily = IFNET_SUBFAMILY_WIFI;
    p.type = IFT_ETHER;
    p.output = wifiIfOutput;
    p.demux = ether_demux;
    p.add_proto = ether_add_proto;
    p.del_proto = ether_del_proto;
    p.check_multi = ether_check_multi;
    p.framer = ether_frameout;
    p.ioctl = wifiIfIoctl;
    p.event = ifEventStub;
    static const uint8_t kBcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    p.broadcast_addr = kBcast;
    p.broadcast_len = 6u;

    ifnet_t ifp = nullptr;
    errno_t err = ifnet_allocate_extended(&p, &ifp);
    if (err != 0 || !ifp) {
        sm8845_usbcon_printf("[wifi-if27] en0 ifnet_allocate_extended failed: %d\r\n", err);
        return false;
    }
    ifnet_set_mtu(ifp, 1500u);
    ifnet_set_flags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xffffu);
    ifnet_set_baudrate(ifp, 866000000ULL);
    ifnet_set_hdrlen(ifp, 14u);
    ifnet_set_addrlen(ifp, 6u);
    ifnet_set_eflags(ifp, IFEF_ENQUEUE_MULTI, IFEF_ENQUEUE_MULTI);
    err = ifnet_attach(ifp, nullptr);
    if (err != 0) {
        sm8845_usbcon_printf("[wifi-if27] en0 ifnet_attach failed: %d\r\n", err);
        ifnet_release(ifp);
        return false;
    }
    ifnet_set_lladdr(ifp, gWifi.mac, 6u);
    (void)bpf_attach(ifp, DLT_EN10MB, 14u, nullptr, nullptr);
    ifnet_set_flags(ifp, IFF_UP, IFF_UP);
    gWifi.ifp = ifp;
    gWifi.attached = true;
    sm8845_usbcon_printf("[wifi-if27] en0 attached (%02x:%02x:%02x:%02x:%02x:%02x)\r\n",
                         gWifi.mac[0], gWifi.mac[1], gWifi.mac[2],
                         gWifi.mac[3], gWifi.mac[4], gWifi.mac[5]);
    return true;
}

void opd2515_ethernet_wifi_link(bool up) {
    __atomic_store_n(&gWifi.linkUp, up ? 1u : 0u, __ATOMIC_RELEASE);
    if (!gWifi.ifp) return;
    ifnet_set_flags(gWifi.ifp, up ? (IFF_UP | IFF_RUNNING) : IFF_UP, IFF_UP | IFF_RUNNING);
    postDlLinkEvent("en", 0u, up);
}

void opd2515_ethernet_wifi_speed(uint64_t bps) {
    if (gWifi.ifp && bps) ifnet_set_baudrate(gWifi.ifp, bps);
}

void *opd2515_ethernet_ifnet(void) {
    return gWifi.ifp;
}

void opd2515_ethernet_publish_ready(void) {
    publishWifiRegistry();
    if (gAwdl.attached) publishAwdlRegistry();
    if (__atomic_exchange_n(&gQuietProbeStarted, 1u, __ATOMIC_ACQ_REL) == 0u) {
        thread_t th = nullptr;
        if (kernel_thread_start(iokitQuietProbeThread, nullptr, &th) == KERN_SUCCESS) {
            thread_deallocate(th);
        }
    }
}

bool opd2515_ethernet_awdl_attach(int (*output)(void *mbuf),
                                  int (*request)(unsigned long, void *),
                                  int (*kernelRequest)(unsigned long, void *, void *, uint32_t)) {
    if (gAwdl.attached) return true;
    ensureAwdlMac();
    __atomic_store_n(&gAwdl.output, output, __ATOMIC_RELEASE);
    __atomic_store_n(&gAwdl.ioctl, request, __ATOMIC_RELEASE);
    __atomic_store_n(&gAwdl.kreq, kernelRequest, __ATOMIC_RELEASE);

    struct ifnet_init_eparams p;
    memset(&p, 0, sizeof(p));
    p.ver = IFNET_INIT_CURRENT_VERSION;
    p.len = sizeof(p);
    p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
    p.name = "awdl";
    p.unit = 0;
    p.family = IFNET_FAMILY_ETHERNET;
    p.subfamily = IFNET_SUBFAMILY_WIFI;
    p.type = IFT_ETHER;
    p.output = awdlIfOutput;
    p.demux = ether_demux;
    p.add_proto = ether_add_proto;
    p.del_proto = ether_del_proto;
    p.check_multi = ether_check_multi;
    p.framer = ether_frameout;
    p.ioctl = awdlIfIoctl;
    p.event = ifEventStub;
    static const uint8_t kBcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    p.broadcast_addr = kBcast;
    p.broadcast_len = 6u;

    ifnet_t ifp = nullptr;
    errno_t err = ifnet_allocate_extended(&p, &ifp);
    if (err != 0 || !ifp) {
        sm8845_usbcon_printf("[wifi-if27] awdl0 ifnet_allocate_extended failed: %d\r\n", err);
        return false;
    }
    ifnet_set_mtu(ifp, 1500u);
    ifnet_set_flags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xffffu);
    ifnet_set_baudrate(ifp, 433000000ULL);
    ifnet_set_hdrlen(ifp, 14u);
    ifnet_set_addrlen(ifp, 6u);
    ifnet_set_eflags(ifp, IFEF_ENQUEUE_MULTI | IFEF_AWDL, IFEF_ENQUEUE_MULTI | IFEF_AWDL);
    err = ifnet_attach(ifp, nullptr);
    if (err != 0) {
        sm8845_usbcon_printf("[wifi-if27] awdl0 ifnet_attach failed: %d\r\n", err);
        ifnet_release(ifp);
        return false;
    }
    ifnet_set_lladdr(ifp, gAwdl.mac, 6u);
    (void)bpf_attach(ifp, DLT_EN10MB, 14u, nullptr, nullptr);
    ifnet_set_flags(ifp, IFF_UP, IFF_UP);
    gAwdl.ifp = ifp;
    gAwdl.attached = true;
    publishAwdlRegistry();
    sm8845_usbcon_printf("[wifi-if27] awdl0 attached (%02x:%02x:%02x:%02x:%02x:%02x)\r\n",
                         gAwdl.mac[0], gAwdl.mac[1], gAwdl.mac[2],
                         gAwdl.mac[3], gAwdl.mac[4], gAwdl.mac[5]);
    return true;
}

void opd2515_ethernet_awdl_link(bool up) {
    __atomic_store_n(&gAwdl.linkUp, up ? 1u : 0u, __ATOMIC_RELEASE);
    if (!gAwdl.ifp) return;
    ifnet_set_flags(gAwdl.ifp, up ? (IFF_UP | IFF_RUNNING) : IFF_UP, IFF_UP | IFF_RUNNING);
    postDlLinkEvent("awdl", 0u, up);
}

void *opd2515_ethernet_awdl_ifnet(void) {
    return gAwdl.ifp;
}

bool opd2515_ethernet_awdl_mac(uint8_t out[6]) {
    if (!out) return false;
    ensureAwdlMac();
    memcpy(out, gAwdl.mac, 6u);
    return true;
}

void opd2515_ethernet_awdl_set_mac(const uint8_t mac[6]) {
    if (!mac) return;
    memcpy(gAwdl.mac, mac, 6u);
    gAwdl.macValid = true;
    if (gAwdl.ifp) {
        ifnet_set_lladdr(gAwdl.ifp, gAwdl.mac, 6u);
    }
}

void opd2515_ethernet_awdl_post_event(uint32_t code, const void *payload, size_t len) {
    IO80211APIUserClient::emit(code, payload, len);
    // postAwdlEvent already handles BSD notifications. AF_RX stays on the private ring.
}

} // extern "C"
