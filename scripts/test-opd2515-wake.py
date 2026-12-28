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
using thread_call_param_t = void *;
volatile uint32_t native_legacy_panel_off;
uint64_t nowMs, gManualOffUntil, opd2515_ui_hid_abs;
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
void report(void *,uint32_t mask) { assert(mask==(edges==0?2u:0u)); ++edges; }
auto gNativeButtonsSink=&report;
#define sm8845_usbcon_printf(...) ((void)0)
#define publish(...) ((void)0)
#define gService true
''' + section(bl, 'bool gFadingOff =', 'constexpr uint32_t kCurve') + r'''
void brightness(int pct) {
    IOLockLock(gLock);
''' + section(bl, '        bool enterWork = false;', '        return kIOReturnSuccess;') + r'''
}
''' + section(bl, 'extern "C" void opd2515_backlight_set_screen_off(', 'extern "C" uint32_t opd2515_backlight27_requests') + r'''
void key(uint32_t mask) {
    static uint32_t prevMask;
    static uint64_t pressedAt;
    static bool longPress, suppressReleaseToggle;
''' + section(bridge, '        const uint64_t now = mach_absolute_time();\n        if ((mask & 2u)', '        if (mask == 0u) __atomic_store_n') + r'''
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
    opd2515_backlight_set_screen_off(off);
}
void drain() { while(queued) {queued=false; screenTransitionWork(nullptr,nullptr);} }
int main() {
    brightness(0); drain();
    assert(slept==1 && level==0);
    press();
    drain();
    assert(woke==1 && level==390 && edges==2);
    for (action=1;action<=2;action++) for(inject=1;inject<=24;inject++) {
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
    puts("PASS asleep, awake, queued off, commit race and 48 fade interruptions");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'wake'
    subprocess.run(['c++', '-x', 'c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-o', exe, '-'], input=src, text=True, check=True)
    subprocess.run([exe], check=True)
