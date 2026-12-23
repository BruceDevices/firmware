// BLE chat beacon for bruise
// Sends short messages as BLE advertisement device names
// ("bruise-chat:<msg>") and listens for the same from other bruise
// devices. OK: compose + send. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');
var dialog = require('dialog');
var ble = require('ble');

var PREFIX = 'bruise-chat:';

function main() {
  var W = display.width(), H = display.height();
  var BLACK = display.color(0, 0, 0);
  var WHITE = display.color(255, 255, 255);
  var GREEN = display.color(0, 200, 0);
  var GRAY = display.color(140, 140, 140);

  var heard = [];

  function draw(status) {
    display.drawFillRect(0, 0, W, H, BLACK);
    display.drawRect(4, 4, W - 8, H - 8, GRAY);
    display.setTextColor(GREEN);
    display.setTextSize(1);
    display.drawString('BLE CHAT', 12, 12);
    display.setTextColor(WHITE);
    var y = 30;
    for (var i = 0; i < heard.length && y < H - 40; i++) {
      display.drawString(heard[i].substring(0, 44), 12, y);
      y += 12;
    }
    if (heard.length === 0) display.drawString('No messages yet', 12, y);
    display.setTextColor(GRAY);
    display.drawString(status || 'OK: send   Esc: exit', 12, H - 20);
  }

  function scanOnce() {
    var results = ble.scan(4);
    for (var i = 0; i < results.length; i++) {
      var name = results[i].name || '';
      if (name.indexOf(PREFIX) === 0) { // MicroQuickJS has no String.startsWith
        var msg = '<' + results[i].address + '> ' + name.substring(PREFIX.length) + ' (' + results[i].rssi + 'dBm)';
        var dup = false;
        for (var j = 0; j < heard.length; j++) if (heard[j] === msg) dup = true;
        if (!dup) {
          heard.unshift(msg);
          if (heard.length > 8) heard.pop();
        }
      }
    }
  }

  draw('Listening...');
  while (true) {
    scanOnce();
    draw('OK: send   Esc: exit');
    if (keyboard.getEscPress()) return;

    if (keyboard.getSelPress()) {
      var text = dialog.prompt('Message:', 16, 'max 16 chars');
      if (text && text.length > 0) {
        draw('Sending...');
        ble.advertise(PREFIX + text.substring(0, 16));
        var aborted = false;
        for (var w = 0; w < 20; w++) {
          delay(200);
          if (keyboard.getEscPress()) { aborted = true; break; }
        }
        ble.stopAdvertise();
        if (aborted) return;
        heard.unshift('> ' + text.substring(0, 16));
        if (heard.length > 8) heard.pop();
        draw('Sent');
      }
    }
    delay(30);
  }
}

main();
