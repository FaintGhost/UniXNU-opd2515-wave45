"""Exercise the OPD2515 button service selection without a kernel or a tablet."""
from pathlib import Path
import re
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1] / 'package/NativeHidInput.cpp').read_text()
start = src.index('    void bindButtons(')
bind = src[start:src.index('    IOWorkLoop *getWorkLoop()', start)]
body = src.split('powerKeyDescriptor[]={', 1)[1].split('};', 1)[0]
desc = bytes(int(x, 16) for x in re.findall('0x[0-9a-f]+', body))
assert desc == bytes.fromhex('05 0c 09 01 a1 01 85 02 09 40 09 30 09 e9 09 ea 15 00 25 01 75 01 95 04 81 02 75 04 95 01 81 03 c0')
code = r'''
#include <cassert>
struct IOService {};
static unsigned mode, registrations, detached, destroyed;
static void *sink;
void native_buttons_set_sink(int (*)(void *, unsigned), void *) __attribute__((weak));
static bool PE_parse_boot_argn(const char *,unsigned *v,unsigned) { *v=mode?1:0; return mode!=0; }
#define OSSafeReleaseNULL(x) do {delete (x); (x)=nullptr;} while(0)
#define sm8845_usbcon_printf(...) ((void)0)
struct NativeHidInput: IOService {
    bool powerKeyOnly=false, ownsButtons=false;
    static int buttonsNotify(void *, unsigned) {return 0;}
    bool init() {return mode!=1;}
    bool attach(IOService *) {return mode!=2;}
    bool start(IOService *) {return mode!=3;}
    void detach(IOService *) {++detached;}
    ~NativeHidInput() {if(powerKeyOnly) ++destroyed;}
''' + bind + r'''
};
void native_buttons_set_sink(int (*)(void *, unsigned), void *target) { ++registrations; sink=target; }
int main() {
    for(mode=0;mode<=4;++mode) {
        NativeHidInput primary;
        IOService provider;
        registrations=detached=destroyed=0;
        primary.bindButtons(&provider);
        auto *target=static_cast<NativeHidInput *>(sink);
        assert(registrations==1 && target->ownsButtons && target->powerKeyOnly==(mode==4));
        assert((target==&primary)==(mode!=4) && detached==(mode==3));
        if (target!=&primary) delete target;
        assert(destroyed==(mode!=0));
    }
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'buttons'
    subprocess.run(['c++', '-x', 'c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-o', exe, '-'], input=code, text=True, check=True)
    subprocess.run([exe], check=True)
print('PASS Consumer report 2, single owner, combined fallback and split service cleanup')
