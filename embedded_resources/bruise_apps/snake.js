// Snake (encoder edition) for bruise
// Rotate encoder: turn left / right. OK: pause. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');

function main() {
  var W = display.width(), H = display.height();
  var BLACK = display.color(0, 0, 0);
  var GREEN = display.color(0, 200, 0);
  var RED = display.color(255, 60, 60);
  var WHITE = display.color(255, 255, 255);
  var GRAY = display.color(130, 130, 130);

  var cell = 8;
  var cols = (W / cell) | 0;
  var rows = ((H - 24) / cell) | 0;
  var oy = 24;

  var snake, dir, food, score, speed, paused, over;

  function placeFood() {
    for (var attempt = 0; attempt < 200; attempt++) {
      var f = [random(cols), random(rows)];
      var bad = false;
      for (var i = 0; i < snake.length; i++) {
        if (snake[i][0] === f[0] && snake[i][1] === f[1]) { bad = true; break; }
      }
      if (!bad) { food = f; return; }
    }
    food = [0, 0]; // board nearly full: first free cell fallback
    for (var y = 0; y < rows; y++) {
      for (var x = 0; x < cols; x++) {
        var taken = false;
        for (var j = 0; j < snake.length; j++) {
          if (snake[j][0] === x && snake[j][1] === y) { taken = true; break; }
        }
        if (!taken) { food = [x, y]; return; }
      }
    }
  }

  function reset() {
    snake = [[10, 8], [9, 8], [8, 8]];
    dir = [1, 0];
    score = 0;
    speed = 130;
    paused = false;
    over = false;
    placeFood();
  }

  function draw() {
    display.drawFillRect(0, 0, W, H, BLACK);
    display.setTextColor(WHITE);
    display.setTextSize(1);
    display.drawString('Snake  Score: ' + score, 6, 5);
    display.drawRect(0, oy - 1, W - 1, rows * cell + 1, GRAY);
    display.drawFillRect(food[0] * cell + 1, oy + food[1] * cell + 1, cell - 2, cell - 2, RED);
    for (var i = 0; i < snake.length; i++) {
      var c = i === 0 ? WHITE : GREEN;
      display.drawFillRect(snake[i][0] * cell + 1, oy + snake[i][1] * cell + 1, cell - 2, cell - 2, c);
    }
    if (paused && !over) {
      display.setTextColor(WHITE);
      display.drawString('PAUSED - OK to resume', W / 2 - 70, H - 14);
    }
  }

  function gameOver() {
    over = true;
    display.drawFillRect(0, 0, W, H, BLACK);
    display.setTextColor(RED);
    display.setTextSize(2);
    display.drawString('GAME OVER', W / 2 - 80, H / 2 - 30);
    display.setTextColor(WHITE);
    display.setTextSize(1);
    display.drawString('Score: ' + score, W / 2 - 35, H / 2 + 5);
    display.drawString('OK: again   Esc: exit', W / 2 - 75, H / 2 + 25);
    while (true) {
      if (keyboard.getEscPress()) return false;
      if (keyboard.getSelPress()) { reset(); return true; }
      delay(30);
    }
  }

  reset();
  var lastMove = now();
  var turn = 0; // -1 left, +1 right (relative to heading)

  while (true) {
    if (keyboard.getEscPress()) return;
    if (keyboard.getPrevPress()) turn = -1;
    if (keyboard.getNextPress()) turn = 1;
    if (keyboard.getSelPress()) paused = !paused;

    if (!paused && now() - lastMove >= speed) {
      lastMove = now();
      if (turn === 1) dir = [-dir[1], dir[0]];        // clockwise
      else if (turn === -1) dir = [dir[1], -dir[0]]; // counter-clockwise
      turn = 0;
      var head = [snake[0][0] + dir[0], snake[0][1] + dir[1]];
      if (head[0] < 0 || head[1] < 0 || head[0] >= cols || head[1] >= rows) {
        if (!gameOver()) return;
        lastMove = now();
        continue;
      }
      var hit = false;
      for (var i = 0; i < snake.length; i++) {
        if (snake[i][0] === head[0] && snake[i][1] === head[1]) { hit = true; break; }
      }
      if (hit) {
        if (!gameOver()) return;
        lastMove = now();
        continue;
      }
      snake.unshift(head);
      if (head[0] === food[0] && head[1] === food[1]) {
        score++;
        if (speed > 60) speed -= 4;
        placeFood();
      } else {
        snake.pop();
      }
    }
    draw();
    delay(20);
  }
}

main();
