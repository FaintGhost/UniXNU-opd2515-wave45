"""Check byte-exact ADSP/WPSS/Iris segment writes and the generated arm64 device stores."""
import re
import subprocess
import tempfile
from pathlib import Path

package = Path(__file__).resolve().parents[1] / 'package'
video = (package / 'Opd2515VideoProbe.cpp').read_text()
assert 'storeFwBytes(carve.va + rel + done, loadChunk, chunk)' in video
assert 'storeFwBytes(carve.va + rel + s.file_size, nullptr,' in video
source = (package / 'Opd2515Rproc.cpp').read_text()
helper = f'#include "{package / "Opd2515FwStore.h"}"\n'
assert 'storeFwBytes(to + s.file_size, nullptr,' in source
assert 'storeFwBytes(to + done, bounce, n)' in source
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'check'
    test = '#include <cstdint>\n#include <cstddef>\n#include <cassert>\n#include <cstring>\n' + helper + r'''
int main() {
    alignas(8) uint8_t actual[4096], expect[4096], input[4096];
    for (size_t i=0; i<sizeof(input); ++i) input[i]=i*31+3;
    for (int off=0; off<8; ++off) for (int src=0; src<=8; ++src) {
        for (size_t n=0; n<=0xd80; n=n<64?n+1:n+64) {
            memset(actual, 0x5a, sizeof(actual));
            memset(expect, 0x5a, sizeof(expect));
            if (src==8) memset(expect+off,0,n); else memcpy(expect+off,input+src,n);
            storeFwBytes(actual+off,src==8?nullptr:input+src,n);
            assert(memcmp(actual,expect,sizeof(actual))==0);
        }
    }
}
'''
    subprocess.run(['g++','-x','c++','-std=c++17','-O2','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-no-pie','-','-o',exe], input=test,text=True,check=True)
    subprocess.run([exe],check=True)
    code = helper + 'void copy(volatile uint8_t *p, const uint8_t *s, size_t n) { storeFwBytes(p, s, n); }'
    asm = subprocess.check_output(['clang++-18','-target','arm64e-apple-ios27.0','-ffreestanding','-O2','-x','c++','-S','-o','-','-'],input=code,text=True)
    assert not re.search(r'\bdc\s+zva|\bbl\s+|\b_(bzero|memset|memcpy)',asm)
    assert re.search(r'\bstrb\s+',asm) and re.search(r'\bstr\s+x',asm)
    print('PASS aligned stores, unaligned tails, copy, zero, guards and arm64e lowering')
