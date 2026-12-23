// Pomodoro focus timer for bruise
// Rotate encoder: set minutes. OK: start/pause. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');
var audio = require('audio');
var led = require('led');

function main() {
  var W = display.width(), H = display.height();
  var BLACK = display.color(0, 0, 0);
  var WHITE = display.color(255, 255, 255);
  var GREEN = display.color(0, 200, 0);
  var RED = display.color(255, 80, 80);
  var GRAY = display.color(140, 140, 140);

  var minutes = 25;
  var remaining = minutes * 60;
  var running = false;
  var done = false;
  var lastTick = now();

  function fmt(s) {
    var m = (s / 60) | 0, sec = s % 60;
    return (m < 10 ? '0' : '') + m + ':' + (sec < 10 ? '0' : '') + sec;
  }

  function draw() {
    display.drawFillRect(0, 0, W, H, BLACK);
    display.drawRect(4, 4, W - 8, H - 8, GRAY);
    display.setTextColor(WHITE);
    display.setTextSize(1);
    display.drawString('POMODORO', W / 2 - 32, 12);
    display.setTextColor(done ? GREEN : WHITE);
    display.setTextSize(3);
    display.drawString(fmt(remaining), W / 2 - 52, H / 2 - 22);
    display.setTextSize(1);
    display.setTextColor(GRAY);
    var hint = done ? 'OK: again  Esc: exit'
             : running ? 'OK: pause  Esc: exit'
             : 'rotate: set  OK: start  Esc: exit';
    display.drawString(hint, W / 2 - 82, H - 24);
    if (done) {
      display.setTextColor(RED);
      display.drawString("TIME'S UP", W / 2 - 32, H - 42);
    }
  }

  draw();
  while (true) {
    if (keyboard.getEscPress()) return;
    if (keyboard.getPrevPress()) {
      if (!running) { minutes = minutes > 1 ? minutes - 1 : 120; remaining = minutes * 60; done = false; draw(); }
    }
    if (keyboard.getNextPress()) {
      if (!running) { minutes = minutes < 120 ? minutes + 1 : 1; remaining = minutes * 60; done = false; draw(); }
    }
    if (keyboard.getSelPress()) {
      if (done) { done = false; remaining = minutes * 60; }
      running = !running;
      lastTick = now();
      draw();
    }
    if (running && now() - lastTick >= 1000) {
      lastTick = now();
      if (remaining > 0) remaining--;
      if (remaining === 0) {
        running = false;
        done = true;
        audio.tone(880, 300);
        led.blink(200);
        delay(150);
        audio.tone(880, 300);
        led.blink(200);
        delay(150);
        audio.tone(1320, 600);
        led.blink(250);
      }
      draw();
    }
    delay(40);
  }
}

main();
