// Demo: local user module loading with require('greeter').
// Looks for modules/greeter.js next to this script. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');

function main() {
  var W = display.width(), H = display.height();
  var WHITE = display.color(255, 255, 255);
  var BLACK = display.color(0, 0, 0);
  var GREEN = display.color(0, 200, 0);

  display.drawFillRect(0, 0, W, H, BLACK);
  display.setTextColor(WHITE);
  display.setTextSize(1);
  display.drawString("require('greeter') demo", 10, 10);

  try {
    var greeter = require('greeter');
    display.setTextColor(GREEN);
    display.drawString(greeter.hello(), 10, 26);
    display.drawString('module value: ' + greeter.value, 10, 42);
  } catch (e) {
    display.drawString('require failed: ' + e, 10, 26);
  }

  display.setTextColor(WHITE);
  display.drawString('Esc: exit', 10, H - 16);
  while (!keyboard.getEscPress()) delay(50);
}

main();
