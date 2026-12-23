// Breakout (encoder edition) for bruise
// Rotate encoder: move paddle. OK: launch / restart. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');

function main() {
  var W = display.width(), H = display.height();
  var BLACK = display.color(0, 0, 0);
  var WHITE = display.color(255, 255, 255);
  var GREEN = display.color(0, 200, 0);
  var RED = display.color(255, 70, 60);
  var BLUE = display.color(80, 160, 255);
  var GRAY = display.color(140, 140, 140);

  var ROWS = 5, COLS = 8;
  var brickW = ((W - 16) / COLS) | 0, brickH = 10, brickTop = 26, brickGap = 2;
  var rowColors = [RED, display.color(255, 160, 0), display.color(255, 220, 0), GREEN, BLUE];

  var paddleW = 52, paddleH = 6, paddleY = H - 14;
  var ballR = 3;

  var paddleX, ballX, ballY, vx, vy, bricks, score, lives, level, serving, over;

  function resetBall() {
    paddleX = (W - paddleW) / 2;
    ballX = W / 2;
    ballY = paddleY - ballR - 2;
    vx = 2;
    vy = -3;
    serving = true;
  }

  function resetLevel() {
    bricks = [];
    for (var r = 0; r < ROWS; r++) {
      bricks.push([]);
      for (var c = 0; c < COLS; c++) bricks[r].push(true);
    }
    resetBall();
  }

  function resetGame() {
    score = 0;
    lives = 3;
    level = 1;
    over = false;
    resetLevel();
  }

  function draw() {
    display.drawFillRect(0, 0, W, H, BLACK);
    display.setTextColor(WHITE);
    display.setTextSize(1);
    display.drawString('Score ' + score + '   Lives ' + lives + '   Lv ' + level, 8, 6);
    for (var r = 0; r < ROWS; r++) {
      for (var c = 0; c < COLS; c++) {
        if (bricks[r][c]) {
          display.drawFillRect(
            8 + c * brickW + brickGap / 2,
            brickTop + r * (brickH + brickGap),
            brickW - brickGap,
            brickH,
            rowColors[r]
          );
        }
      }
    }
    display.drawFillRect(paddleX, paddleY, paddleW, paddleH, WHITE);
    display.drawFillRect(ballX - ballR, ballY - ballR, ballR * 2, ballR * 2, RED);
    if (serving) {
      display.setTextColor(GRAY);
      display.drawString('OK: launch', W / 2 - 30, H - 28);
    }
    if (over) {
      display.setTextColor(RED);
      display.setTextSize(2);
      display.drawString('GAME OVER', W / 2 - 85, H / 2 - 10);
      display.setTextSize(1);
      display.setTextColor(WHITE);
      display.drawString('OK: again  Esc: exit', W / 2 - 68, H / 2 + 18);
    }
  }

  function stepBall() {
    ballX += vx;
    ballY += vy;
    if (ballX < ballR) { ballX = ballR; vx = -vx; }
    if (ballX > W - ballR) { ballX = W - ballR; vx = -vx; }
    if (ballY < ballR + 18) { ballY = ballR + 18; vy = -vy; }

    // Paddle collision (angle from hit position)
    if (vy > 0 && ballY + ballR >= paddleY && ballY - ballR <= paddleY + paddleH &&
        ballX >= paddleX && ballX <= paddleX + paddleW) {
      var rel = (ballX - paddleX) / paddleW; // 0..1
      vx = (rel - 0.5) * 6;
      if (vx > -1 && vx < 1) vx = vx < 0 ? -1 : 1;
      vy = -Math.abs(vy);
      ballY = paddleY - ballR;
    }

    // Brick collisions
    for (var r = 0; r < ROWS; r++) {
      for (var c = 0; c < COLS; c++) {
        if (!bricks[r][c]) continue;
        var bx = 8 + c * brickW, by = brickTop + r * (brickH + brickGap);
        if (ballX + ballR > bx && ballX - ballR < bx + brickW &&
            ballY + ballR > by && ballY - ballR < by + brickH) {
          bricks[r][c] = false;
          score += 10;
          vy = -vy;
          if (Math.abs(ballX - (bx + brickW / 2)) > brickW / 2 - 2) vx = -vx;
        }
      }
    }

    // Missed paddle
    if (ballY - ballR > H) {
      lives--;
      if (lives <= 0) {
        over = true;
      } else {
        resetBall();
      }
    }

    // Level cleared?
    var left = 0;
    for (var rr = 0; rr < ROWS; rr++) for (var cc = 0; cc < COLS; cc++) if (bricks[rr][cc]) left++;
    if (left === 0 && !over) {
      level++;
      vx = vx > 0 ? 2 + level : -(2 + level);
      vy = -(3 + level);
      resetLevel();
      ballX = W / 2;
      serving = false;
    }
  }

  resetGame();
  draw();
  while (true) {
    if (keyboard.getEscPress()) return;
    if (keyboard.getPrevPress()) paddleX = Math.max(0, paddleX - 7);
    if (keyboard.getNextPress()) paddleX = Math.min(W - paddleW, paddleX + 7);
    if (keyboard.getSelPress()) {
      if (over) {
        resetGame();
      } else if (serving) {
        serving = false;
        ballY = paddleY - ballR - 2;
      }
    }
    if (serving && !over) {
      ballX = paddleX + paddleW / 2;
      ballY = paddleY - ballR - 2;
    } else if (!over) {
      stepBall();
    }
    draw();
    delay(16);
  }
}

main();
