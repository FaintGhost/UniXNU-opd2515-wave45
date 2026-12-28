"""Check each partial stereo period against the production drain loop, including ring wrap."""
from pathlib import Path
import subprocess
import tempfile

package = Path(__file__).resolve().parents[1] / 'package'
audio = (package / 'Opd2515Audio27.cpp').read_text()
begin = audio.index('                const uint32_t avail =')
end = audio.index('\n            } else {', begin)
src = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include "ShengAudioAbi.h"
constexpr uint32_t kPeriodFrames=SHENG_AUDIO_PERIOD_FRAMES, kRingFrames=SHENG_AUDIO_RING_FRAMES;
static_assert(SHENG_AUDIO_OUT_CHANNELS==2);
int16_t gPeriodBuf[kPeriodFrames*2], gOutRing[kRingFrames*2];
int main() {
    const uint64_t consumed=kRingFrames-1;
    for (uint32_t n=1; n<kPeriodFrames; ++n) {
        const uint64_t written=consumed+n;
        memset(gPeriodBuf, -1, sizeof(gPeriodBuf));
        for(uint32_t i=0; i<kPeriodFrames*2; ++i) gOutRing[(consumed*2+i)%(2*kRingFrames)]=i+1;
''' + audio[begin:end] + r'''
        for(uint32_t i=0; i<kPeriodFrames*2; ++i) {
            assert(gPeriodBuf[i]==int(i<2*n ? i+1 : 0));
            assert(gOutRing[(consumed*2+i)%(2*kRingFrames)]==int(i<2*n ? 0 : i+1));
        }
    }
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'tail'
    subprocess.run(['c++', '-I', package, '-x', 'c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-o', exe, '-'], input=src, text=True, check=True)
    subprocess.run([exe], check=True)
print('PASS all partial audio periods, silence padding and wrapped stereo ring')
