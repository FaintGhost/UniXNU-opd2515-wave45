"""Run the board's gesture and USB reporting code on a host clock."""
from pathlib import Path
import subprocess
import tempfile

package = Path(__file__).resolve().parents[1] / 'package'


def section(file, start, end):
    text = (package / (file + '.cpp')).read_text()
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


src = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <string>
#include "Opd2515MotionHid.h"
#include "Opd2515UiShot.h"
static std::string usb;
void sm8845_usbcon_printf(const char *fmt, ...) {
    char buf[384];
    va_list args;
    va_start(args,fmt);
    vsnprintf(buf,sizeof(buf),fmt,args);
    va_end(args);
    usb += buf;
}
uint64_t nowUs=1000000, opd2515_ui_touch_abs;
uint64_t mach_absolute_time() { return nowUs; }
uint64_t probeNowUs() { return nowUs; }
void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns) { *ns=t*1000; }
unsigned enabled, native_touch_count, native_touch_hid_reports, opd2515_touch_count, gStylusActive, agx_air_trace;
unsigned opd2515_touch_max_x=1680, opd2515_touch_max_y=2520, traceSubmissions;
bool off;
bool opd2515_buttons_is_screen_off() { return off; }
bool PE_parse_boot_argn(const char *arg,unsigned *out,unsigned) {
    assert(!strcmp(arg,"ui-test")); *out=enabled; return enabled;
}
void sink(void *) {}
auto gNativeTouchSink=&sink;
int x, y;
void publishTouchFrame(unsigned count,const int *xs,const int *ys,const int *ids) {
    ++native_touch_hid_reports;
    native_touch_count=count;
    if (count) { assert(count==1 && ids[0]==1); x=*xs; y=*ys; }
}
''' + section('Opd2515InputBridge','inline int normCoord','void publishTouchFrame') + section(
    'Opd2515InputBridge','struct TestGesture','void onGoodixTouchFrame') + section(
    'Opd2515InputBridge','void opd2515_touch_hid_tick(','void opd2515_touch_hid_print_status') + section(
    'Opd2515InputBridge','void opd2515_touch_hid_inject_drag(','void opd2515_touch_hid_inject_move') + section(
    'Opd2515TouchProbe','static const char *skipSpaces','static bool parseIntArg') + section(
    'Opd2515TouchProbe','static unsigned parseTestGesture','static uint32_t gMultiStageN') + section(
    'LegacyDisplayProbe','struct SwapEvent','extern "C" unsigned native_legacy_swap_timeline') + r'''
using IOLock = int;
IOLock lock;
IOLock *IOLockAlloc(){return &lock;}
void IOLockFree(IOLock *){}
void IOLockLock(IOLock *){}
void IOLockUnlock(IOLock *){}
bool OSCompareAndSwapPtr(void *,void *value,void *volatile *p){*p=value;return true;}
void proc_selfname(char *s,size_t){strcpy(s,"backboardd");}
void IOLog(const char *,...){}
void IOLogv(const char *,va_list){}
#define __printflike(a,b)
''' + section('Opd2515AgxAccelerator','static IOLock * agx_marks_lock','/* is name one of list') + r'''
struct Screen {
    static constexpr uint32_t stride=6784;
    bool shortRead=false;
    uint64_t getLength() { return uint64_t(stride)*2520; }
    size_t readBytes(uint64_t offset, uint8_t *line, size_t length) {
        assert(offset%stride==0 && length==6720 && offset+length<=getLength());
        memset(line,0,length);
        if(offset==stride)line[4+2]=255;
        if(offset==2518*stride)memset(line+1678*4,255,3);
        return shortRead ? length-1 : length;
    }
};
int main() {
    static Opd2515UiShot shot;
    Screen screen;
    shot.sample(&screen,1680,2520,Screen::stride);
    assert(shot.ready && shot.pixels[0][0]=='T' && shot.pixels[0][1]=='A');
    assert(shot.pixels[839][559]=='/' && sizeof(shot.pixels)==470400);
    shot.sample(&screen,1680,2520,6719);
    assert(!shot.ready);
    shot.sample(&screen,1680,2520,8192);
    assert(!shot.ready);
    screen.shortRead=true;
    shot.sample(&screen,1680,2520,Screen::stride);
    assert(!shot.ready);
    using namespace opd2515_motion;
    unsigned char motion[kOrientReportBytes];
    const uint8_t flags[] = {2, 16, 4, 8};
    assert(kSensorUsage[kAccel]==0x73 && kSensorUsage[kGyro]==0x7a && kSensorUsage[kOrient]==0x8a);
    assert(kSpuUsage[kAccel]==3 && kSpuUsage[kGyro]==9 && kSpuUsage[kOrient]==0);
    for (unsigned kind = kAccel; kind < kKinds; ++kind) {
        size_t length = 0;
        const auto *bytes = opd2515_motion::descriptor(kind, &length);
        assert(bytes && length >= 8 && bytes[1] == 0x20 && bytes[3] == kSensorUsage[kind]);
        assert(bytes[7] == kReportId[kind]);
    }
    const int32_t gravity[][2] = {{0,9806},{-9806,0},{0,-9806},{9806,0}};
    const uint8_t timestamp[] = {0x75,0x40,0x95,0x01,0x81,0x02,0xc0,0xc0};
    assert(!memcmp(kOrientDescriptor + sizeof(kOrientDescriptor) - sizeof(timestamp),timestamp,sizeof(timestamp)));
    for (int rotation = 0; rotation < 4; ++rotation) {
        int32_t accel[3]={1,2,3},gyro[3]={4,5,6};
        testGravity(rotation,accel,gyro);
        assert(accel[0]==gravity[rotation][0] && accel[1]==gravity[rotation][1] && accel[2]==0);
        assert(gyro[0]==0 && gyro[1]==0 && gyro[2]==0);
        packOrient(rotation, 0x0807060504030201ULL, motion);
        assert(motion[0] == 5 && motion[1] == flags[rotation]);
        for (unsigned i = 0; i < 8; ++i) assert(motion[i + 2] == i + 1);
    }
    packOrient(-1, 0, motion);
    assert(motion[1] == 0);
    packVector(kAccel, 0, accelMilliG(9806), 0, motion);
    assert(motion[0] == 4 && motion[3] == 0x18 && motion[4] == 0xfc);
    packVector(kGyro, gyroMilliRad(40000), 0, 0, motion);
    assert(motion[0] == 6 && motion[1] == 0xff && motion[2] == 0x7f);
    int32_t args[5];
    assert(parseTestGesture(" 0 2519 20 40 200",args,5)==5 && args[4]==200);
    assert(!parseTestGesture("0 999999999999",args,2));
    assert(!parseTestGesture("0 1 extra",args,2));
    opd2515_touch_hid_inject_tap(1,2);
    assert(!gesturePending);
    enabled=1;
    opd2515_touch_hid_inject_drag(-1,0,1,0,40);
    opd2515_touch_hid_inject_drag(0,0,1680,2520,40);
    opd2515_touch_hid_inject_drag(0,0,1,2,0);
    assert(!gesturePending);
    opd2515_touch_hid_inject_drag(0,2519,1679,0,240);
    opd2515_touch_hid_inject_tap(10,20);
    opd2515_touch_hid_tick(true);
    assert(x==0 && y==32767);
    nowUs+=120000; opd2515_touch_hid_tick(true);
    assert(x>16300 && x<16400 && y>16300 && y<16400);
    nowUs+=120000; opd2515_touch_hid_tick(true);
    assert(x==32767 && y==0);
    nowUs+=8000; opd2515_touch_hid_tick(true);
    assert(!gesturePending && !native_touch_count && native_touch_hid_reports==4);
    opd2515_touch_hid_inject_tap(1,2); opd2515_touch_hid_tick(true);
    opd2515_touch_hid_tick(false);
    assert(!native_touch_count && !gesturePending);
    opd2515_touch_hid_inject_tap(1,2); opd2515_touch_hid_tick(true);
    finishGesture("interrupted");
    assert(!native_touch_count && usb.find("interrupted")!=std::string::npos);
    usb.clear();
    agx_mark(0x5080);
    opd2515_ui_touch_abs=nowUs;
    native_legacy_swap_stage(0);
    assert(usb.empty());
    traceSubmissions=1;
    recordSwapStage(0, &x);
    recordSwapStage(0, &y);
    opd2515_trace_latch(&y,1259000,4100,6700000,false);
    opd2515_trace_latch(&x,1300000,0,51000000,true);
    assert(usb.find("L3 checked_us=1259000 fence_us=4100 latch_us=6700 pending=0")!=std::string::npos);
    assert(usb.find("L2 checked_us=1300000 fence_us=0 latch_us=51000 pending=1")!=std::string::npos);
    agx_air_trace=2;
    agx_mark(0x5080);
    agx_mark(0x7ffe);
    for(char c:std::string("T01 128000 126000 1000 60 4131 1")) agx_mark(0x7000+c);
    agx_mark(0x7fff);
    assert(usb.find("W2 t=1.248000s touch_us=1248000")!=std::string::npos);
    assert(usb.find("[1.248000]: agx: backboardd mark 0x5080")!=std::string::npos);
    assert(usb.find("report): T01 128000")!=std::string::npos);
    nowUs+=2000001;
    usb.clear();
    opd2515_trace_latch(&x,nowUs,0,0,false);
    recordSwapStage(0, &y);
    opd2515_trace_latch(&y,nowUs,0,0,false);
    assert(usb.empty());
    puts("PASS screen sampling, motion reports, opt-in, bounds, replay, interrupt, lift, AIR and swap timebase");
}
'''
with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / 'ui'
    subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I', package, '-x', 'c++', '-', '-o', exe], input=src, text=True, check=True)
    subprocess.run([exe], check=True)
