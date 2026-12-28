"""Check scoped Core Image settings and the error reported after an AP disconnect."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
patch = (root / 'patches/xnu-12377/opd2515-ca-async.patch').read_text()
added = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith('+') and not line.startswith('+++'))
wifi = (root / 'package/Opd2515Wifi.cpp').read_text()
result = next(line for line in wifi.splitlines() if 'const int32_t res = (reason ==' in line)
src = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#define EXECUTABLE_KEY "executable_path="
#define CAST_USER_ADDR_T(x) (x)
#define UIO_SYSSPACE 1
#define TRUE true
static const char *setting_seen;
static unsigned ca, prefs;
static void PE_parse_boot_argn(const char *name, unsigned *v, size_t len) {
    assert(len==sizeof(*v));
    *v = !strcmp(name,"prefs-ci") ? prefs : ca;
}
struct image { const char *ip_strings; unsigned ip_argspace, ip_envc; };
static int exec_add_user_string(struct image *img, const char *s, int sys, bool env) {
    assert(img && sys && env && !setting_seen); setting_seen=s; return 0;
}
static int inject(struct image *imgp) {
    int error=0;
    const unsigned new_ptr_size=8;
''' + added + r'''
bad:
    return error;
}
static int classify(unsigned reason) {
    enum { OPD_WIFI_RES_FAIL, OPD_WIFI_RES_BAD_KEY };
''' + result + r'''
    return res;
}
int main(void) {
    const char *paths[]={EXECUTABLE_KEY "/Applications/Preferences.app/Preferences",
                         EXECUTABLE_KEY "/usr/libexec/backboardd", EXECUTABLE_KEY "/SpringBoard",
                         EXECUTABLE_KEY "/OtherPreferences"};
    for(ca=0;ca<=1;ca++) for(prefs=0;prefs<=1;prefs++) for(unsigned i=0;i<4;i++) {
        struct image img={paths[i],8,0}; setting_seen=NULL;
        assert(inject(&img)==0);
        if(i==0 && prefs) assert(setting_seen && !strcmp(setting_seen,"CI_ENABLE_METAL_GPU=0"));
        else if(i==1 && ca) assert(setting_seen && !strcmp(setting_seen,"CA_DISABLE_ASYNCHRONOUS=1"));
        else assert(!setting_seen);
        assert(img.ip_envc==(setting_seen!=NULL) && img.ip_argspace==(setting_seen?0:8));
    }
    prefs=1; setting_seen=NULL;
    struct image full={paths[0],0,0};
    assert(inject(&full)==E2BIG && full.ip_envc==0);
    assert(!classify(2) && !classify(3) && classify(14) && classify(15));
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'settings'
    subprocess.run(['cc', '-x', 'c', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-o', exe, '-'], input=src, text=True, check=True)
    subprocess.run([exe], check=True)
print('PASS independent Preferences/backboardd settings, environment space and disconnect reasons')
