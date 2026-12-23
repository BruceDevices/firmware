// E-reader for bruise
// Pick a .txt file, then read it in the built-in text viewer
// (encoder scrolls). Esc exits the viewer, then the app.
var display = require('display');
var keyboard = require('keyboard');
var dialog = require('dialog');
var storage = require('storage');

function main() {
  while (true) {
    var path = dialog.pickFile('/');
    if (!path) return;

    var content;
    try {
      content = storage.read(path);
    } catch (e) {
      dialog.error('Cannot read file');
      continue;
    }
    if (!content) {
      dialog.error('Empty file');
      continue;
    }

    var name = path.substring(path.lastIndexOf('/') + 1);
    dialog.viewText(content, name);

    if (keyboard.getEscPress()) return;
  }
}

main();
