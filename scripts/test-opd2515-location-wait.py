"""Exercise the actual opt-in locationd sampler and thread_switch branch on the host."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
patch = (root/'patches/xnu-12377/opd2515-location-backoff.patch').read_text()
audit = (root/'scripts/build-opd2515-legacy-display-27.py').read_text()
kernel_symbols = audit.split('kernel_provided = {',1)[1].split('}',1)[0]
for name in ('opd2515_loc_wait_tid','opd2515_loc_wait_until','opd2515_loc_wait_count'):
    assert repr(name) in kernel_symbols
    assert f'+uint64_t {name};' in patch or f'+uint32_t {name};' in patch
body = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith('+') and not line.startswith('+++'))
branch = body.index('\tif (option')
probe = (root/'package/BootUiTraceProbe.c').read_text()
helper = probe[probe.index('static void update_location_wait('):probe.index('void boot_ui_trace_begin(')]
code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
enum { BT_CPU=2, MACH_PORT_NULL=0, SWITCH_OPTION_OSLOCK_DEPRESS=4, SWITCH_OPTION_OSLOCK_WAIT=5, NSEC_PER_MSEC=1000000 };
struct bt_hotrow { uint64_t tid, frames[1], trap, args[2]; unsigned cpu; };
static struct bt_hotrow trap_draft[4][1], cpu_draft[4][BT_CPU];
static char draft_names[4][32];
static uint64_t now;
static uint64_t mach_absolute_time(void) { return now; }
static void clock_interval_to_deadline(unsigned delay, unsigned scale, uint64_t *end) {
    *end=now+(uint64_t)delay*scale;
}
#define thread_tid(t) (t)
#define os_atomic_load(p, order) (*(p))
#define os_atomic_inc(p, order) (++*(p))
''' + body[:branch] + helper + r'''
static bool wait_requested(uint64_t self, unsigned thread_name, int option) {
    unsigned option_time=777;
''' + body[branch:] + r'''
    return option==SWITCH_OPTION_OSLOCK_WAIT && option_time==1;
}
int main(void) {
    struct bt_hotrow *t=&trap_draft[3][0];
    struct bt_hotrow *cpu=&cpu_draft[3][1];
    t->tid=cpu->tid=42;
    t->trap=(uint64_t)-61;
    t->args[1]=4;
    t->frames[0]=100;
    cpu->cpu=982;
    strcpy(draft_names[3],"Weather");
    update_location_wait();
    update_location_wait();
    assert(!wait_requested(42,0,4));
    strcpy(draft_names[3],"locationd");
    update_location_wait();
    assert(!wait_requested(42,0,4));
    t->frames[0]++;
    update_location_wait();
    assert(!wait_requested(42,0,4));
    update_location_wait();
    assert(!wait_requested(41,0,4) && !wait_requested(42,7,4) && !wait_requested(42,0,3));
    assert(wait_requested(42,0,4) && opd2515_loc_wait_count==1);
    cpu->cpu=0;
    now=2000000000;
    update_location_wait();
    assert(wait_requested(42,0,4));
    now=5000000000;
    assert(!wait_requested(42,0,4));
    update_location_wait();
    assert(!wait_requested(42,0,4));
    t->args[0]=7;
    update_location_wait();
    assert(opd2515_loc_wait_tid==0);
    t->args[0]=0;
    cpu->cpu=899;
    update_location_wait();
    update_location_wait();
    assert(!wait_requested(42,0,4));
    cpu->cpu=950;
    update_location_wait();
    t->tid=cpu->tid=43;
    update_location_wait();
    assert(!wait_requested(43,0,4));
    update_location_wait();
    assert(wait_requested(43,0,4));
    t->trap=(uint64_t)-47;
    update_location_wait();
    assert(!wait_requested(43,0,4));
}
'''
with tempfile.TemporaryDirectory() as folder:
    exe = Path(folder)/'loc-wait'
    subprocess.run(['cc','-std=c11','-Wall','-Werror','-x','c','-','-o',exe],input=code,text=True,check=True)
    subprocess.run([exe],check=True)
print('PASS locationd backoff eligibility, caller, owner, expiry, recovery and thread changes')
