"""Check the board's Mach timer and deadline conversion on a host."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
patch = (root / 'patches/xnu-12377/opd2515-media-timebase.patch').read_text()
source = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith(('+', ' ')))


def section(start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


code = r'''
#include <cassert>
#include <cstdint>
#include <initializer_list>
#include "Opd2515PowerProto.h"
struct cpu_data_t { uint32_t cpu_decrementer; void (*cpu_set_decrementer_func)(uint32_t); } cpu{};
cpu_data_t *getCpuDatap() { return &cpu; }
uint64_t programmed;
#define ml_get_interrupts_enabled() false
#define FALSE false
#define __builtin_arm_wsr64(reg, value) (programmed = (value))
''' + section('uint32_t ml_timebase_scale_num = 1', 'static inline uint64_t\nspeculative_timebase') + r'''
int main() {
    assert(timebase_from_counter(19200000) == 19200000);
    ml_set_decrementer(960000);
    assert(programmed == 960000);
    ml_timebase_scale_num = 5;
    ml_timebase_scale_den = 4;
    assert(timebase_from_counter(19200000) == 24000000);
    assert(timebase_from_counter(960000) == 1200000);
    for (uint64_t counter : {0ULL, 1ULL, 3ULL, 19200000ULL, 86400ULL * 19200000ULL}) {
        assert(timebase_from_counter(counter) == counter * 5 / 4);
    }
    for (uint32_t ticks : {0u, 1u, 2u, 5u, 1200000u, 0x7fffffffu, UINT32_MAX}) {
        ml_set_decrementer(ticks);
        assert(cpu.cpu_decrementer == ticks);
        assert(programmed == (ticks == UINT32_MAX ? 0x7fffffffu : (4ULL * ticks + 4) / 5));
    }
    using namespace opd2515_power;
    assert(!powerModeBusyToPrime(kPowerSaver));
    ScmiPerfLevel levels[] = {{0,384000},{1,1152000},{2,1497600},{3,1862400},{4,2476800}};
    assert(screenOffCeiling(levels,5,4,true,1,60000,true)==1);
    assert(screenOffCeiling(levels,5,4,true,0,60000,true)==1);
    assert(screenOffCeiling(levels,5,0,true,1,60000,true)==0);
    assert(screenOffCeiling(levels,5,4,false,1,60000,true)==4);
    assert(screenOffCeiling(levels,5,4,true,1,60000,false)==4);
    assert(kSaverCapKhz[0] < kStockHoldKhz[0] && kSaverCapKhz[1] < kStockHoldKhz[1]);
}
'''
with tempfile.TemporaryDirectory() as folder:
    exe = Path(folder) / 'timer'
    subprocess.run(['c++', '-std=c++20', '-I', root / 'package', '-x', 'c++', '-', '-o', exe],
                   input=code, text=True, check=True)
    subprocess.run([exe], check=True)
print('PASS native and 5/4 timebases, 50 ms budget, timer rounding, saturation and saver limits')
