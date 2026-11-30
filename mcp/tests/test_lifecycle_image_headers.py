"""Compile and exercise the exact production imageHeader C++ function on host.
The File/TFT doubles test parser logic, not ESP32 filesystem/display hardware.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[2]/"src/core"
class ImageHeaders(unittest.TestCase):
    def test_production_parser(self):
        source=(ROOT/'mcp_app_lifecycle.cpp').read_text()
        fn=source.split('bool imageHeader(File &f) {',1)[1].split('\nbool validateTheme',1)[0]
        cpp=r'''
#include <cstdint>
#include <cstring>
#include <vector>
#include <cassert>
#include <cstdio>
struct TFT { int width(){return 320;} int height(){return 240;} } tft;
struct File { std::vector<uint8_t> bytes; size_t read(uint8_t *p,size_t n) { n=bytes.size()<n?bytes.size():n; memcpy(p,bytes.data(),n); return n; } };
bool imageHeader(File &f) {'''+fn+r'''
File gif(unsigned w,unsigned h) { File f; f.bytes.resize(64); memcpy(f.bytes.data(),"GIF89a",6); f.bytes[6]=w&255; f.bytes[7]=w>>8; f.bytes[8]=h&255; f.bytes[9]=h>>8; return f; }
File png(unsigned w,unsigned h) { File f; f.bytes.resize(64); uint8_t sig[]={137,80,78,71,13,10,26,10}; memcpy(f.bytes.data(),sig,8); f.bytes[11]=13; memcpy(f.bytes.data()+12,"IHDR",4); for(int n=0;n<4;++n) { f.bytes[19-n]=(w>>(8*n))&255; f.bytes[23-n]=(h>>(8*n))&255; } return f; }
int main() {
 File a=gif(320,240); assert(imageHeader(a)); // includes physical touch-footer region
 File b=gif(321,240); assert(!imageHeader(b));
 File c=gif(320,241); assert(!imageHeader(c));
 File d=gif(0,240); assert(!imageHeader(d));
 File e=png(320,240); assert(imageHeader(e));
 File f=png(320,241); assert(!imageHeader(f));
 File g=png(320,240); g.bytes[12]='X'; assert(!imageHeader(g));
 File h=gif(20,20); h.bytes.resize(12); assert(!imageHeader(h));
 File i=gif(20,20); i.bytes[0]=0; assert(!imageHeader(i));
 puts("9 production image-header cases passed");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp); (p/'test.cpp').write_text(cpp)
            subprocess.run(['g++','-std=c++17','-Wall','-Wextra','-Werror',str(p/'test.cpp'),'-o',str(p/'test')],check=True)
            result=subprocess.run([str(p/'test')],check=True,capture_output=True,text=True)
            self.assertIn('9 production image-header cases passed',result.stdout)
if __name__=='__main__': unittest.main()
