// SPI probe for bruise
// Begins SPI on the shared HSPI pins (11/10/9) with CS on expansion pin 44
// and sends a JEDEC-style ID command. With nothing wired to CS/MISO this
// reads back 00000000 - that still proves the spi API path works.
// Esc: exit.
var display = require('display');
var keyboard = require('keyboard');
var spi = require('spi');

function hex(v) {
  var s = v.toString(16);
  return s.length < 2 ? '0' + s : s;
}

function main() {
  var W = display.width(), H = display.height();
  var WHITE = display.color(255, 255, 255);
  var BLACK = display.color(0, 0, 0);
  var GREEN = display.color(0, 200, 0);
  var RED = display.color(255, 80, 80);

  display.drawFillRect(0, 0, W, H, BLACK);
  display.setTextColor(WHITE);
  display.setTextSize(1);
  display.drawString('SPI probe (HSPI + CS44)', 10, 10);

  var ok = spi.begin(11, 10, 9, 44, 1000000, 0);
  display.setTextColor(ok ? GREEN : RED);
  display.drawString('begin: ' + ok, 10, 26);

  if (ok) {
    var rx = spi.transfer(new Uint8Array([0x9f, 0, 0, 0]));
    var s = 'JEDEC rx:';
    for (var i = 0; i < rx.length; i++) s += ' ' + hex(rx[i]);
    display.setTextColor(WHITE);
    display.drawString(s, 10, 42);
    display.drawString('all-zero = nothing wired (expected)', 10, 58);
  }

  spi.end();
  display.setTextColor(WHITE);
  display.drawString('Esc: exit', 10, H - 16);
  while (!keyboard.getEscPress()) delay(50);
}

main();
