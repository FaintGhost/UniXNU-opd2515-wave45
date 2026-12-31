"""Replay real backlight work and power edges against a deterministic mock panel."""
from pathlib import Path
import subprocess
import tempfile

package = Path(__file__).resolve().parents[1] / 'package'
bl = (package / 'Opd2515Backlight27.cpp').read_text()
bridge = (package / 'Opd2515InputBridge.cpp').read_text()


def section(src, start, end):
    a = src.index(start)
    return src[a:src.index(end, a)]


src = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "Opd2515TouchProto.h"
using thread_call_param_t = void *;
volatile uint32_t native_legacy_panel_off;
uint64_t nowMs=1, opd2515_ui_hid_abs, opd2515_ui_blank_abs;
uint64_t gLockFallbackEpoch, gScreenEpoch, gLockFallbackPressAbs, deadlineMs;
uint32_t gLockFallbackGen, gLockFallbackCall=2, gAsyncWakeCall=3;
void *pendingTimer;
constexpr uint32_t NSEC_PER_MSEC=1000000;
void clock_interval_to_deadline(uint32_t ms,uint32_t,uint64_t *out) { *out=nowMs+ms; }
void thread_call_cancel(uint32_t) { pendingTimer=nullptr; }
void thread_call_enter1_delayed(uint32_t,void *param1,uint64_t deadline) { pendingTimer=param1; deadlineMs=deadline; }
int gLastPct=39, gPendingOff=-1, level=390, gLock=1, gScreenCall=1;
int inject, action, step, slept, woke, edges;
bool locked, queued;
void IOLockLock(int) { assert(!locked); locked=true; }
void IOLockUnlock(int) { assert(locked); locked=false; }
void thread_call_enter(int) { queued=true; }
void nanoseconds_to_absolutetime(uint64_t ns,uint64_t *out) { *out=ns/1000000; }
void absolutetime_to_nanoseconds(uint64_t t,uint64_t *out) { *out=t*1000000; }
uint64_t mach_absolute_time() { return nowMs; }
namespace opd2515_bl { uint32_t dbv(int pct) { return pct*10; } }
void opd2515_dpu_set_backlight_raw_dbv(uint32_t v) { level=int(v); }
void opd2515_dpu_set_backlight(int v) { level=v*10; }
int opd2515_dpu_get_backlight_pct() { return level/10; }
int opd2515_buttons_is_screen_off() { return native_legacy_panel_off; }
int opd2515_backlight27_is_active() { return 1; }
void IOSleep(int);
void opd2515_buttons_set_screen_off(int,const char *);
void applyScreenOffState(bool off,const char *reason) { opd2515_buttons_set_screen_off(off,reason); }
void *gNativeButtonsCtx;
uint32_t reports[16];
int failures, attempts;
int report(void *,uint32_t mask) {
    ++attempts;
    if(failures) { --failures; return -1; }
    assert(edges<16); reports[edges++]=mask; return 0;
}
auto gNativeButtonsSink=&report;
#define sm8845_usbcon_printf(...) ((void)0)
#define publish(...) ((void)0)
#define gService true
#define kIOReturnSuccess 0
''' + section(bridge, 'struct ButtonKey {', 'void spmiButtonPollThread(') + section(bl, 'int gSteadyPct =', 'constexpr uint32_t kCurve') + r'''
int brightness(int pct) {
    const uint64_t now=nowMs;
    IOLockLock(gLock);
''' + section(bl, '        bool enterWork = false;', '\n    }\n};') + r'''
}
''' + section(bridge, 'bool opd2515_buttons_lock_pending(uint32_t gen) {', 'int opd2515_buttons_is_screen_off(void) {') + section(bl, 'extern "C" void opd2515_backlight_request_lock_fade(', 'extern "C" uint32_t opd2515_backlight27_requests') + section(bridge,'void lockFallbackWork(thread_call_param_t, thread_call_param_t param1) {','void audioSleepDelayWork(') + r'''
void key(uint32_t mask, uint64_t age=0) {
    ButtonKey power;
    power.since = nowMs - age;
    static uint32_t prevMask,prevSentMask,pwrLogCount,sendTargetMask,sendRetryCnt,sendErrLogCnt;
    static uint64_t sendBackoffUntil;
    constexpr uint64_t sendBackoffTicks=250;
    static uint64_t pressedAt,minPowerHoldUntil;
    constexpr uint64_t minPowerHoldTicks=45;
    static bool longPress, suppressReleaseToggle, hadChord;
''' + section(bridge, '        const uint64_t now = mach_absolute_time();\n        if ((mask & 2u)', '        const bool anyHeld') + r'''
}
void press() { uint64_t start=nowMs; key(2); assert(nowMs==start); nowMs+=90; key(0); }
void IOSleep(int ms) {
    nowMs+=ms;
    if (++step==inject) {
        if (action==1) brightness(63);
        if (action==2) press();
    }
}
void opd2515_buttons_set_screen_off(int off,const char *) {
    if (off==opd2515_buttons_is_screen_off()) return;
    if (off && action==3) press();  // After the last fade check, before the panel goes off.
    if (off) ++slept;
    else {++woke; nowMs+=230;}
    ++gScreenEpoch;
    opd2515_backlight_set_screen_off(off);
}
void drain() { while(queued) {queued=false; screenTransitionWork(nullptr,nullptr);} }
int main() {
    opd2515_touch::TapWake tap;
    assert(!tap.confirm(-258,47,48,-1,120,3000));
    assert(!tap.confirm(0,47,48,-1,120,3020));
    assert(!tap.confirm(258,47,48,-1,120,3040));
    assert(!tap.confirm(258,47,48,-1,120,3060));
    assert(!tap.confirm(-258,47,48,-1,120,3080));
    assert(!tap.confirm(-258,48,48,-1,120,3100)); // row wrap
    assert(!tap.confirm(-258,48,48,-1,120,3200)); // stale
    assert(tap.confirm(-120,97,48,-1,120,3220));
    assert(!tap.confirm(-6000,48,48,-1,120,3240));
    assert(!tap.confirm(255,48,32,1,120,65000));
    assert(tap.confirm(203,80,32,1,120,65042));
    puts("PASS signed tap confirmation, isolated peak, row wrap, timeout and both poll rates");
    ButtonKey volume;
    for (int ms=0;ms<32;ms+=8) assert(!volume.sample(true,true,ms,32));
    assert(!volume.sample(true,false,32,32));
    assert(!volume.sample(true,true,48,32));
    assert(!volume.sample(false,true,80,32));
    assert(!volume.sample(true,true,88,32));
    assert(volume.sample(true,true,120,32));
    assert(volume.sample(false,false,128,32));
    assert(!volume.sample(true,false,136,32));
    ButtonKey power;
    auto samplePower = [&](bool valid, bool down) {
        bool held = power.sample(valid, down, nowMs, opd2515_buttons_is_screen_off() ? 0 : 16);
        key(held ? 2u : 0u, nowMs - power.since);
    };
    samplePower(true,true); nowMs+=9; samplePower(true,false);
    nowMs+=50; samplePower(true,false);
    assert(edges==0 && !pendingTimer);
    samplePower(true,true); nowMs+=9; samplePower(false,true);
    nowMs+=8; samplePower(true,true); nowMs+=8; samplePower(true,true);
    assert(edges==0);
    nowMs+=8; samplePower(true,true); assert(edges==1 && reports[0]==2);
    nowMs+=584; samplePower(true,false);
    assert(edges==2 && reports[1]==0 && !pendingTimer); // physical hold was 600 ms
    edges=0;
    gSteadyPct=39;
    brightness(0); drain();
    assert(slept==1 && level==0);
    samplePower(true,true); assert(edges==1 && reports[0]==2);
    nowMs+=71; samplePower(true,false);
    drain();
    assert(woke==1 && level==390 && edges==2);
    assert(!pendingTimer && reports[0]==2 && reports[1]==0);
    for (action=1;action<=2;action++) for(inject=1;inject<=20;inject++) {
        gSteadyPct=39;
        step=edges=slept=woke=0;
        brightness(39); brightness(0); drain();
        if (slept || level!=(action==1?630:390)) {
            printf("lost wake: action=%d step=%d slept=%d level=%d\n",action,inject,slept,level);
            return 1;
        }
        assert(edges==(action==2?2:0));
    }
    edges=slept=0;
    brightness(0); press(); drain();
    assert(!slept && edges==2 && level==390);
    action=3; edges=slept=woke=0;
    brightness(0); drain();
    assert(slept==1 && woke==1 && edges==2 && level==390);
    action=0; edges=slept=woke=0;
    press(); drain();
    assert(!slept && !woke && edges==2 && level==390);
    assert(pendingTimer && deadlineMs==nowMs+650);
    void *old=pendingTimer;
    nowMs=deadlineMs;
    lockFallbackWork(nullptr,old); drain();
    assert(!slept); // No compositor blank, keep the desktop lit.
    edges=0; key(2); nowMs+=8; key(0); assert(edges==1);
    nowMs+=37; key(0); assert(edges==2 && reports[1]==0);
    opd2515_ui_blank_abs=nowMs;
    nowMs=deadlineMs;
    lockFallbackWork(nullptr,old); drain(); assert(!slept);
    lockFallbackWork(nullptr,pendingTimer); drain(); assert(slept==1);
    press(); drain(); assert(woke==1 && !pendingTimer);
    key(6); nowMs+=80; key(0); assert(!pendingTimer);
    key(2); nowMs+=650; key(0); assert(!pendingTimer);
    edges=0; key(2); nowMs+=8; key(0); nowMs+=8; key(2); nowMs+=60; key(0);
    assert(edges==4 && reports[0]==2 && reports[1]==0 && reports[2]==2 && reports[3]==0);
    edges=0; key(2); nowMs+=90; failures=5; attempts=0;
    for(int i=0;i<5;i++) { key(0); nowMs+=8; }
    key(0); assert(attempts==5 && edges==1);
    nowMs+=250; key(0); key(0);
    assert(attempts==6 && edges==2 && reports[1]==0);
    puts("PASS 9ms false lock rejection, immediate dark wake, volume confirmation and failed reads, asynchronous wake, 40 fade interruptions, 45ms hold, double tap, chord, long press, release retry and blank-only fallback");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'wake'
    subprocess.run(['c++', '-x', 'c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-I', package, '-o', exe, '-'], input=src, text=True, check=True)
    subprocess.run([exe], check=True)
