# BadUSB / BLE DuckyScript 3.0 test payloads

Manual test payloads for the DuckyScript 3.0 features of the BadUSB/BLE keyboard-injection module. Each `.txt` file is one payload. You copy them to the device, run one from the BadUSB menu, and compare what was typed against the `EXPECTED` comment block at the top of the file.

## Purpose

- Exercise each supported DuckyScript command family on real hardware.
- Self-check where possible: a test prints `PASS: <name>` or `FAIL: <name>` into the editor.
- Catch state leaking between runs (delays, variables, constants).

## How to run

1. Copy the `.txt` files to the SD card (or LittleFS, depending on the build) in the folder the BadUSB menu reads payloads from.
2. Connect the device to the host PC over USB. The host layout must be **US keyboard**.
3. On the host, open a plain text editor (Notepad), empty, and **focus it**. Do NOT use VS Code or any editor with autocomplete: its suggestion popup swallows the Enter that STRINGLN sends and lines run together.
4. On the device, open the BadUSB menu and select the payload. Run it.
5. Wait for the script to finish. Compare the editor contents with the `REM Expected` block at the top of the file.
6. A test passes when every line shows the expected text and no `FAIL:` line appears.
7. Start each run with an empty editor. Close the document without saving between runs if the editor keeps old text.

Notes on running:

- Every script begins with REM header lines (not typed), then `DELAY 1000`, so there is a one-second pause before any keystroke.
- Files that are marked MANUAL, or that involve waiting for a host lock key or the device button, need you to act during the run. Their REM block says what to do.
- Do not run these with a focused terminal, shell, or Run dialog. The tests type only into the focused editor.

## Conventions

- All files use LF line endings and end with a single newline.
- Only supported syntax is used. Compound expressions are parenthesized, except in one clearly labelled line in `07_variables.txt`.
- `STRING` does not interpolate `$variables`. Variables are checked through `IF` statements.
- Files never use `CTRL ALT DELETE`, `GUI r`, shell commands, or `ATTACKMODE`.

## Test files

| File | Feature | Expected result | Board caveats |
|---|---|---|---|
| `01_strings.txt` | `STRING`, `STRINGLN`, trailing-space trim, `REM`, `//`, `REPEAT` | Lines `hello world`, `first line`, `second line`, `trailing spaces test|end`, `rrrr` (see file), and `after comments`. The `//` line types nothing. | `REPEAT` count semantics are noted in the file. |
| `02_delays.txt` | `DELAY` clamp and fallback, `DEFAULT_DELAY`, `STRING_DELAY`, `DEFAULT_STRING_DELAY` | Text appears in order. `SLOW` types visibly slower than `FAST`. Lines after `DEFAULT_DELAY 200` pause between commands. | Pure timing test. Watch the pace, not the text. |
| `03_state_leak_a.txt` | Sets `DEFAULT_STRING_DELAY 300` and `DEFAULT_DELAY 500` | Slow typing. Run this first. | Run it, then B. |
| `03_state_leak_b.txt` | Sets no delays | Typed at normal speed right after A. If it is slow, the delays leaked. | Run A, then B, then A again through the restart prompt, then B again. |
| `04_keys_combos.txt` | Arrows, HOME, END, DEL, BACKSPACE, `SHIFT HOME`, `SHIFT a`, `CTRL a`, `CTRL-SHIFT LEFT`, `CTRL SHIFT` combos, NUMLOCK, CAPSLOCK, SCROLLLOCK toggled twice | Lines `abcdghi`, `>>line two`, `select this REPLACED`, `kept`, `ABC`, then `keys done`. | Lock keys are toggled twice to restore the host state. Word selection follows the host editor. |
| `05_define.txt` | `DEFINE`, `#NAME` replacement, longer names first | `hello Bruce`, `abcBruce xyz`, `Bruce_Long`, `PASS: define in expression`. | None. |
| `06_blocks.txt` | `REM_BLOCK`, `STRING` block, `STRINGLN` block, bare `STRINGLN` as the last section | `PASS: REM_BLOCK hid two lines`, `helloworld`, `line one`, `line two`, then one blank line. Hidden FAIL lines never type. | None. |
| `07_variables.txt` | Parenthesized and unparenthesized precedence, exponent, hex, `%`, wrap (`3 - 5` = 65534), `$A = ( $A + 1 )`, `DELAY $WAIT` | All lines `PASS:`. | The unparenthesized precedence check is labelled and may be wrong on some firmware builds. |
| `08_if_else.txt` | `IF`/`ELSE IF`/`ELSE`, nested `IF`, `&&`, `||`, `IF $FLAG THEN` | All lines `PASS:`. | None. |
| `09a_while.txt` | `WHILE`, nested `WHILE` | `*****` on one line, `xx` three times, and `PASS:` lines. | None. |
| `09b_while_true_abort.txt` | `WHILE TRUE` (MANUAL) | A `.` every 500 ms until you abort with Esc. | Abort is manual. See the file. |
| `10a_functions.txt` | `FUNCTION`, calls, `RETURN` in `IF` and assignment, nested calls, global variables | All lines `PASS:`. | None. |
| `10b_function_depth.txt` | Recursion past depth 8 | `before recursion` is typed. The device shows a depth error. No `FAIL:` line is typed. | Error is shown on the device screen. |
| `11_hold_release.txt` | `HOLD SHIFT`, `RELEASE SHIFT` | `abcABCabc`. | Depends on the firmware honouring a held modifier during `STRING`. |
| `12_random_jitter.txt` | `RANDOM_*` commands, `$_RANDOM_INT` with min and max 5, `$_JITTER_ENABLED`, `$_JITTER_MAX` | One random char per RANDOM line, `PASS:` for the range check, and the jittered sentence. | Random values differ each run. Only the range check is self-checking. |
| `13_led.txt` | `LED_R`, `LED_G`, `LED_RGB r g b`, `LED_OFF` | Red, green, orange, purple, then off on the device LED. | Only on boards with an RGB LED. Elsewhere the device prints `UNKNOWN COMMAND`. |
| `14_wait_for_lock.txt` | `WAIT_FOR_CAPS_CHANGE`, `WAIT_FOR_NUM_CHANGE`, `$_CAPSLOCK_ON`, `$_NUMLOCK_ON` (MANUAL) | You press Caps Lock and Num Lock on the host when prompted. `PASS:` lines follow. | Not supported on the CH9329 serial keyboard. It prints a message and continues. |
| `14b_save_restore_locks.txt` | `SAVE_HOST_KEYBOARD_LOCK_STATE`, `RESTORE_HOST_KEYBOARD_LOCK_STATE` (MANUAL) | You change Caps and Num Lock on the host; the script puts them back. Two `PASS:` lines. | Not supported on the CH9329 serial keyboard. |
| `15a_restart_stop.txt` | `WAIT_FOR_BUTTON_PRESS`, `RESTART_PAYLOAD` (MANUAL) | `RUN`, `RESTARTING`, then `RUN` again after you press the device button. No `FAIL:` line. | Each button press restarts the script. Leave the device alone to end it. |
| `15b_stop_payload.txt` | `STOP_PAYLOAD` | Only the first line is typed. The `FAIL:` line never appears. | None. |
| `16a_unknown_command.txt` | Unknown command is typed as text, script continues | `before unknown`, `FROBNICATE 123`, then `PASS: script continued after unknown command`. | Any unsupported command (ATTACKMODE, BUTTON_DEF ...) is typed into the host the same way. |
| `16b_div_zero.txt` | Division by zero error | Only `before div` is typed. The device shows a division-by-zero error. | None. |
| `16c_undefined_var.txt` | Undefined variable error | Only `before undefined` is typed. The device shows an undefined-variable error. | None. |
| `16d_unmatched_if.txt` | Unmatched `IF` | The script refuses to start. The device names the line. Nothing is typed. | If the script types anything, the firmware did not reject it. |
| `16e_unmatched_while.txt` | Unmatched `WHILE` | The script refuses to start. The device names the line. Nothing is typed. | Same as 16d. |

## Host and hardware assumptions

- Host keyboard layout: US. Symbols such as `|`, `>`, `*`, `#`, `$`, `%`, and `^` depend on this layout.
- Host editor: any plain text editor with word-wrap off. Word selection (`CTRL-SHIFT LEFT`) assumes Notepad-like behaviour.
- The LED test (`13`) needs a board with an RGB LED.
- The host-lock tests (`14`) and the CH9329 serial keyboard do not mix. Use a native USB HID keyboard path.
- The button test (`15`) needs the device button.
