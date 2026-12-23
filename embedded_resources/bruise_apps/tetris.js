// Tetris (encoder edition) for bruise
// Rotate encoder: move left/right. OK: rotate. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');

function main() {
  var W = display.width(), H = display.height();
  var BLACK = display.color(0, 0, 0);
  var WHITE = display.color(255, 255, 255);
  var GRAY = display.color(110, 110, 110);
  var COLORS = [
    display.color(0, 200, 0), display.color(0, 160, 255), display.color(255, 160, 0),
    display.color(255, 220, 0), display.color(200, 80, 255), display.color(255, 70, 60),
    display.color(80, 220, 220),
  ];
  var SHAPES = [
    [[0, 0], [1, 0], [2, 0], [3, 0]], // I
    [[0, 0], [1, 0], [0, 1], [1, 1]], // O
    [[1, 0], [0, 1], [1, 1], [2, 1]], // T
    [[1, 0], [2, 0], [0, 1], [1, 1]], // S
    [[0, 0], [1, 0], [1, 1], [2, 1]], // Z
    [[0, 0], [0, 1], [1, 1], [2, 1]], // J
    [[2, 0], [0, 1], [1, 1], [2, 1]], // L
  ];

  var COLS = 10, ROWS = 20;
  var cell = 7;
  var ox = ((W - COLS * cell) / 2) | 0, oy = 22;

  var board, piece, px, py, ptype, score, lines, level, over, lastDrop;

  function emptyBoard() {
    board = [];
    for (var r = 0; r < ROWS; r++) {
      var row = [];
      for (var c = 0; c < COLS; c++) row.push(0);
      board.push(row);
    }
  }

  function spawn() {
    ptype = random(7);
    piece = SHAPES[ptype];
    px = 3;
    py = 0;
    if (collides(px, py, piece)) over = true;
  }

  function collides(nx, ny, cells) {
    for (var i = 0; i < cells.length; i++) {
      var x = nx + cells[i][0], y = ny + cells[i][1];
      if (x < 0 || x >= COLS || y >= ROWS) return true;
      if (y >= 0 && board[y][x]) return true;
    }
    return false;
  }

  function rotate(cells) {
    // rotate around first cell
    var out = [];
    for (var i = 0; i < cells.length; i++) {
      out.push([-cells[i][1], cells[i][0]]);
    }
    return out;
  }

  function lock() {
    for (var i = 0; i < piece.length; i++) {
      var x = px + piece[i][0], y = py + piece[i][1];
      if (y >= 0) board[y][x] = ptype + 1;
    }
    // clear full lines
    for (var r = ROWS - 1; r >= 0; r--) {
      var full = true;
      for (var c = 0; c < COLS; c++) if (!board[r][c]) { full = false; break; }
      if (full) {
        board.splice(r, 1);
        var row = [];
        for (var cc = 0; cc < COLS; cc++) row.push(0);
        board.unshift(row);
        lines++;
        score += 100 * level;
        level = 1 + ((lines / 10) | 0);
        r++; // recheck same row index after splice
      }
    }
    spawn();
  }

  function draw() {
    display.drawFillRect(0, 0, W, H, BLACK);
    display.setTextColor(WHITE);
    display.setTextSize(1);
    display.drawString('Score ' + score + '  Lines ' + lines + '  Lv ' + level, 8, 6);
    display.drawRect(ox - 1, oy - 1, COLS * cell + 2, ROWS * cell + 2, GRAY);
    for (var r = 0; r < ROWS; r++) {
      for (var c = 0; c < COLS; c++) {
        if (board[r][c]) {
          display.drawFillRect(ox + c * cell + 1, oy + r * cell + 1, cell - 2, cell - 2, COLORS[board[r][c] - 1]);
        }
      }
    }
    if (!over) {
      // Ghost piece: landing column preview
      var gy = py;
      while (!collides(px, gy + 1, piece)) gy++;
      if (gy > py) {
        for (var g = 0; g < piece.length; g++) {
          var gx = px + piece[g][0], gyy = gy + piece[g][1];
          if (gyy >= 0) display.drawRect(ox + gx * cell + 1, oy + gyy * cell + 1, cell - 2, cell - 2, GRAY);
        }
      }
      for (var i = 0; i < piece.length; i++) {
        var x = px + piece[i][0], y = py + piece[i][1];
        if (y >= 0) display.drawFillRect(ox + x * cell + 1, oy + y * cell + 1, cell - 2, cell - 2, COLORS[ptype]);
      }
    } else {
      display.setTextColor(display.color(255, 80, 80));
      display.setTextSize(2);
      display.drawString('GAME OVER', W / 2 - 90, H / 2 - 12);
      display.setTextSize(1);
      display.setTextColor(WHITE);
      display.drawString('OK: again  Esc: exit', W / 2 - 68, H / 2 + 16);
    }
  }

  emptyBoard();
  score = 0; lines = 0; level = 1; over = false;
  spawn();
  lastDrop = now();
  draw();

  while (true) {
    if (keyboard.getEscPress()) return;
    if (keyboard.getPrevPress() && !over && !collides(px - 1, py, piece)) px--;
    if (keyboard.getNextPress() && !over && !collides(px + 1, py, piece)) px++;
    if (keyboard.getSelPress()) {
      if (over) {
        emptyBoard();
        score = 0; lines = 0; level = 1; over = false;
        spawn();
      } else {
        var rot = rotate(piece);
        // try wall kicks: 0, -1, +1
        if (!collides(px, py, rot)) piece = rot;
        else if (!collides(px - 1, py, rot)) { px--; piece = rot; }
        else if (!collides(px + 1, py, rot)) { px++; piece = rot; }
      }
      draw();
    }
    if (!over && now() - lastDrop >= Math.max(120, 600 - (level - 1) * 60)) {
      lastDrop = now();
      if (!collides(px, py + 1, piece)) py++;
      else lock();
    }
    draw();
    delay(25);
  }
}

main();
