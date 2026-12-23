// Decoder Studio for bruise
// Rotate: frequency preset. OK: capture. After a capture: OK replay,
// Next save .sub file, Prev new capture. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');
var subghz = require('subghz');
var storage = require('storage');

var FREQS = [315.0, 390.0, 433.92, 868.3, 915.0];

function main() {
  var W = display.width(), H = display.height();
  var BLACK = display.color(0, 0, 0);
  var WHITE = display.color(255, 255, 255);
  var GREEN = display.color(0, 200, 0);
  var RED = display.color(255, 80, 80);
  var GRAY = display.color(140, 140, 140);

  var fi = 2; // 433.92 MHz
  var lastSub = '';
  var captured = false;
  var status = '';

  function freq() { return FREQS[fi]; }

  function drawMain() {
    display.drawFillRect(0, 0, W, H, BLACK);
    display.drawRect(4, 4, W - 8, H - 8, GRAY);
    display.setTextColor(GREEN);
    display.setTextSize(2);
    display.drawString('DECODER STUDIO', 12, 12);
    display.setTextSize(1);
    display.setTextColor(WHITE);
    display.drawString('Freq: ' + freq().toFixed(2) + ' MHz', 12, 42);
    if (status) display.drawString(status, 12, 60);
    display.setTextColor(GRAY);
    display.drawString(captured ? 'OK: replay  Next: save  Prev: listen'
                                 : 'rotate: freq   OK: capture   Esc: exit', 12, H - 22);
  }

  function showDecoded(sub) {
    display.drawFillRect(0, 0, W, H, BLACK);
    display.drawRect(4, 4, W - 8, H - 8, GRAY);
    display.setTextColor(GREEN);
    display.setTextSize(1);
    display.drawString('CAPTURED @ ' + freq().toFixed(2) + ' MHz', 12, 12);

    var lines = [];
    try {
      var dec = JSON.parse(subghz.protoDecode(sub));
      if (dec.ok && dec.frames && dec.frames.length > 0) {
        var f = dec.frames[0];
        lines.push('Protocol: ' + f.protocol);
        if (f.data) lines.push('Data: ' + f.data);
        if (f.text) lines.push('Text: ' + f.text);
      }
    } catch (e) { /* fall through to raw field dump below */ }
    if (lines.length === 0) {
      var keys = ['Protocol', 'Preset', 'Key', 'Bit', 'TE'];
      for (var k = 0; k < keys.length; k++) {
        var idx = sub.indexOf(keys[k] + ':');
        if (idx >= 0) {
          var end = sub.indexOf('\n', idx);
          lines.push(sub.substring(idx, end < 0 ? sub.length : end).trim());
        }
      }
    }
    display.setTextColor(WHITE);
    var y = 32;
    for (var i = 0; i < lines.length && y < H - 34; i++) {
      display.drawString(lines[i].substring(0, 44), 12, y);
      y += 13;
    }
    display.setTextColor(GRAY);
    display.drawString('OK: replay  Next: save  Prev: listen  Esc: exit', 12, H - 22);
  }

  subghz.setFrequency(freq());
  drawMain();

  while (true) {
    if (keyboard.getEscPress()) return;

    if (!captured) {
      if (keyboard.getNextPress()) {
        fi = (fi + 1) % FREQS.length;
        subghz.setFrequency(freq());
        status = '';
        drawMain();
      }
      if (keyboard.getPrevPress()) {
        fi = (fi + FREQS.length - 1) % FREQS.length;
        subghz.setFrequency(freq());
        status = '';
        drawMain();
      }
      if (keyboard.getSelPress()) {
        status = 'Listening...';
        drawMain();
        var sub = subghz.read(8);
        if (sub && sub.length > 0) {
          lastSub = sub;
          captured = true;
          showDecoded(sub);
        } else {
          status = 'No signal - OK to retry';
          drawMain();
        }
      }
    } else {
      if (keyboard.getSelPress()) {
        var ok = subghz.protoTransmit(lastSub);
        status = ok ? 'Replayed' : 'Replay failed';
        showDecoded(lastSub);
        display.setTextColor(GREEN);
        display.drawString(status, 12, H - 40);
      }
      if (keyboard.getNextPress()) {
        var path = '/BruceRF/studio_' + now() + '.sub';
        storage.write(path, lastSub, "w");
        display.setTextColor(GREEN);
        display.drawString('Saved: ' + path, 12, H - 40);
      }
      if (keyboard.getPrevPress()) {
        captured = false;
        lastSub = '';
        status = '';
        drawMain();
      }
    }
    delay(30);
  }
}

main();
