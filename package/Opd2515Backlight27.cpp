// SPDX-License-Identifier: BSD-2-Clause-Patent
// CoreBrightness on 24A446. XN254's nominal SDR curve is in 16.16 nits.
// DCS transfers run on the DPU's coalescing worker, never on backboardd.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>
#include "Opd2515Backlight.h"

extern "C" {
kern_return_t OSKextLoadKextWithIdentifier(const char *);
void opd2515_dpu_set_backlight(int pct);
void opd2515_dpu_set_backlight_raw_dbv(uint32_t level);
void opd2515_dpu_set_restore_backlight_pct(int pct);
int opd2515_dpu_get_backlight_pct(void);
void opd2515_backlight_publish(int pct);
void opd2515_backlight27_probe(void);
void opd2515_backlight_set_screen_off(int off);
void opd2515_backlight_prepare_wake_pct(void);
void opd2515_backlight_request_lock_fade(uint32_t gen);
bool opd2515_buttons_lock_pending(uint32_t gen);
int opd2515_backlight27_is_active(void);
bool opd2515_backlight27_request_wake(void);
uint32_t opd2515_backlight27_requests(void);
void opd2515_buttons_set_screen_off(int off, const char *reason);
extern volatile uint32_t native_legacy_panel_off;
}

namespace {
using namespace opd2515_bl;
IOService *gService;
IOLock *gLock;
thread_call_t gScreenCall;
volatile int32_t gPendingOff = -1;
int gLastPct = 55;
int gSteadyPct = 55;
int gPendingDropPct = 0;
bool gFadeInProgress = false;
uint64_t gPendingDropAbs = 0;
uint64_t gWakeIgnoreDimUntil = 0;
uint32_t gRequests = 0;
uint64_t gManualOffUntil = 0;

constexpr uint64_t kSteadyDropNs = 1500000000ULL;
constexpr uint64_t kWakeIgnoreDimNs = 450000000ULL;

void maybePromotePendingDropLocked(uint64_t now) {
    if (gPendingDropPct <= 0 || gPendingDropAbs == 0ULL || now < gPendingDropAbs) return;
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(now - gPendingDropAbs, &ns);
    if (ns >= kSteadyDropNs) {
        gSteadyPct = gPendingDropPct;
        gPendingDropPct = 0;
        gPendingDropAbs = 0ULL;
    }
}

void trackSteadyPctLocked(int pct, uint64_t now) {
    gLastPct = pct;
    if (pct >= gSteadyPct) {
        gSteadyPct = pct;
        gPendingDropPct = 0;
        gPendingDropAbs = 0ULL;
    } else if (pct != gPendingDropPct) {
        gPendingDropPct = pct;
        gPendingDropAbs = now;
    }
}

void screenTransitionWork(thread_call_param_t, thread_call_param_t) {
    for (;;) {
        IOLockLock(gLock);
        const int32_t want = gPendingOff;
        gPendingOff = -1;
        gFadeInProgress = (want == 1);
        const int startPct = gLastPct > 0 ? gLastPct : (gSteadyPct > 0 ? gSteadyPct : 55);
        IOLockUnlock(gLock);
        if (want != 0 && want != 1) break;
        if (want == 1) {
            // Smooth ~240 ms Gamma-2.0 OLED fade-out down to DBV 0 using raw DCS 0x51 writes.
            // Starts from current gLastPct (never flashes brighter) while keeping gSteadyPct
            // untouched so CoreBrightness's rapid pre-lock dim ramp never traps wake at 5%.
            if (__atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) == 0u) {
                const uint32_t startDbv = opd2515_bl::dbv(startPct);
                for (int i = 19; i >= 0; --i) {
                    IOLockLock(gLock);
                    const bool wakePending = (gPendingOff == 0);
                    IOLockUnlock(gLock);
                    if (wakePending) break;
                    const uint32_t dbv = (startDbv * static_cast<uint32_t>(i) * static_cast<uint32_t>(i)) / (20u * 20u);
                    opd2515_dpu_set_backlight_raw_dbv(dbv);
                    IOSleep(12);
                }
            }
            IOLockLock(gLock);
            const bool cancelled = (gPendingOff == 0);
            if (cancelled) {
                gLastPct = gSteadyPct >= 5 ? gSteadyPct : 55;
                gPendingDropPct = 0;
                gPendingDropAbs = 0;
                opd2515_dpu_set_backlight(gLastPct);
            }
            IOLockUnlock(gLock);
            if (cancelled) continue;
            opd2515_buttons_set_screen_off(1, "bl");
        } else {
            opd2515_buttons_set_screen_off(0, "bl");
        }
    }
}

void scheduleScreenStateLocked(int wantOff) {
    gPendingOff = wantOff ? 1 : 0;
}
constexpr uint32_t kCurve[] = {
    0, 30u<<16, 36u<<16, 44u<<16, 54u<<16, 66u<<16, 80u<<16, 98u<<16, 120u<<16,
    147u<<16, 179u<<16, 219u<<16, 268u<<16, 328u<<16, 401u<<16, 491u<<16, kMaxNits<<16
};

bool number(OSDictionary *d, const char *key, uint32_t value) {
    OSNumber *n = OSNumber::withNumber(value, 32);
    const bool ok = n && d->setObject(key, n);
    OSSafeReleaseNULL(n);
    return ok;
}

bool range(OSDictionary *d, const char *key, uint32_t low, uint32_t high, uint32_t value) {
    OSDictionary *r = OSDictionary::withCapacity(3);
    const bool ok = r && number(r, "min", low) && number(r, "max", high) &&
                    number(r, "value", value) && d->setObject(key, r);
    OSSafeReleaseNULL(r);
    return ok;
}

// Accept both direct setters and IODisplay parameter dictionaries.
OSNumber *parameter(OSDictionary *d, const char *key) {
    OSObject *item = d->getObject(key);
    if (auto *rangeDict = OSDynamicCast(OSDictionary, item)) item = rangeDict->getObject("value");
    return OSDynamicCast(OSNumber, item);
}

bool publish(IOService *service, int pct) {
    OSDictionary *params = OSDictionary::withCapacity(3);
    const uint32_t milli = pct ? milliNits(pct) : 0;
    const bool ok = params &&
        range(params, "brightness", 0, kSliderMax, pct ? slider(pct) : 0) &&
        range(params, "brightness-nits", 0, kCurve[16], (milli / 1000u) << 16) &&
        range(params, "BrightnessMilliNits", milliNits(kMinPct), milliNits(100), milli) &&
        service->setProperty("IODisplayParameters", params);
    OSSafeReleaseNULL(params);
    return ok;
}

bool calibrate(IOService *s) {
    OSDictionary *cal = OSDictionary::withCapacity(6);
    OSData *table = OSData::withBytes(kCurve, sizeof(kCurve));
    OSData *peak = OSData::withBytes(&kCurve[16], sizeof(uint32_t));
    const bool ok = cal && table && peak &&
        number(cal, "lMinProduct", kCurve[1]) && number(cal, "lMinPanel", kCurve[1]) &&
        number(cal, "lMidProduct", kCurve[8]) && number(cal, "lMidPanel", kCurve[8]) &&
        number(cal, "lMaxProduct", kCurve[16]) && number(cal, "lMaxPanel", kCurve[16]) &&
        s->setProperty("backlight-calibration-parameters", cal) &&
        s->setProperty("backlight-marketing-table", table) &&
        s->setProperty("LminProduct", 30ULL, 32) && s->setProperty("LmidProduct", 120ULL, 32) &&
        s->setProperty("LmaxProduct", peak) && s->setProperty("Built-In", true);
    OSSafeReleaseNULL(peak);
    OSSafeReleaseNULL(table);
    OSSafeReleaseNULL(cal);
    return ok;
}
}

// AppleARMPlatform owns AppleARMBacklight. Resolve its metaclass by name only
// for the published instance. Keep the compiler's signed arm64e vtable intact.
class Opd2515Backlight27 final : public IOService {
    OSDeclareDefaultStructors(Opd2515Backlight27)
    const OSMetaClass *apple = nullptr;
public:
    bool configure(const OSMetaClass *base) {
        if (!base || !calibrate(this) || !publish(this, gLastPct)) return false;
        __atomic_store_n(&apple, base, __ATOMIC_RELEASE);
        if (setProperty("NativeSandboxGrantProcess", "backboardd") &&
            setProperty("backlight-control", true)) return true;
        __atomic_store_n(&apple, static_cast<const OSMetaClass *>(nullptr), __ATOMIC_RELEASE);
        return false;
    }

    IOReturn setProperties(OSObject *obj) override {
        OSDictionary *d = OSDynamicCast(OSDictionary, obj);
        if (!d) return kIOReturnBadArgument;
        if (auto *params = OSDynamicCast(OSDictionary, d->getObject("IODisplayParameters"))) d = params;
        OSNumber *n = parameter(d, "brightness-nits");
        OSNumber *level = parameter(d, "brightness");
        OSNumber *milli = parameter(d, "BrightnessMilliNits");
        if (!n && !level && !milli) return kIOReturnSuccess;
        const uint32_t value = (n ? n : level ? level : milli)->unsigned32BitValue();
        const int32_t signedValue = static_cast<int32_t>(value);
        // Preserve signed 16.16 blanking requests. A zero milli-nits slider
        // value is the SDR minimum, not a request to power off the panel.
        const int pct = ((n || level) && signedValue <= 0) ? 0 : static_cast<int>(
            n ? pctFromFixedNits(signedValue) :
            level ? pctFromSlider(value) : pctFromMilliNits(value));
        __atomic_add_fetch(&gRequests, 1u, __ATOMIC_RELAXED);
        const uint64_t now = mach_absolute_time();
        IOLockLock(gLock);
        bool enterWork = false;
        maybePromotePendingDropLocked(now);
        if (pct == 0) {
            if (__atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) == 0u || gPendingOff == 0) {
                scheduleScreenStateLocked(1);
                enterWork = true;
            }
        } else {
            const uint32_t off = __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE);
            if (!off || now >= gManualOffUntil) {
                if (!off && now < gWakeIgnoreDimUntil && pct <= 5 && gSteadyPct >= 15) {
                    // Ignore CoreBrightness stale 5% tail immediately after wake.
                    IOLockUnlock(gLock);
                    return kIOReturnSuccess;
                }
                trackSteadyPctLocked(pct, now);
                if (off || gPendingOff == 1 || gFadeInProgress) {
                    gManualOffUntil = 0;
                    // Override any queued or in-progress OFF fade and wake through the unified
                    // screen-state owner so DPU ULPS, Goodix touch, and backlight come up together.
                    scheduleScreenStateLocked(0);
                    enterWork = true;
                } else {
                    gPendingOff = -1;
                    opd2515_dpu_set_backlight(pct);
                    // Keep synchronous reads consistent while the DMA worker coalesces a drag.
                    if (opd2515_dpu_get_backlight_pct() == pct) publish(this, pct);
                }
            }
        }
        IOLockUnlock(gLock);
        if (enterWork && gScreenCall) {
            thread_call_enter(gScreenCall);
        }
        return kIOReturnSuccess;
    }
};

Opd2515Backlight27::MetaClass Opd2515Backlight27::gMetaClass;
const OSMetaClass * const Opd2515Backlight27::metaClass = &gMetaClass;
const OSMetaClass * const Opd2515Backlight27::superClass = &IOService::gMetaClass;
Opd2515Backlight27::Opd2515Backlight27(const OSMetaClass *meta) : IOService(meta) {}
Opd2515Backlight27::~Opd2515Backlight27() {}
const OSMetaClass *Opd2515Backlight27::getMetaClass() const {
    const OSMetaClass *base = __atomic_load_n(&apple, __ATOMIC_ACQUIRE);
    return base ? base : &gMetaClass;
}
OSMetaClassConstructorInit(Opd2515Backlight27, IOService, )
OSDefineDefaultStructors(Opd2515Backlight27, IOService)

extern "C" void opd2515_backlight_publish(int pct) {
    if (!gLock) return;
    const uint64_t now = mach_absolute_time();
    IOLockLock(gLock);
    maybePromotePendingDropLocked(now);
    if (gService && !__atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) &&
        pct == opd2515_dpu_get_backlight_pct() && pct > 0 && gPendingOff != 1 && !gFadeInProgress) {
        trackSteadyPctLocked(pct, now);
        publish(gService, pct);
    }
    IOLockUnlock(gLock);
}

extern "C" void opd2515_backlight_prepare_wake_pct(void) {
    if (!gLock) return;
    IOLockLock(gLock);
    const int restore = gSteadyPct >= 5 ? gSteadyPct : 55;
    gLastPct = restore;
    gPendingDropPct = 0;
    gPendingDropAbs = 0ULL;
    IOLockUnlock(gLock);
    opd2515_dpu_set_restore_backlight_pct(restore);
}

extern "C" void opd2515_backlight_request_lock_fade(uint32_t gen) {
    if (!gLock || !gScreenCall) return;
    const uint64_t now = mach_absolute_time();
    IOLockLock(gLock);
    bool enterWork = false;
    maybePromotePendingDropLocked(now);
    if (!gFadeInProgress && gPendingOff == -1 && opd2515_buttons_lock_pending(gen) &&
        __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) == 0u) {
        scheduleScreenStateLocked(1);
        enterWork = true;
    }
    IOLockUnlock(gLock);
    if (enterWork) thread_call_enter(gScreenCall);
}

extern "C" void opd2515_backlight_set_screen_off(int off) {
    if (!gLock) return;
    const uint64_t now = mach_absolute_time();
    IOLockLock(gLock);
    // A wake arriving between the final fade check and SLPIN must run next.
    if (!(off && gFadeInProgress) && gPendingOff == (off ? 0 : 1)) {
        gPendingOff = -1;
    }
    int targetPct = 0;
    if (off) {
        maybePromotePendingDropLocked(now);
        uint64_t grace = 0;
        nanoseconds_to_absolutetime(250000000ULL, &grace);
        gManualOffUntil = now + grace;
        gWakeIgnoreDimUntil = 0ULL;
    } else {
        gManualOffUntil = 0ULL;
        const int restore = gSteadyPct >= 5 ? gSteadyPct : 55;
        gLastPct = restore;
        gPendingDropPct = 0;
        gPendingDropAbs = 0ULL;
        uint64_t ignore = 0;
        nanoseconds_to_absolutetime(kWakeIgnoreDimNs, &ignore);
        gWakeIgnoreDimUntil = now + ignore;
        targetPct = restore;
    }
    __atomic_store_n(&native_legacy_panel_off, off ? 1u : 0u, __ATOMIC_RELEASE);
    opd2515_dpu_set_backlight(targetPct);
    if (gService) publish(gService, targetPct);
    IOLockUnlock(gLock);
}

extern "C" bool opd2515_backlight27_request_wake(void) {
    if (!opd2515_backlight27_is_active() || !gScreenCall) return false;
    IOLockLock(gLock);
    const bool wake = gPendingOff == 1 || gFadeInProgress ||
                      __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0u;
    if (wake) scheduleScreenStateLocked(0);
    IOLockUnlock(gLock);
    if (wake) thread_call_enter(gScreenCall);
    return wake;
}

extern "C" uint32_t opd2515_backlight27_requests(void) {
    return __atomic_load_n(&gRequests, __ATOMIC_RELAXED);
}

extern "C" int opd2515_backlight27_is_active(void) {
    return __atomic_load_n(&gService, __ATOMIC_ACQUIRE) != nullptr ? 1 : 0;
}

extern "C" void opd2515_backlight27_probe(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("backlight", &enabled, sizeof(enabled)) || !enabled || gLock) return;
    gLock = IOLockAlloc();
    if (!gLock) return;
    if (!gScreenCall) gScreenCall = thread_call_allocate_with_options(
        screenTransitionWork, nullptr, THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
    if (!gScreenCall) return;
    const int cur = opd2515_dpu_get_backlight_pct();
    gLastPct = cur > 0 ? cur : 55;
    gSteadyPct = gLastPct > 15 ? gLastPct : 55;
    IOService *provider = IOService::getPlatform();
    const OSSymbol *name = OSSymbol::withCStringNoCopy("AppleARMBacklight");
    const OSMetaClass *base = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    if (name && !base) {
        const kern_return_t kr = OSKextLoadKextWithIdentifier("com.apple.driver.AppleARMPlatform");
        base = OSMetaClass::getMetaClassWithName(name);
        IOLog("OPD2515: AppleARMPlatform load=%#x AppleARMBacklight=%s\n", kr, base ? "found" : "MISSING");
    }
    OSSafeReleaseNULL(name);
    if (!base || !provider) {
        IOLog("OPD2515: AppleARMBacklight unavailable, retaining button control only\n");
        return;
    }
    auto *bl = new Opd2515Backlight27;
    bool attached = false, started = false;
    if (bl && bl->init() && (attached = bl->attach(provider)) &&
        (started = bl->start(provider)) && bl->configure(base)) {
        __atomic_store_n(&gService, static_cast<IOService *>(bl), __ATOMIC_RELEASE); // Boot lifetime, like the built-in panel.
        bl->registerService();
        IOLog("OPD2515: Backlight27 registered (pct=%d)\n", gLastPct);
        return;
    }
    if (started) bl->stop(provider);
    if (attached) bl->detach(provider);
    OSSafeReleaseNULL(bl);
}
