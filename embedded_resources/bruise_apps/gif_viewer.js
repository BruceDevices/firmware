// GIF viewer for bruise
// Lists .gif files in /gifs (LittleFS first, then SD). Rotate: prev/next
// GIF. OK: play/pause. Esc: exit.
var display = require('display');
var keyboard = require('keyboard');
var storage = require('storage');

function listGifs(fsName) {
  try {
    var names = storage.readdir(fsName, '/gifs');
    var out = [];
    for (var i = 0; i < names.length; i++) {
      var n = names[i].toLowerCase();
      if (n.indexOf('.gif') === n.length - 4) out.push(names[i]); // no endsWith in MicroQuickJS
    }
    return out;
  } catch (e) {
    return [];
  }
}

function main() {
  var W = display.width(), H = display.height();
  var BLACK = display.color(0, 0, 0);
  var WHITE = display.color(255, 255, 255);
  var GRAY = display.color(140, 140, 140);

  var fsName = 'littlefs';
  var files = listGifs(fsName);
  if (files.length === 0) {
    fsName = 'sd';
    files = listGifs(fsName);
  }

  display.drawFillRect(0, 0, W, H, BLACK);
  display.setTextColor(WHITE);
  display.setTextSize(1);

  if (files.length === 0) {
    display.drawString('No GIFs found in /gifs', 10, H / 2 - 10);
    display.setTextColor(GRAY);
    display.drawString('Put .gif files there via WebUI', 10, H / 2 + 8);
    while (!keyboard.getEscPress()) delay(50);
    return;
  }

  var idx = 0;
  var playing = true;
  var gif = null;

  function tryOpen(i) {
    try {
      return display.gifOpen(fsName, '/gifs/' + files[i]);
    } catch (e) {
      return null;
    }
  }

  var cw = 0, ch = 0;
  function measure() {
    cw = 0; ch = 0;
    if (gif) {
      var d = gif.dimensions();
      if (d) { cw = d.width; ch = d.height; }
    }
  }

  gif = tryOpen(idx);
  while (!gif && files.length > 1) {
    idx = (idx + 1) % files.length;
    gif = tryOpen(idx);
  }
  measure();

  function showCurrent() {
    display.drawFillRect(0, 0, W, H, BLACK);
    display.setTextColor(WHITE);
    display.setTextSize(1);
    display.drawString(files[idx].substring(0, 40), 8, 4);
    display.setTextColor(GRAY);
    display.drawString((idx + 1) + '/' + files.length + '  rotate: switch  OK: play/pause', 8, H - 14);
    if (gif) gif.playFrame(((W - cw) / 2) | 0, (14 + ((H - 28 - ch) / 2)) | 0);
  }

  showCurrent();
  while (true) {
    if (keyboard.getEscPress()) {
      if (gif) gif.close();
      return;
    }
    var nxt = keyboard.getNextPress();
    var prv = keyboard.getPrevPress();
    if (nxt || prv) {
      if (gif) gif.close();
      idx = nxt ? (idx + 1) % files.length : (idx + files.length - 1) % files.length;
      gif = tryOpen(idx);
      measure();
      showCurrent();
      continue;
    }
    if (keyboard.getSelPress()) {
      playing = !playing;
      if (!playing) {
        showCurrent();
      } else if (gif) {
        gif.reset();
      }
    }
    if (playing && gif) gif.playFrame(((W - cw) / 2) | 0, (14 + ((H - 28 - ch) / 2)) | 0);
    delay(30);
  }
}

main();
