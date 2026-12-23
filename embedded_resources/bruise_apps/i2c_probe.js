// I2C probe for bruise
// Scans the system I2C bus (Grove pins 8/18) and reads the BQ27220 fuel
// gauge voltage register. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');
var i2c = require('i2c');

function main() {
  var W = display.width(), H = display.height();
  var WHITE = display.color(255, 255, 255);
  var BLACK = display.color(0, 0, 0);
  var GREEN = display.color(0, 200, 0);
  var RED = display.color(255, 80, 80);

  display.drawFillRect(0, 0, W, H, BLACK);
  display.setTextColor(WHITE);
  display.setTextSize(1);
  display.drawString('I2C probe (sys bus 8/18)', 10, 10);

  var ok = i2c.begin(8, 18, 100000);
  display.setTextColor(ok ? GREEN : RED);
  display.drawString('begin: ' + ok, 10, 26);

  display.setTextColor(WHITE);
  var found = i2c.scan();
  var s = 'scan:';
  for (var i = 0; i < found.length; i++) {
    if (found[i] !== undefined) s += ' 0x' + found[i].toString(16);
  }
  display.drawString(s, 10, 42);

  // BQ27220 commanded voltage: write register 0x08, read 2 little-endian bytes (mV)
  var v = i2c.writeRead(0x55, new Uint8Array([0x08]), 2);
  if (v && v.length >= 2) {
    display.setTextColor(GREEN);
    display.drawString('BQ27220 mV: ' + (v[0] | (v[1] << 8)), 10, 58);
  } else {
    display.setTextColor(RED);
    display.drawString('BQ27220: no reply', 10, 58);
  }

  display.setTextColor(WHITE);
  display.drawString('Esc: exit', 10, H - 16);
  while (!keyboard.getEscPress()) delay(50);
}

main();
