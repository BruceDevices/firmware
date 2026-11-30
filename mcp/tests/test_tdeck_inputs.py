"""Host regression checks for the T-Deck board configuration (not hardware QA)."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / 'boards/lilygo-t-deck'

class TDeckInputs(unittest.TestCase):
    def test_physical_keyboard_enabled(self):
        ini = (BOARD / 'lilygo-t-deck.ini').read_text()
        flags = ini.split('[env:lilygo-t-deck]')[0]
        self.assertRegex(flags, r'(?m)^\s*-DHAS_KEYBOARD(?:=1)?\s*(?:;.*)?$')

    def test_usb_console_enabled(self):
        ini = (BOARD / 'lilygo-t-deck.ini').read_text()
        flags = ini.split('[env:lilygo-t-deck]')[0]
        self.assertRegex(flags, r'(?m)^\s*-DARDUINO_USB_CDC_ON_BOOT=1\s*(?:;.*)?$')
        self.assertRegex(flags, r'(?m)^\s*-DARDUINO_USB_MODE=1\s*(?:;.*)?$')

    def test_landscape_touch_x_not_mirrored_y_unchanged(self):
        source = (BOARD / 'interface.cpp').read_text()
        fn = source[source.index('static DeviceTouch touchCfg()'):]
        fn = fn[:fn.index('\n}\n') + 3]
        # Compile the actual board configuration function with host type stubs.
        # The expected mapping is based on the user's left/right inversion report.
        stub = '''
struct DeviceTouch { int pin_sda, pin_scl, pin_irq; void *i2c_bus;
 bool SwapXY[4], MirrorX[4], MirrorY[4]; };
int Wire1;
#define KB_I2C_SDA 18
#define KB_I2C_SCL 8
#define BOARD_TOUCH_INT 16
'''
        main = '''
#include <cassert>
int main() { auto c = touchCfg();
 assert(c.SwapXY[1]); assert(!c.MirrorX[1]); assert(c.MirrorY[1]);
 assert(c.SwapXY[3]); assert(c.MirrorX[3]); assert(!c.MirrorY[3]);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            (p / 'check.cpp').write_text(stub + fn + main)
            subprocess.run(['g++', '-std=c++17', str(p/'check.cpp'), '-o', str(p/'check')], check=True)
            result = subprocess.run([str(p/'check')], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

if __name__ == '__main__': unittest.main()
