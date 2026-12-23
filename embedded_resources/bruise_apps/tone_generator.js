// Tone / function generator for bruise
// Rotate encoder: frequency up/down. OK: output on/off. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');
var audio = require('audio');

function main() {
  var W = display.width(), H = display.height();
  var BLACK = display.color(0, 0, 0);
  var WHITE = display.color(255, 255, 255);
  var GREEN = display.color(0, 200, 0);
  var GRAY = display.color(140, 140, 140);

  var NOTE_NAMES = ['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B'];
  var freq = 440;
  var on = false;
  var phase = 0;
  var lastTone = 0;

  function noteName(f) {
    var midi = Math.round(69 + 12 * Math.log(f / 440) / Math.LN2);
    var cents = Math.round(1200 * Math.log(f / (440 * Math.pow(2, (midi - 69) / 12))) / Math.LN2);
    var name = NOTE_NAMES[((midi % 12) + 12) % 12] + (Math.floor(midi / 12) - 1);
    return name + (cents >= 0 ? ' +' : ' ') + cents + 'c';
  }

  function draw() {
    display.drawFillRect(0, 0, W, H, BLACK);
    display.setTextColor(WHITE);
    display.setTextSize(1);
    display.drawString('TONE GENERATOR', 10, 8);
    display.setTextSize(3);
    display.drawString(Math.round(freq) + ' Hz', 10, 26);
    display.setTextSize(1);
    display.setTextColor(GREEN);
    display.drawString(noteName(freq), 10, 58);
    display.setTextColor(on ? GREEN : GRAY);
    display.drawString(on ? 'OUTPUT ON' : 'output off', 10, 74);

    // Animated sine preview
    var cy = H / 2 + 24, amp = 22;
    var period = Math.max(24, 22000 / freq); // pixels per cycle, compressed for display
    display.setTextColor(GREEN);
    for (var x = 0; x < W; x += 3) {
      var y = cy + Math.sin((x + phase) * 2 * Math.PI / period) * amp;
      display.drawFillRect(x, y, 2, 2, GREEN);
    }

    display.setTextColor(WHITE);
    display.drawString('rotate: freq   OK: on/off   Esc: exit', 10, H - 16);
  }

  draw();
  while (true) {
    if (keyboard.getEscPress()) return;
    if (keyboard.getNextPress()) {
      freq = Math.min(20000, freq * 1.03);
      draw();
    }
    if (keyboard.getPrevPress()) {
      freq = Math.max(20, freq / 1.03);
      draw();
    }
    if (keyboard.getSelPress()) {
      on = !on;
      lastTone = 0;
      draw();
    }
    if (on && now() - lastTone >= 200) {
      lastTone = now();
      audio.tone(Math.round(freq), 250, true);
      phase = (phase + 6) % 10000;
      draw();
    }
    delay(30);
  }
}

main();
