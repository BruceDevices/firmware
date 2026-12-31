#include "display.h"
#include "main_menu.h"
#include "epaper.h"
#include "core/wifi/webInterface.h" // for server
#include "core/wifi/wg.h"           //for isConnectedWireguard to print wireguard lock
#include "hal/power/gauge.h"
#include "hal/inputs/touch.h"
#include "mykeyboard.h"
#include "settings.h" //for timeStr
#include "utils.h"
#include <JPEGDecoder.h>
#include <interface.h> //for charging ischarging to print charging indicator
#include <memory>

#define MAX_MENU_SIZE (int)(tftHeight / 25)

uint8_t mainMenuGridColumns = 0;
bool (*gridPageTapHandler)(int x, int y, int currentIndex, int &newIndex) = nullptr;

#if defined(HAS_TOUCH)
static bool s_pageUpVisible = false, s_pageDownVisible = false;
static int s_pageUpX = 0, s_pageUpY = 0, s_pageUpW = 0, s_pageUpH = 0;
static int s_pageDownX = 0, s_pageDownY = 0, s_pageDownW = 0, s_pageDownH = 0;
static int s_pageUpTargetIndex = 0, s_pageDownTargetIndex = 0;
#endif

// Send the ST7789 into or out of sleep mode
void panelSleep(bool on) {
#if defined(ST7789_2_DRIVER) || defined(ST7789_DRIVER)
    if (on) {
        tft.writecommand(0x10); // SLPIN: panel off
        delay(5);
    } else {
        tft.writecommand(0x11); // SLPOUT: panel on
        delay(120);
    }
#endif
    // Disables tft writings on the display
    tft.setSleepMode(on);
}

// Boards without their own isCharging() fall back to the HAL (gauge IC or analog divider heuristic)
bool __attribute__((weak)) isCharging() { return hal_gauge_is_charging(); }
/***************************************************************************************
** Function name: displayScrollingText
** Description:   Scroll large texts into screen
***************************************************************************************/
// E-paper can't animate: every step costs a panel refresh, so scroll less often and
// further per step.
#if defined(E_PAPER_DISPLAY)
#define SCROLL_TEXT_INTERVAL_MS 2000
#define SCROLL_TEXT_STEP 5
#else
#define SCROLL_TEXT_INTERVAL_MS 200
#define SCROLL_TEXT_STEP 1
#endif

void displayScrollingText(const String &text, Opt_Coord &coord, bool highlight) {
    int len = text.length();
    String displayText = text + "        "; // Add spaces for smooth looping
    int scrollLen = len + 8;                // Full text plus space buffer
    static int i = 0;
    static long _lastmillis = 0;
    uint16_t fg = highlight ? coord.bgcolor : coord.fgcolor;
    uint16_t bg = highlight ? coord.fgcolor : coord.bgcolor;
    tft.setTextColor(fg, bg);
    if (len < coord.size) {
        // Text fits within limit, no scrolling needed
        return;
    } else if (millis() > _lastmillis + SCROLL_TEXT_INTERVAL_MS) {
        String scrollingPart =
            displayText.substring(i, i + (coord.size - 1)); // Display charLimit characters at a time
        // Clear the previous text before printing the new one, on the same background the
        // text is printed on.
        tft.fillRect(coord.x, coord.y, (coord.size - 1) * LW * tft.getTextSize(), LH * tft.getTextSize(), bg);
        tft.setCursor(coord.x, coord.y);
        tft.print(scrollingPart);
        _lastmillis = millis();
        if (i == 0) _lastmillis += 1000;        // linger on the start of the text
        if (i >= scrollLen - coord.size) i = 0; // Loop back
        else {
            i += SCROLL_TEXT_STEP;
            if (i > scrollLen - coord.size) i = scrollLen - coord.size; // last step lands on the end
        }
    }
}

/***************************************************************************************
** Function name: drawGradientButton
** Description:   Rounded button with a vertical gradient fill and a 1px border: the submenu items and the
**                touch footer buttons. The fill is built from the same rounded rectangle as the border (two
**                rounded caps plus plain bands between them), so no gradient is ever painted outside the
* corners.
***************************************************************************************/
uint16_t pressedButtonColor(uint16_t color) {
    const unsigned int r = ((color >> 11) & 0x1f) * 255 / 31;
    const unsigned int g = ((color >> 5) & 0x3f) * 255 / 63;
    const unsigned int b = (color & 0x1f) * 255 / 31;
    const uint16_t contrast = (299 * r + 587 * g + 114 * b >= 128000) ? TFT_BLACK : TFT_WHITE;
#if defined(E_PAPER_DISPLAY)
    return contrast;
#else
    return blendColors(color, contrast, 100);
#endif
}

static void drawGradientButton(
    int x, int y, int w, int h, uint16_t topColor, uint16_t bottomColor, uint16_t borderColor, int maxRadius,
    bool pressed = false
) {
    const int r = min(maxRadius, h / 2);
#if defined(E_PAPER_DISPLAY)
    tft.fillRoundRect(x, y, w, h, r, pressed ? borderColor : bruceConfig.bgColor);
#else
    if (pressed) {
        topColor = pressedButtonColor(topColor);
        bottomColor = pressedButtonColor(bottomColor);
    }
    const int midTop = y + r;
    const int midH = h - 2 * r;
    if (midH < r || midH < 2) {
        // too short for a banded gradient: single rounded fill in the mid colour
        tft.fillRoundRect(x, y, w, h, r, blendColors(topColor, bottomColor, 128));
    } else {
        tft.fillRoundRect(x, y, w, 2 * r, r, blendColors(topColor, bottomColor, 0));
        tft.fillRoundRect(x, y + h - 2 * r, w, 2 * r, r, blendColors(topColor, bottomColor, 255));
        const int bands = min(6, midH);
        for (int band = 0; band < bands; band++) {
            const uint8_t amount = static_cast<uint8_t>((band * 255) / max(1, bands - 1));
            const int y0 = midTop + (midH * band) / bands;
            const int y1 = midTop + (midH * (band + 1)) / bands;
            tft.fillRect(x, y0, w, y1 - y0, blendColors(topColor, bottomColor, amount));
        }
    }
#endif
    tft.drawRoundRect(x, y, w, h, r, borderColor);
}

/***************************************************************************************
** Function name: TouchFooter
** Description:   Draw touch screen footer
***************************************************************************************/
void TouchFooter(uint16_t color, int pressedIndex) {
#if defined(HAS_TOUCH)
    const int third = tftWidth / 3;
    const int gap = 2;
    // Fixed size, ending 1 px above the bottom of the screen; the main border stays clear of them
    // (BORDER_OFFSET_BOTTOM).
    const int top = tftHeight - 1;
    const int height = TOUCH_FOOTER_HEIGHT;
    tft.setTextColor(color);
    tft.setTextSize(FM);
    for (int i = 0; i < 3; i++) {
        const int left = i == 0 ? BORDER_OFFSET_FROM_SCREEN_EDGE : i * third + gap;
        const int right = i == 2 ? tftWidth - BORDER_OFFSET_FROM_SCREEN_EDGE : (i + 1) * third - gap;
        String label = i == 0 ? "PREV" : (i == 1 ? "SEL" : "NEXT");
        drawGradientButton(
            left,
            top,
            right - left,
            height,
            blendColors(bruceConfig.bgColor, color, 15),
            blendColors(bruceConfig.bgColor, color, 60),
            color,
            FP + 4,
            i == pressedIndex
        );
#if defined(E_PAPER_DISPLAY)
        tft.setTextColor(i == pressedIndex ? bruceConfig.bgColor : color);
#endif
        tft.drawCentreString(label, (left + right) / 2, top + (height - (LH - 1) * FM) / 2, 1);
    }
#endif
}

#if defined(HAS_TOUCH)
static inline bool inRect(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

// Close button rectangle
#define CLOSE_BTN_W (5 * LW * FM + 4)
#define CLOSE_BTN_H (LH * FM + 4)
#define CLOSE_BTN_X (tftWidth - BORDER_OFFSET_FROM_SCREEN_EDGE - CLOSE_BTN_W)
#define CLOSE_BTN_Y BORDER_OFFSET_FROM_SCREEN_EDGE

/***************************************************************************************
** Function name: drawCloseButton
** Description:   Close button in the top-right corner (a drawn X, not text). It fills the same rectangle
**                that loopOptions() hit-tests as the close tap zone (CLOSE_BTN_* macros).
***************************************************************************************/
static void drawCloseButton(bool pressed = false) {
    const int w = CLOSE_BTN_W;
    const int h = CLOSE_BTN_H;
    // Flush with the main border
    const int x = CLOSE_BTN_X;
    const int y = CLOSE_BTN_Y;

    tft.fillRoundRect(
        x, y, w, h, 5, pressed ? pressedButtonColor(bruceConfig.bgColor) : bruceConfig.bgColor
    );
    tft.drawRoundRect(x, y, w, h, 5, bruceConfig.priColor);

    // X centred in the button
    const int cx = x + w / 2;
    const int cy = y + h / 2;
    const int r = max(3, h / 4);
    uint16_t iconColor = bruceConfig.priColor;
#if defined(E_PAPER_DISPLAY)
    if (pressed) iconColor = bruceConfig.bgColor;
#endif
    for (int o = 0; o < 2; o++) {
        tft.drawLine(cx - r, cy - r + o, cx + r, cy + r + o, iconColor);
        tft.drawLine(cx - r, cy + r + o, cx + r, cy - r + o, iconColor);
    }
    if (pressed) tft.drawRoundRect(x + 1, y + 1, w - 2, h - 2, 4, bruceConfig.priColor);
}

// Page up/down buttons gradient fill like the sub menu items with a triangle and drawn faded when not usable.
static void drawPageButton(int x, int y, int w, int h, bool up, bool enabled, bool pressed = false) {
    const uint16_t pri = bruceConfig.priColor;
    const uint16_t bg = bruceConfig.bgColor;
#if defined(E_PAPER_DISPLAY)
    const uint16_t color = pri;
#else
    const uint16_t color = enabled ? pri : blendColors(bg, pri, 60);
#endif
    // The up button gradient is reversed
    const uint16_t dark = blendColors(bg, pri, enabled ? 15 : 5);
    const uint16_t light = blendColors(bg, pri, enabled ? 60 : 20);
    drawGradientButton(x, y, w, h, up ? light : dark, up ? dark : light, color, 5, pressed);
    const int cx = x + w / 2;
    const int cy = y + h / 2;
    const int tri = 7;
#if defined(E_PAPER_DISPLAY)
    // A faded colour does not survive 1-bit: a button that cannot be used gets an outlined arrow instead
    if (!enabled) {
        if (up) tft.drawTriangle(cx, cy - tri, cx - tri, cy + tri - 2, cx + tri, cy + tri - 2, pri);
        else tft.drawTriangle(cx, cy + tri, cx - tri, cy - tri + 2, cx + tri, cy - tri + 2, pri);
        return;
    }
#endif
    uint16_t arrowColor = color;
#if defined(E_PAPER_DISPLAY)
    if (pressed) arrowColor = bg;
#endif
    if (up) tft.fillTriangle(cx, cy - tri, cx - tri, cy + tri - 2, cx + tri, cy + tri - 2, arrowColor);
    else tft.fillTriangle(cx, cy + tri, cx - tri, cy - tri + 2, cx + tri, cy - tri + 2, arrowColor);
}
#endif
/***************************************************************************************
** Function name: TouchFooter
** Description:   Draw touch screen footer
***************************************************************************************/
void MegaFooter(uint16_t color) {
    tft.drawRoundRect(
        BORDER_OFFSET_FROM_SCREEN_EDGE,
        tftHeight + BORDER_OFFSET_FROM_SCREEN_EDGE - 3,
        tftWidth - 2 * BORDER_OFFSET_FROM_SCREEN_EDGE,
        TOUCH_FOOTER_HEIGHT - BORDER_OFFSET_FROM_SCREEN_EDGE + 3,
        FP + 4,
        color
    );
    tft.setTextColor(color);
    tft.setTextSize(FM);
    tft.drawCentreString("Exit", tftWidth / 6, tftHeight + BORDER_OFFSET_FROM_SCREEN_EDGE - 1, 1);
    tft.drawCentreString("UP", tftWidth / 2, tftHeight + BORDER_OFFSET_FROM_SCREEN_EDGE - 1, 1);
    tft.drawCentreString("DOWN", 5 * tftWidth / 6, tftHeight + BORDER_OFFSET_FROM_SCREEN_EDGE - 1, 1);
}

/***************************************************************************************
** Function name: resetTftDisplay
** Description:   set cursor to 0,0, screen and text to default color
***************************************************************************************/
void resetTftDisplay(int x, int y, uint16_t fc, int size, uint16_t bg, uint16_t screen) {
    tft.setCursor(x, y);
    tft.fillScreen(screen);
    tft.setTextSize(size);
    tft.setTextColor(fc, bg);
    tft.setTextDatum(0);
}

/***************************************************************************************
** Function name: setTftDisplay
** Description:   set cursor, font color, size and bg font color
***************************************************************************************/
void setTftDisplay(int x, int y, uint16_t fc, int size, uint16_t bg) {
    if (x >= 0 && y < 0) tft.setCursor(x, tft.getCursorY());      // if -1 on x, sets only y
    else if (x < 0 && y >= 0) tft.setCursor(tft.getCursorX(), y); // if -1 on y, sets only x
    else if (x >= 0 && y >= 0) tft.setCursor(x, y);               // if x and y > 0, sets both
    tft.setTextSize(size);
    tft.setTextColor(fc, bg);
}

void turnOffDisplay() { setBrightness(0, false); }

bool wakeUpScreen() {
    previousMillis = millis();
    if (isScreenOff) {
        isScreenOff = false;
        dimmer = false;
        getBrightness();
        vTaskDelay(pdMS_TO_TICKS(200));
        return true;
    } else if (dimmer) {
        dimmer = false;
        getBrightness();
        vTaskDelay(pdMS_TO_TICKS(200));
        return true;
    }
    return false;
}

/***************************************************************************************
** Function name: wrapText
** Description:   Wrap text to fit within a maximum width, returning vector of lines
***************************************************************************************/
std::vector<String> wrapText(const String &text, int maxCharsPerLine) {
    std::vector<String> lines;
    if (maxCharsPerLine <= 0) return lines;

    String remaining = text;
    while (remaining.length() > 0) {
        if (remaining.length() <= maxCharsPerLine) {
            lines.push_back(remaining);
            break;
        }
        // Find last space within maxCharsPerLine
        int splitPos = -1;
        for (int i = maxCharsPerLine - 1; i >= 0; i--) {
            if (remaining[i] == ' ' || remaining[i] == '-' || remaining[i] == '_') {
                splitPos = i;
                break;
            }
        }
        if (splitPos <= 0) {
            // No word boundary found, force split at max
            splitPos = maxCharsPerLine;
        }
        lines.push_back(remaining.substring(0, splitPos));
        remaining = remaining.substring(splitPos + 1);
    }
    return lines;
}

/***************************************************************************************
** Function name: displayRedStripe
** Description:   Display Red Stripe with information (supports multi-line text wrapping)
***************************************************************************************/
void displayRedStripe(const String &text, uint16_t fgcolor, uint16_t bgcolor) {
    // detect if not running in interactive mode -> show nothing onscreen and return immediately
    // if (server || isSleeping || isScreenOff) return; // webui is running

    int size;
    if (fgcolor == bgcolor && fgcolor == TFT_WHITE) fgcolor = TFT_BLACK;

    // Calculate max chars per line based on font size
    int maxCharsFM = (tftWidth - 2 * BORDER_PAD_X) / (LW * FM);
    int maxCharsFP = (tftWidth - 2 * BORDER_PAD_X) / (LW * FP);

    // Determine if we need to wrap the text
    std::vector<String> wrappedLines;

    if (text.length() * LW * FM < (tftWidth - 2 * FM * LW)) {
        // Text fits with FM font
        size = FM;
        wrappedLines = wrapText(text, maxCharsFM);
    } else {
        // Text needs FP font or larger
        size = FP;
        wrappedLines = wrapText(text, maxCharsFP);
    }

    // Line pitch must fit the actual glyph height at this size, or wrapped lines overlap.
    int lineHeight = LH * size + 2;
    int boxHeight = wrappedLines.size() * lineHeight + 8;

    tft.drawPixel(0, 0, 0);
    tft.fillRoundRect(
        BORDER_PAD_X, tftHeight / 2 - boxHeight / 2, tftWidth - 2 * BORDER_PAD_X, boxHeight, 7, bgcolor
    );
    tft.setTextColor(fgcolor, bgcolor);
    tft.setTextSize(size);

    // Draw each line centered
    int startY = tftHeight / 2 - (wrappedLines.size() * lineHeight) / 2;
    for (size_t i = 0; i < wrappedLines.size(); i++) {
        tft.drawCentreString(wrappedLines[i], tftWidth / 2, startY + i * lineHeight);
    }
}

void drawButton(
    int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color, const char *text, bool inverted = false
) {
    if (inverted) {
        tft.fillRoundRect(x, y, w, h, 5, color);
    } else {
        tft.fillRoundRect(x, y, w, h, 5, TFT_BLACK);
        tft.drawRoundRect(x, y, w, h, 5, color);
    }
    tft.setTextColor(inverted ? TFT_BLACK : color);
    tft.drawString(text, x + w / 2, y + h);
}

int8_t displayMessage(
    const char *message, const char *leftButton, const char *centerButton, const char *rightButton,
    uint16_t color
) {

    uint8_t oldTextDatum = tft.getTextDatum();

    tft.setTextColor(color);
    tft.setTextSize(FM);
    tft.setTextDatum(TC_DATUM);

    // Handle newline characters in message
    String msg = String(message);
    int y = tftHeight / 2 - 20;
    int start = 0;
    int end = msg.indexOf('\n');

    while (end != -1) {
        tft.drawString(msg.substring(start, end), tftWidth / 2, y);
        y += FM * LH;
        start = end + 1;
        end = msg.indexOf('\n', start);
    }
    tft.drawString(msg.substring(start), tftWidth / 2, y);

    tft.setTextDatum(BC_DATUM);
    int16_t buttonHeight = LH * FM + 4;
    int16_t buttonY = tftHeight - buttonHeight - BORDER_OFFSET_BOTTOM;
    int16_t buttonWidth = tftWidth / 3 - BORDER_PAD_X;

    int8_t totalButtons = (leftButton ? 1 : 0) + (centerButton ? 1 : 0) + (rightButton ? 1 : 0);
    int8_t selected = 0; // Start at first available button
    bool redraw = true;

    while (true) {
        if (check(PrevPress) || check(EscPress)) {
            selected = (selected - 1 + totalButtons) % totalButtons; // Cycle backward
            redraw = true;
        }
        if (check(NextPress)) {
            selected = (selected + 1) % totalButtons; // Cycle forward
            redraw = true;
        }
        if (check(SelPress)) { break; }

        // Draw buttons with selection highlighting
        int8_t index = 0;

        if (redraw) {
            if (leftButton) {
                drawButton(
                    BORDER_OFFSET_FROM_SCREEN_EDGE,
                    buttonY,
                    buttonWidth,
                    buttonHeight,
                    color,
                    leftButton,
                    selected == index
                );
                index++;
            }

            if (centerButton) {
                drawButton(
                    tftWidth / 3 + BORDER_OFFSET_FROM_SCREEN_EDGE,
                    buttonY,
                    buttonWidth,
                    buttonHeight,
                    color,
                    centerButton,
                    selected == index
                );
                index++;
            }

            if (rightButton) {
                drawButton(
                    tftWidth * 2 / 3 + BORDER_OFFSET_FROM_SCREEN_EDGE,
                    buttonY,
                    buttonWidth,
                    buttonHeight,
                    color,
                    rightButton,
                    selected == index
                );
            }
            redraw = false;
        }

        delay(10);
    }

    tft.setTextDatum(oldTextDatum);

    return selected;
}

void displayError(const String &txt, bool waitKeyPress) {
    displayRedStripe(txt);
    Serial.println("ERR: " + txt);
#ifdef USE_DUMMY_TFT
    return;
#endif
    delay(200);
    while (waitKeyPress && !check(AnyKeyPress)) vTaskDelay(10 / portTICK_PERIOD_MS);
}

void displayWarning(const String &txt, bool waitKeyPress) {
    displayRedStripe(txt, TFT_BLACK, TFT_YELLOW);
    Serial.println("WARN: " + txt);
#ifdef USE_DUMMY_TFT
    return;
#endif
    delay(200);
    while (waitKeyPress && !check(AnyKeyPress)) vTaskDelay(10 / portTICK_PERIOD_MS);
}

void displayInfo(const String &txt, bool waitKeyPress) {
    displayRedStripe(txt, TFT_WHITE, TFT_BLUE);
    Serial.println("INFO: " + txt);
#ifdef USE_DUMMY_TFT
    return;
#endif
    delay(200);
    while (waitKeyPress && !check(AnyKeyPress)) vTaskDelay(10 / portTICK_PERIOD_MS);
}

void displaySuccess(const String &txt, bool waitKeyPress) {
    displayRedStripe(txt, TFT_WHITE, TFT_DARKGREEN);
    Serial.println("SUCCESS: " + txt);
#ifdef USE_DUMMY_TFT
    return;
#endif
    delay(200);
    while (waitKeyPress && !check(AnyKeyPress)) vTaskDelay(10 / portTICK_PERIOD_MS);
}

void displayTextLine(const String &txt, bool waitKeyPress) {
    displayRedStripe(txt, getComplementaryColor2(bruceConfig.priColor), bruceConfig.priColor);
    Serial.println("MESSAGE: " + txt);
#ifdef USE_DUMMY_TFT
    return;
#endif
    delay(200);
    while (waitKeyPress && !check(AnyKeyPress)) vTaskDelay(10 / portTICK_PERIOD_MS);
}

void setPadCursor(int16_t padx, int16_t pady) {
    for (int y = 0; y < pady; y++) tft.println();
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
}

void padprintf(int16_t padx, const char *format, ...) {
    char buffer[64];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.printf("%s", buffer);
}
void padprintf(const char *format, ...) {
    char buffer[64];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    tft.setCursor(BORDER_PAD_X, tft.getCursorY());
    tft.printf("%s", buffer);
}

void padprint(const String &s, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(s);
}
void padprint(const char str[], int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(str);
}
void padprint(char c, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(c);
}
void padprint(unsigned char b, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(b, base);
}
void padprint(int n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(n, base);
}
void padprint(unsigned int n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(n, base);
}
void padprint(long n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(n, base);
}
void padprint(unsigned long n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(n, base);
}
void padprint(long long n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(n, base);
}
void padprint(unsigned long long n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(n, base);
}
void padprint(double n, int digits, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.print(n, digits);
}

void padprintln(const String &s, int16_t padx) {
    if (s.isEmpty()) {
        tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
        tft.println(s);
        return;
    }

    String buff;
    size_t start = 0;
    int _maxCharsInLine = (tftWidth - (padx + 1) * BORDER_PAD_X) / (FP * LW);

    // automatically split into multiple lines
    while (!(buff = s.substring(start, start + _maxCharsInLine)).isEmpty()) {
        tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
        tft.println(buff);
        start += buff.length();
    }
}
void padprintln(const char str[], int16_t padx) {
    if (strcmp(str, "") == 0) {
        tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
        tft.println(str);
        return;
    }

    String buff;
    size_t start = 0;
    int _maxCharsInLine = (tftWidth - (padx + 1) * BORDER_PAD_X) / (FP * LW);

    // automatically split into multiple lines
    while (!(buff = String(str).substring(start, start + _maxCharsInLine)).isEmpty()) {
        tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
        tft.println(buff);
        start += buff.length();
    }
}
void padprintln(char c, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.println(c);
}
void padprintln(unsigned char b, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.println(b, base);
}
void padprintln(int n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.println(n, base);
}
void padprintln(unsigned int n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.println(n, base);
}
void padprintln(long n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.println(n, base);
}
void padprintln(unsigned long n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.println(n, base);
}
void padprintln(long long n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.println(n, base);
}
void padprintln(unsigned long long n, int base, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.println(n, base);
}
void padprintln(double n, int digits, int16_t padx) {
    tft.setCursor(padx * BORDER_PAD_X, tft.getCursorY());
    tft.println(n, digits);
}

// Submenu marquee state, shared between drawSubmenu() (which computes it) and loopOptions()
// (which re-draws the selected row whenever the scroll offset is due to change).
static bool s_submenuMarqueeActive = false;  // selected label is too long and is scrolling
static uint32_t s_submenuMarqueeNextMs = 0;  // millis() at which the scroll offset next changes
static uint32_t s_submenuMarqueeStartMs = 0; // millis() when the current selection started
static int s_submenuMarqueeIndex = -1;       // selection the marquee timing belongs to
static int s_submenuViewFirst = -1;          // first visible row of the item list; -1 = not set up yet

#if defined(HAS_TOUCH)
static const int SUBMENU_MAX_ROWS = 16;
static int s_subRows = 0;                    // number of visible menu item rows
static int s_subFirst = 0;                   // option index shown in the first row
static int s_subCardX = 0, s_subCardW = 0;   // item column
static int s_subPitch = 1;                   // item height + gap
static int s_subRowY[SUBMENU_MAX_ROWS];      // top of each visible item row
static int s_subUpRow = 0, s_subDownRow = 0; // first row after a page up / page down
// First visible row needed by touch scrolling; -1 = automatic (keep the selected item visible).
// Scrolling moves whole rows only, so items are never clipped and nothing extra needs repainting.
static int s_subScrollRow = -1;
// Touch devices open submenus with nothing selected, a tap picks and activates an item in one step.
// A button/footer press shows the selection again so it can be moved and activated as usual.
static bool s_subHideSelection = false;
// The close button and touch footer are static and drawn once when the menu opens.
static bool s_submenuChromeDrawn = false;
#endif

/*********************************************************************
**  Function: loopOptions
**  Where you choose among the options in menu
**********************************************************************/
int loopOptions(
    std::vector<Option> &options, uint8_t menuType, const char *subText, int index, bool interpreter,
    bool letterShortcuts, uint16_t pageJumpSize, bool border, bool compact
) {
    if (options.empty()) return -1;
    // Submenus and regular (non-compact) menus use the menu from drawSubmenu()
    // Compact menus and the main menu keep the plain drawOptions().
    const bool itemList = menuType == MENU_TYPE_SUBMENU || (menuType == MENU_TYPE_REGULAR && !compact);

    // Tap an item to select it, tap it again to enter it (see the tap handling below).
    bool useTapToSelect = menuType == MENU_TYPE_REGULAR || menuType == MENU_TYPE_SUBMENU ||
                          (bruceConfig.mainMenuStyle == MAIN_MENU_GRID && menuType == MENU_TYPE_MAIN);
    bool prevTouchZoneOutsideFooterEnabled = touchZoneOutsideFooterEnabled;
    if (itemList) {
        useTapToSelect = false;
#if defined(HAS_TOUCH)
        touchZoneOutsideFooterEnabled = false;
#else
        touchZoneOutsideFooterEnabled = true;
#endif
    } else if (menuType == MENU_TYPE_MAIN && !useTapToSelect) {
        touchZoneOutsideFooterEnabled = true;
    }

    // E-paper: partial refreshes leave ghosts of the previous screen behind. Entering (or
    // coming back to) the main menu or a submenu repaints the whole glass once instead;
    // the screen itself is cleared by drawMainBorder() below. No-op on other displays.
    if (menuType == MENU_TYPE_MAIN || menuType == MENU_TYPE_SUBMENU) epaperRequestFullRefresh();

    if (useTapToSelect) touchZoneOutsideFooterEnabled = false;

    auto findFirstEnabled = [&]() -> int {
        for (size_t i = 0; i < options.size(); i++) {
            if (options[i].enabled) return static_cast<int>(i);
        }
        return -1;
    };

    auto findNextEnabled = [&](int start, int step) -> int {
        if (options.empty()) return -1;
        int size = static_cast<int>(options.size());
        int idx = start;
        for (int i = 0; i < size; i++) {
            idx = (idx + step + size) % size;
            if (options[idx].enabled) return idx;
        }
        return -1;
    };

    if (index < 0 || index >= static_cast<int>(options.size())) index = 0;
    if (!options[index].enabled) {
        int firstEnabled = findFirstEnabled();
        if (firstEnabled < 0) {
            touchZoneOutsideFooterEnabled = prevTouchZoneOutsideFooterEnabled;
            return -1;
        }
        index = firstEnabled;
    }

    Opt_Coord coord;
    bool redraw = true;
    bool exit = false;
    int menuSize = options.size();
    int devModeCounter = 0;
    static unsigned long _clock_bat_timer = millis();
    if (options.size() > MAX_MENU_SIZE) { menuSize = MAX_MENU_SIZE; }
    if (index > 0 && !compact) {
        if (border)
            tft.fillRoundRect(
                tftWidth * 0.10,
                tftHeight / 2 - menuSize * (FM * 8 + 4) / 2 - 5,
                tftWidth * 0.8,
                (FM * 8 + 4) * menuSize + 10,
                5,
                bruceConfig.bgColor
            );
        else
            tft.fillRoundRect(
                BORDER_OFFSET_FROM_SCREEN_EDGE,
                BORDER_OFFSET_FROM_SCREEN_EDGE,
                tftWidth - 2 * BORDER_OFFSET_FROM_SCREEN_EDGE,
                tftHeight - BORDER_OFFSET_FROM_SCREEN_EDGE - BORDER_OFFSET_BOTTOM,
                5,
                bruceConfig.bgColor
            );
    }
    if (index >= options.size()) index = 0;
    bool firstRender = true;
    bool tapActivate = false; // A touch tap on an item, activate it like pressing Enter/SEL
    unsigned long menuOpenTs =
        0; // timestamp when this menu was first rendered (per-invocation, not shared across nested menus)
#if defined(HAS_TOUCH)
    bool showEscButton = useTapToSelect && menuType == MENU_TYPE_REGULAR;
    int subPrevIndex = -1;         // selection at the last redraw (detects selection changes made by buttons)
    s_subScrollRow = -1;           // start with the view following the selection
    s_subHideSelection = itemList; // touch: nothing is selected until a button press moves the selection

    enum class TouchTargetKind : uint8_t {
        None,
        FooterPrev,
        FooterSel,
        FooterNext,
        Close,
        PageUp,
        PageDown,
        GridPage,
        CarouselZone,
        Option
    };
    struct TouchTarget {
        TouchTargetKind kind = TouchTargetKind::None;
        int index = -1;
        int x = 0, y = 0, w = 0, h = 0;
        bool valid = false;
    };
    TouchTarget touchTarget;
    int touchPressZone = -1;

    auto footerButtonRect = [](int button, int &x, int &y, int &w, int &h) {
        const int third = tftWidth / 3;
        const int gap = 2;
        x = button == 0 ? BORDER_OFFSET_FROM_SCREEN_EDGE : button * third + gap;
        const int right = button == 2 ? tftWidth - BORDER_OFFSET_FROM_SCREEN_EDGE
                                      : (button + 1) * third - gap;
        y = tftHeight - 1;
        w = right - x;
        h = TOUCH_FOOTER_HEIGHT;
    };

    auto touchZoneAt = [](int tx, int ty) {
        const int thirdX = tftWidth / 3;
        const int thirdY = tftHeight / 3;
        if (ty > tftHeight) {
            if (tx > 0 && tx < thirdX) return 0;
            if (tx > thirdX && tx < 2 * thirdX) return 1;
            if (tx > 2 * thirdX && tx < 3 * thirdX) return 2;
            return -1;
        }
        if (tx > 0 && tx < thirdX) return 3;
        if (tx > thirdX && tx < 2 * thirdX) {
            if (ty < thirdY) return 4;
            if (ty > thirdY && ty < 2 * thirdY) return 1;
            if (ty > 2 * thirdY && ty < 3 * thirdY) return 5;
        }
        if (tx > 2 * thirdX && tx < 3 * thirdX) {
            if (ty < thirdY) return 6;
            if (ty > thirdY) return 2;
        }
        return -1;
    };

    auto drawTouchTarget = [&](const TouchTarget &target, bool pressed) {
        if (!target.valid) return;
        switch (target.kind) {
            case TouchTargetKind::FooterPrev: TouchFooter(bruceConfig.priColor, pressed ? 0 : -1); break;
            case TouchTargetKind::FooterSel: TouchFooter(bruceConfig.priColor, pressed ? 1 : -1); break;
            case TouchTargetKind::FooterNext: TouchFooter(bruceConfig.priColor, pressed ? 2 : -1); break;
            case TouchTargetKind::Close: drawCloseButton(pressed); break;
            case TouchTargetKind::PageUp:
            case TouchTargetKind::PageDown: {
                const bool up = target.kind == TouchTargetKind::PageUp;
                const int x = up ? s_pageUpX : s_pageDownX;
                const int y = up ? s_pageUpY : s_pageDownY;
                const int w = up ? s_pageUpW : s_pageDownW;
                const int h = up ? s_pageUpH : s_pageDownH;
                if (itemList) {
                    drawPageButton(x + 2, y, w - 2, h - 2, up, true, pressed);
                } else {
                    tft.fillRect(
                        x + 2,
                        y,
                        w - 4,
                        h,
                        pressed ? pressedButtonColor(bruceConfig.bgColor) : bruceConfig.bgColor
                    );
                    uint16_t textColor = getColorVariation(bruceConfig.priColor);
#if defined(E_PAPER_DISPLAY)
                    if (pressed) textColor = bruceConfig.bgColor;
#endif
                    tft.setTextColor(
                        textColor, pressed ? pressedButtonColor(bruceConfig.bgColor) : bruceConfig.bgColor
                    );
                    tft.drawCentreString(up ? "-- Page Up --" : "-- Page Down --", x + w / 2, y + 4, 1);
                }
                break;
            }
            case TouchTargetKind::GridPage:
                mainMenu.drawGridPagePressed(target.y, pressed);
                break;
            case TouchTargetKind::CarouselZone: {
                const int height = min(target.h, tftHeight - 1 - target.y);
                if (height > 0) {
                    tft.fillRect(
                        target.x,
                        target.y,
                        target.w,
                        height,
                        pressed ? pressedButtonColor(bruceConfig.bgColor) : bruceConfig.bgColor
                    );
                }
                if (!pressed) {
                    if (options[index].hover) options[index].hover(options[index].hoverPointer, true);
                }
                break;
            }
            case TouchTargetKind::Option:
                if (menuType == MENU_TYPE_MAIN && mainMenuGridColumns > 0)
                    mainMenu.drawGridPressed(target.index, pressed);
                else if (itemList)
                    drawSubmenu(index, options, subText, true, target.index, pressed);
                else
                    coord = drawOptions(
                        index,
                        options,
                        bruceConfig.priColor,
                        bruceConfig.secColor,
                        bruceConfig.bgColor,
                        false,
                        border,
                        compact,
                        pressed ? target.index : -1,
                        target.index
                    );
                break;
            case TouchTargetKind::None: break;
        }
    };

    auto resolveTouchTarget = [&](int tx, int ty) {
        TouchTarget target;
        int x, y, w, h;
        for (int button = 0; button < 3; button++) {
            footerButtonRect(button, x, y, w, h);
            if (!inRect(tx, ty, x, y, w, h)) continue;
            target.kind = button == 0   ? TouchTargetKind::FooterPrev
                         : button == 1 ? TouchTargetKind::FooterSel
                                       : TouchTargetKind::FooterNext;
            target.x = x;
            target.y = y;
            target.w = w;
            target.h = h;
            target.valid = true;
            return target;
        }

        if (menuType == MENU_TYPE_MAIN && mainMenuGridColumns == 0 && ty <= tftHeight) {
            const int zone = touchZoneAt(tx, ty);
            if (zone < 0) return target;
            const int thirdX = tftWidth / 3;
            const int thirdY = tftHeight / 3;
            target.kind = TouchTargetKind::CarouselZone;
            target.index = zone;
            target.x = tx < thirdX ? 1 : (tx < 2 * thirdX ? thirdX + 1 : 2 * thirdX + 1);
            target.w = thirdX - 1;
            target.y = 0;
            target.h = tftHeight + 1;
            if (tx > thirdX && tx < 2 * thirdX) {
                target.y = zone == 4 ? 0 : (zone == 1 ? thirdY + 1 : 2 * thirdY + 1);
                target.h = thirdY - (zone == 4 ? 0 : 1);
            } else if (tx > 2 * thirdX) {
                target.y = zone == 6 ? 0 : thirdY + 1;
                target.h = zone == 6 ? thirdY : tftHeight - thirdY;
            }
            target.valid = true;
            return target;
        }

        if ((itemList || showEscButton) &&
            inRect(tx, ty, CLOSE_BTN_X, CLOSE_BTN_Y, CLOSE_BTN_W, CLOSE_BTN_H)) {
            target.kind = TouchTargetKind::Close;
            target.x = CLOSE_BTN_X;
            target.y = CLOSE_BTN_Y;
            target.w = CLOSE_BTN_W;
            target.h = CLOSE_BTN_H;
            target.valid = true;
            return target;
        }

        if (s_pageUpVisible && inRect(tx, ty, s_pageUpX, s_pageUpY, s_pageUpW, s_pageUpH)) {
            target.kind = TouchTargetKind::PageUp;
            target.index = itemList ? s_subUpRow : s_pageUpTargetIndex;
            target.x = s_pageUpX;
            target.y = s_pageUpY;
            target.w = s_pageUpW;
            target.h = s_pageUpH;
            target.valid = true;
            return target;
        }
        if (s_pageDownVisible &&
            inRect(tx, ty, s_pageDownX, s_pageDownY, s_pageDownW, s_pageDownH)) {
            target.kind = TouchTargetKind::PageDown;
            target.index = itemList ? s_subDownRow : s_pageDownTargetIndex;
            target.x = s_pageDownX;
            target.y = s_pageDownY;
            target.w = s_pageDownW;
            target.h = s_pageDownH;
            target.valid = true;
            return target;
        }

        if (useTapToSelect && menuType == MENU_TYPE_MAIN && mainMenuGridColumns > 0 && gridPageTapHandler) {
            int newIndex;
            if (gridPageTapHandler(tx, ty, index, newIndex)) {
                target.kind = TouchTargetKind::GridPage;
                target.index = newIndex;
                target.y = ty;
                target.valid = true;
                return target;
            }
        }

        if (itemList || useTapToSelect) {
            for (size_t i = 0; i < options.size(); i++) {
                if (!options[i].enabled || !options[i].contain(tx, ty)) continue;
                target.kind = TouchTargetKind::Option;
                target.index = static_cast<int>(i);
                target.x = options[i].x;
                target.y = options[i].y;
                target.w = options[i].w;
                target.h = options[i].h;
                target.valid = true;
                break;
            }
        }
        return target;
    };

    auto releasedInsideTarget = [&](const TouchTarget &target, int tx, int ty) {
        if (!target.valid) return false;
        if (target.kind == TouchTargetKind::GridPage) {
            int newIndex;
            if (!gridPageTapHandler || !gridPageTapHandler(tx, ty, index, newIndex)) return false;
            return newIndex == target.index;
        }
        return inRect(tx, ty, target.x, target.y, target.w, target.h);
    };
#endif
    if (!compact) drawMainBorder();
    while (1) {
        // Check for shutdown before drawing menu to avoid drawing a black bar on the screen
        if (exit) break;
        if (menuType == MENU_TYPE_MAIN) {
            checkReboot();
            if (devModeCounter >= 5 && !bruceConfig.devMode) {
                bruceConfig.setDevMode(true);
                displayInfo("Dev Mode Enabled", true);
            }
            if (millis() - _clock_bat_timer > 30000) {
                _clock_bat_timer = millis();
                drawStatusBar(); // update clock and battery status each 30s
            }
        }

        if (redraw) {
            menuOptionType = menuType; // updates menutype to the remote controller
            menuOptionLabel = subText;
            // update the hovered
            for (auto &opt : options) opt.hovered = false;
            options[index].hovered = true;

            bool renderedByLambda = false;
            if (options[index].hover)
                renderedByLambda = options[index].hover(options[index].hoverPointer, true);

            if (!renderedByLambda) {
                if (itemList) {
                    if (firstRender) {
                        s_submenuMarqueeIndex = -1; // restart marquee for a freshly opened menu
                        s_submenuViewFirst = -1;    // and place the view again
#if defined(HAS_TOUCH)
                        s_submenuChromeDrawn =
                            false; // the screen was cleared: draw close button/footer again
#endif
                    }
#if defined(HAS_TOUCH)
                    if (index != subPrevIndex) {
                        if (subPrevIndex >=
                            0) { // buttons/encoder/footer moved the selection: show it and its row
                            s_subHideSelection = false;
                            s_subScrollRow = -1;
                        }
                        subPrevIndex = index;
                    }
#endif
                    drawSubmenu(index, options, subText);
                } else
                    coord = drawOptions(
                        index,
                        options,
                        bruceConfig.priColor,
                        bruceConfig.secColor,
                        bruceConfig.bgColor,
                        firstRender,
                        border,
                        compact
                    );
            }
            if (firstRender) menuOpenTs = millis();
            firstRender = false;
            redraw = false;
#if defined(HAS_TOUCH)
            if (touchTarget.valid) drawTouchTarget(touchTarget, true);
#endif
        }

        // Submenu marquee: the selected label scrolls over time, so repaint just that item
        // each time the scroll offset is due to change (no full-screen redraw / flicker).
        if (itemList && !redraw && s_submenuMarqueeActive &&
#if defined(HAS_TOUCH)
            !touchTarget.valid &&
#endif
            static_cast<int32_t>(millis() - s_submenuMarqueeNextMs) >= 0) {
            drawSubmenu(index, options, subText, true);
        }

#if defined(HAS_TOUCH)
        BruceTouchPoint touchEvent;
        hal_touch_consume_event(touchEvent);
        if (touchEvent.pressed) {
            touchTarget = resolveTouchTarget(touchEvent.x, touchEvent.y);
            touchPressZone = touchZoneAt(touchEvent.x, touchEvent.y);
            touchActionOwnedByUI = true;
            if (touchTarget.valid) {
                drawTouchTarget(touchTarget, true);
            }
        }
        if (touchEvent.released) {
            const bool activate = releasedInsideTarget(touchTarget, touchEvent.x, touchEvent.y);
            if (touchTarget.valid) drawTouchTarget(touchTarget, false);
            const TouchTarget releasedTarget = touchTarget;
            const bool sameLegacyZone =
                !releasedTarget.valid &&
                touchPressZone >= 0 &&
                touchZoneAt(touchEvent.x, touchEvent.y) == touchPressZone;
            touchTarget = {};
            touchActionOwnedByUI = false;
            touchPressZone = -1;

            if (sameLegacyZone) {
                touchHeatMap(touchEvent);
            } else if (activate) {
                switch (releasedTarget.kind) {
                    case TouchTargetKind::FooterPrev: PrevPress = true; break;
                    case TouchTargetKind::FooterSel: SelPress = true; break;
                    case TouchTargetKind::FooterNext: NextPress = true; break;
                    case TouchTargetKind::Close: EscPress = true; break;
                    case TouchTargetKind::PageUp:
                    case TouchTargetKind::PageDown:
                        if (itemList) s_subScrollRow = releasedTarget.index;
                        else index = releasedTarget.index;
                        redraw = true;
                        break;
                    case TouchTargetKind::GridPage:
                        index = releasedTarget.index;
                        redraw = true;
                        break;
                    case TouchTargetKind::CarouselZone: touchHeatMap(touchEvent); break;
                    case TouchTargetKind::Option:
                        if (itemList) {
                            index = releasedTarget.index;
                            tapActivate = true;
                        } else if (releasedTarget.index == index) {
                            SelPress = true;
                        } else {
                            index = releasedTarget.index;
                            redraw = true;
                        }
                        break;
                    case TouchTargetKind::None: break;
                }
            }
        }
#endif

        // handleSerialCommands(); // always use serial task for it
#ifdef HAS_KEYBOARD
        if (menuType == MENU_TYPE_MAIN && checkShortcutPress()) break;

        if (letterShortcuts) {
            char pressed_letter = checkLetterShortcutPress();
            if (pressed_letter > 0) {
                char pl = tolower(pressed_letter);
                int size = static_cast<int>(options.size());
                // start right after the current item so repeated presses cycle through duplicates
                int start = (tolower(options[index].label.c_str()[0]) == pl) ? index + 1 : 0;
                for (int i = 0; i < size; i++) {
                    int idx = (start + i) % size;
                    if (options[idx].enabled && tolower(options[idx].label.c_str()[0]) == pl) {
                        index = idx;
                        redraw = true;
                        break;
                    }
                }
            }
        }
#endif

        if (pageJumpSize > 0) {
            if (check(NextPagePress)) {
                index += pageJumpSize;
                if (index >= static_cast<int>(options.size())) index = static_cast<int>(options.size()) - 1;
                redraw = true;
            }
            if (check(PrevPagePress)) {
                index -= pageJumpSize;
                if (index < 0) index = 0;
                redraw = true;
            }
        }

        if (menuType == MENU_TYPE_REGULAR && !itemList) {
            String txt = options[index].label;
            displayScrollingText(txt, coord, true);
        }
#ifdef HAS_3_BUTTONS
        if (EscPress && PrevPress) EscPress = false;
#endif
        if (menuType != MENU_TYPE_MAIN && check(EscPress)) {
            index = -1;
            break;
        }
        if (menuType == MENU_TYPE_MAIN && mainMenuGridColumns > 1 &&
            mainMenuGridColumns < static_cast<int>(options.size())) {
            int rowStep = 0;
            if (check(UpPress)) rowStep = -1;
            else if (check(DownPress)) rowStep = 1;

            if (rowStep != 0) {
                int size = static_cast<int>(options.size());
                int cols = mainMenuGridColumns;
                int rows = (size + cols - 1) / cols;
                int col = index % cols;
                int row = index / cols + rowStep;

                if (row < 0) row = rows - 1;
                else if (row >= rows) row = 0;

                int idx = row * cols + col;
                if (idx >= size) idx = size - 1; // the last row can be shorter than the others
                if (options[idx].enabled) index = idx;

                devModeCounter = 0;
                redraw = true;
            }
        }

#if defined(HAS_TOUCH)
        // Nothing is highlighted yet on touch devices, the first Prev/Next/Up/Down press only shows the
        // selection (on the item the menu opened with), so the press that moved it away from the first item
        // is not wasted.
        if (itemList && s_subHideSelection && (PrevPress || NextPress || UpPress || DownPress)) {
            check(PrevPress);
            check(NextPress);
            check(UpPress);
            check(DownPress);
            s_subHideSelection = false;
            s_subScrollRow = -1;
            redraw = true;
        }
#endif
#ifdef HAS_ENCODER
        int32_t rotarySteps = drainRotarySteps();
        if (rotarySteps != 0) {
            check(PrevPress);
            check(NextPress);
            check(UpPress);
            check(DownPress);
            devModeCounter = 0;
            while (rotarySteps > 0) {
                int prevEnabled = findNextEnabled(index, -1);
                if (prevEnabled < 0) break;
                index = prevEnabled;
                rotarySteps--;
                redraw = true;
            }
            while (rotarySteps < 0) {
                int nextEnabled = findNextEnabled(index, +1);
                if (nextEnabled < 0) break;
                if (!bruceConfig.devMode && nextEnabled <= index) devModeCounter++;
                index = nextEnabled;
                rotarySteps++;
                redraw = true;
            }
            vTaskDelay(4 / portTICK_PERIOD_MS);
            PrevPress = false;
            NextPress = false;
            UpPress = false;
            DownPress = false;
        } else
#endif
        {
            if (PrevPress || check(UpPress)) {
                devModeCounter = 0;
#ifdef HAS_KEYBOARD
                check(PrevPress);
                int prevEnabled = findNextEnabled(index, -1);
                if (prevEnabled >= 0) index = prevEnabled;
                redraw = true;
#else
                long _tmp = millis();
#ifndef HAS_ENCODER // T-Embed doesn't need it
                LongPress = true;
                while (PrevPress && menuType != MENU_TYPE_MAIN) {
                    if (millis() - _tmp > 200)
                        tft.drawArc(
                            tftWidth / 2,
                            tftHeight / 2,
                            25,
                            15,
                            0,
                            360 * (millis() - (_tmp + 200)) / 500,
                            getColorVariation(bruceConfig.priColor),
                            bruceConfig.bgColor
                        );
                    vTaskDelay(10 / portTICK_RATE_MS);
                }
                tft.drawArc(
                    tftWidth / 2, tftHeight / 2, 25, 15, 0, 360, bruceConfig.bgColor, bruceConfig.bgColor
                );
                LongPress = false;
#endif
                if (millis() - _tmp > 700) { // longpress detected to exit
                    index = -1;
                    break;
                } else {
                    check(PrevPress);
                    int prevEnabled = findNextEnabled(index, -1);
                    if (prevEnabled >= 0) index = prevEnabled;
                    redraw = true;
                }
#endif
            }
            /* DW Btn to next item */
            if (check(NextPress) || check(DownPress)) {
                int nextEnabled = findNextEnabled(index, +1);
                if (nextEnabled >= 0) {
                    if (!bruceConfig.devMode && nextEnabled <= index) devModeCounter++;
                    index = nextEnabled;
                }
                redraw = true;
            }
            vTaskDelay(10 / portTICK_PERIOD_MS);
        }

        /* Select and run function
        forceMenuOption is set by a SerialCommand to force a selection within the menu
        */
        // Prevent immediate selection if the SEL button was already being held when the menu opened.
        // Allow a short grace period for the user to release the button first.
        static const unsigned long MENU_SELECT_IGNORE_MS = 600; // ms to ignore SEL after menu opens

        if (forceMenuOption >= 0 || tapActivate ||
            (millis() - menuOpenTs > MENU_SELECT_IGNORE_MS && check(SelPress))) {
            tapActivate = false;
            uint16_t chosen = index;
            if (forceMenuOption >= 0) {
                chosen = forceMenuOption;
                forceMenuOption = -1; // reset SerialCommand navigation option
                Serial.print("Forcely ");
            }
            if (chosen >= options.size() || !options[chosen].enabled) continue;
            Serial.println("Selected: " + String(options[chosen].label));
            auto op = options[chosen].operation;
            if (op) op();
            break;
        }
        // interpreter_start -> running the interpreter
        // interpreter -> loopOptions helper inside the Javascript
        if (interpreter_state > 0 && !interpreter) { break; }
    }

    RotaryNetSteps = 0; // reset rotary steps to avoid unexpected jumps in the next menu
#if defined(HAS_TOUCH)
    s_pageUpVisible = false;
    s_pageDownVisible = false;
    s_subScrollRow = -1;
    s_subHideSelection = false;
    touchActionOwnedByUI = false;
#endif
    touchZoneOutsideFooterEnabled = prevTouchZoneOutsideFooterEnabled;
    return index;
}

/***************************************************************************************
** Function name: progressHandler
** Description:   Função para manipular o progresso da atualização
** Dependencia: prog_handler =>>    0 - Flash, 1 - LittleFS
***************************************************************************************/
void progressHandler(int progress, size_t total, const String &message) {
    int barHeight = LH * FP + 5;
    int barY = tftHeight - barHeight - BORDER_PAD_Y;
    int barWidth = map(progress, 0, total, 0, tftWidth - 4 * BORDER_PAD_X);
    if (barWidth < 3) {
        tft.fillRect(
            BORDER_OFFSET_FROM_SCREEN_EDGE + 1,
            STATUS_BAR_HEIGHT - 3,
            tftWidth - 2 * (BORDER_OFFSET_FROM_SCREEN_EDGE + 1),
            tftHeight - STATUS_BAR_HEIGHT - BORDER_OFFSET_BOTTOM,
            bruceConfig.bgColor
        );
        tft.drawRect(
            2 * BORDER_PAD_X, barY - 2, tftWidth - 4 * BORDER_PAD_X, barHeight + 4, bruceConfig.priColor
        );
        displayRedStripe(message, TFT_WHITE, bruceConfig.priColor);
    }
    tft.fillRect(2 * BORDER_PAD_X, barY, barWidth, barHeight, bruceConfig.priColor);
}

/***************************************************************************************
** Function name: drawOptions
** Description:   Função para desenhar e mostrar as opçoes de contexto
***************************************************************************************/
Opt_Coord drawOptions(
    int index, std::vector<Option> &options, uint16_t fgcolor, uint16_t selcolor, uint16_t bgcolor,
    bool firstRender, bool border, bool compact, int pressedIndex, int repaintIndex
) {
    static int last_index = 0;
    static int last_init = -1;

    Opt_Coord coord;

    // Regular menus use the same item list as submenus (gradient rows, marquee, touch scrolling, page
    // buttons). Only compact context menus keep the plain text list below.
    if (!compact) {
        if (firstRender) {
            s_submenuViewFirst = -1;
#if defined(HAS_TOUCH)
            s_submenuChromeDrawn = false;
#endif
        }
        drawSubmenu(index, options, "", false);
        return coord;
    }

    int rowHeightPx = FM * LH + 4;
    int32_t margin = 10; // matches Launcher's tftHeight-20 (10px top+bottom) for both border states
    int fitRows = (tftHeight - 2 * margin) / rowHeightPx;
    // Compact context menus sit over their caller's screen; keep them small
    // even when there are many actions. The existing paging handles the rest.
    if (compact && fitRows > 5) fitRows = 5;
    if (fitRows < 1) fitRows = 1;

    int arraySize = static_cast<int>(options.size());
    bool needsPaging = arraySize > fitRows;
#if defined(HAS_TOUCH)
    bool touchPaging = needsPaging;
#else
    bool touchPaging = false;
#endif

    struct SubmenuPage {
        int start;
        int count;
        bool pageUp;
        bool pageDown;
    };
    std::vector<SubmenuPage> pages;
    int maxRowsAcrossPages = 0;
    if (needsPaging) {
        int remaining = arraySize;
        int pageStart = 0;
        while (remaining > 0) {
            bool hasUp = touchPaging && !pages.empty();
            int maxOptions = fitRows - (hasUp ? 1 : 0);
            if (maxOptions < 1) maxOptions = 1;
            int count = remaining < maxOptions ? remaining : maxOptions;
            bool hasDown = false;
            if (touchPaging) {
                hasDown = remaining > count;
                if (hasDown) {
                    int maxWithDown = fitRows - (hasUp ? 1 : 0) - 1;
                    if (maxWithDown < 1) maxWithDown = 1;
                    count = count < maxWithDown ? count : maxWithDown;
                    if (count >= remaining) hasDown = false;
                }
            }
            pages.push_back({pageStart, count, hasUp, hasDown});
            int rowsForThisPage = count + (hasUp ? 1 : 0) + (hasDown ? 1 : 0);
            if (rowsForThisPage > maxRowsAcrossPages) maxRowsAcrossPages = rowsForThisPage;
            pageStart += count;
            remaining -= count;
        }
    }
    if (pages.empty()) pages.push_back({0, arraySize < fitRows ? arraySize : fitRows, false, false});

    int currentPage = 0;
    for (size_t p = 0; p < pages.size(); ++p) {
        currentPage = static_cast<int>(p);
        if (index >= pages[p].start && index < pages[p].start + pages[p].count) break;
    }
    int init = pages[currentPage].start;
    int menuSize = pages[currentPage].count;
    if (menuSize < 1) menuSize = 1;
    bool showPageUp = pages[currentPage].pageUp;
    bool showPageDown = pages[currentPage].pageDown;

#if defined(HAS_TOUCH)
    s_pageUpVisible = false;
    s_pageDownVisible = false;
    if (showPageUp) s_pageUpTargetIndex = pages[currentPage - 1].start;
    if (showPageDown) s_pageDownTargetIndex = pages[currentPage + 1].start;
#endif

    int totalRows = needsPaging ? maxRowsAcrossPages : menuSize;
    if (totalRows < 1) totalRows = 1;
    int32_t boxX = border ? tftWidth * 0.10 : BORDER_OFFSET_FROM_SCREEN_EDGE;
    int32_t boxW = border ? tftWidth * 0.8 : tftWidth - 2 * BORDER_OFFSET_FROM_SCREEN_EDGE;
    int32_t contentTopY = border ? tftHeight / 2 - totalRows * rowHeightPx / 2 : margin;
    int32_t boxTopY = border ? contentTopY - BORDER_OFFSET_FROM_SCREEN_EDGE : BORDER_OFFSET_FROM_SCREEN_EDGE;
    int32_t boxH = border ? rowHeightPx * totalRows + 10
                          : tftHeight - BORDER_OFFSET_FROM_SCREEN_EDGE - BORDER_OFFSET_BOTTOM;

    // Uncomment to update the statusBar (causes flickering)
    // drawStatusBar();

    tft.drawPixel(0, 0, bruceConfig.bgColor);
    if (firstRender) {
        tft.fillRoundRect(boxX, boxTopY, boxW, boxH, 5, bgcolor);
        tft.drawRoundRect(boxX, boxTopY, boxW, boxH, 5, fgcolor);
    } else if (init != last_init) {
        tft.fillRect(boxX + 2, contentTopY, boxW - 4, totalRows * rowHeightPx, bgcolor);
    }
    last_init = init;
    tft.setTextColor(fgcolor, bgcolor);
    tft.setTextSize(FM);
    tft.setCursor(boxX + BORDER_OFFSET_FROM_SCREEN_EDGE, contentTopY);

    int i = 0;
    int cont = 1;

    // check if cycling from last item to first
    if (abs(index - last_index) >= menuSize) {
        if (index > last_index) last_index = init; // from first to last
        else last_index = menuSize - 1;            // from last to first
    }

    // Scrolled-out items keep a stale tap rect otherwise; clear before repopulating the visible ones.
    for (auto &opt : options) {
        opt.w = 0;
        opt.h = 0;
    }

#if defined(HAS_TOUCH)
    if (showPageUp) {
        int16_t cursorY = tft.getCursorY();
        tft.fillRect(boxX + 2, cursorY, boxW - 4, FM * LH + 4, bgcolor);
        tft.setTextColor(getColorVariation(fgcolor), bgcolor);
        tft.drawCentreString("-- Page Up --", boxX + boxW / 2, cursorY + 4, 1);
        s_pageUpVisible = true;
        s_pageUpX = boxX;
        s_pageUpY = cursorY;
        s_pageUpW = boxW;
        s_pageUpH = FM * LH + 4;
        tft.setCursor(boxX + BORDER_OFFSET_FROM_SCREEN_EDGE, cursorY + FM * LH + 4);
        tft.setTextColor(fgcolor, bgcolor);
    }
#endif

    cont = 1;
    for (i = 0; i < options.size(); i++) {
        if (i >= init) {
            int16_t cursorY = tft.getCursorY();
            options[i].x = boxX;
            options[i].y = cursorY;
            options[i].w = boxW;
            options[i].h = FM * LH + 4;
            // Erase previously highlited element,
            if (i == last_index || i == repaintIndex || i == pressedIndex) {
                tft.fillRoundRect(boxX + 2, cursorY + 2, boxW - 4, FM * LH + 2, 3, bruceConfig.bgColor);
            }
            if (i == index || i == pressedIndex) {
                uint16_t highlightColor = options[i].hasColor ? options[i].color : bruceConfig.priColor;
#if defined(E_PAPER_DISPLAY)
                if (i == pressedIndex) highlightColor = i == index ? bgcolor : fgcolor;
#else
                if (i == pressedIndex) highlightColor = pressedButtonColor(highlightColor);
#endif
                tft.fillRoundRect(boxX + 2, cursorY + 2, boxW - 4, FM * LH + 2, 3, highlightColor);
            }

            if (options[i].selected) tft.setTextColor(selcolor, bgcolor); // if selected, change Text color
            else if (options[i].hasColor) tft.setTextColor(options[i].color, bgcolor);
            else tft.setTextColor(fgcolor, bgcolor);
            if (!options[i].enabled) tft.setTextColor(TFT_DARKGREY, bgcolor);

            String text = "";
            if (i == index) {
                text += ">";
                coord.x = boxX + BORDER_OFFSET_FROM_SCREEN_EDGE + FM * LW;
                coord.y = tft.getCursorY() + 4;
                coord.size = (boxW - 10) / (LW * FM) - 1;
                coord.fgcolor = options[i].hasColor ? options[i].color : fgcolor;
                coord.bgcolor = bgcolor;
            } else text += " ";
            text += String(options[i].label) + "                                                      ";
            tft.setCursor(boxX + BORDER_OFFSET_FROM_SCREEN_EDGE, tft.getCursorY() + 4);

            // Draw text with appropriate colors for selection
            if (i == index || i == pressedIndex) {
                uint16_t highlightColor = options[i].hasColor ? options[i].color : bruceConfig.priColor;
#if defined(E_PAPER_DISPLAY)
                if (i == pressedIndex) highlightColor = i == index ? bgcolor : fgcolor;
                tft.setTextColor(i == pressedIndex && i == index ? fgcolor : bgcolor, highlightColor);
#else
                if (i == pressedIndex) highlightColor = pressedButtonColor(highlightColor);
                tft.setTextColor(bgcolor, highlightColor);
#endif
            }
            tft.println(text.substring(0, (boxW - 10) / (LW * FM) - 1));

            // Reset text color for next item
            tft.setTextColor(fgcolor, bgcolor);

            cont++;
        }
        if (cont > menuSize) break;
    }
#if defined(HAS_TOUCH)
    if (showPageDown) {
        int16_t cursorY = tft.getCursorY();
        tft.fillRect(boxX + 2, cursorY, boxW - 4, FM * LH + 4, bgcolor);
        tft.setTextColor(getColorVariation(fgcolor), bgcolor);
        tft.drawCentreString("-- Page Down --", boxX + boxW / 2, cursorY + 4, 1);
        s_pageDownVisible = true;
        s_pageDownX = boxX;
        s_pageDownY = cursorY;
        s_pageDownW = boxW;
        s_pageDownH = FM * LH + 4;
        tft.setTextColor(fgcolor, bgcolor);
    }
#endif
    int rowsDrawnThisPage = menuSize + (showPageUp ? 1 : 0) + (showPageDown ? 1 : 0);
    for (int r = rowsDrawnThisPage; r < totalRows; r++) {
        int16_t cursorY = tft.getCursorY();
        tft.fillRect(boxX + 2, cursorY, boxW - 4, rowHeightPx, bgcolor);
        tft.setCursor(boxX + BORDER_OFFSET_FROM_SCREEN_EDGE, cursorY + rowHeightPx);
    }
    // update history
    last_index = index;
#if defined(HAS_TOUCH)
    drawCloseButton();
    TouchFooter();
#endif
    return coord;
}

/***************************************************************************************
** Function name: drawSubmenu
** Description:   draw a modern styled submenu list.
***************************************************************************************/
void drawSubmenu(
    int index, std::vector<Option> &options, const char *title, bool partial, int repaintIndex, bool pressed
) {
    // partial = true: only repaint the selected item (used to animate the marquee without flicker).
#if defined(HAS_TOUCH)
    // The close button covers the battery. Redrawing the battery on every refresh would paint over it,
    // so it is only drawn with the first draw of a menu (before the close button goes on top).
    if (!partial) drawStatusBar(!s_submenuChromeDrawn);
#else
    if (!partial) drawStatusBar();
#endif

    const int menuSize = static_cast<int>(options.size());
    if (menuSize <= 0) return;
    if (index < 0 || index >= menuSize) index = 0;

    // Restart marquee timing when the selection changes.
    if (index != s_submenuMarqueeIndex) {
        s_submenuMarqueeIndex = index;
        s_submenuMarqueeStartMs = millis();
    }
    s_submenuMarqueeActive = false;

    // Vertical submenu list: left aligned, bordered items, gradient-like
    // backgrounds and a strong visual state for the currently selected item.
    // The gradient is rendered as several horizontal bands for compatibility
    // with TFT displays that do not provide a generic gradient primitive.
    // Spacing scales with the screen: unit is ~2 px on 128 px screens, 4 on 160, 6 on 240+. Every padding
    // below is a multiple of it so tiny, small and big screens keep the same proportions.
    const int unit = max(2, min(tftWidth, tftHeight) / 40);
    // Without a border (theme.border off, or HIDE_BORDER) the menu runs to the screen edge offset, lined up
    // with the touch footer buttons
    const bool hasBorder = BORDER_ENABLED;
    const int menuRowInset = hasBorder ? max(2, unit * 3 / 4) : 0; // gap between the border and the menu rows
    const int outerX = hasBorder ? BORDER_OFFSET_FROM_SCREEN_EDGE + 2 : BORDER_OFFSET_FROM_SCREEN_EDGE;
    const int outerW = tftWidth - 2 * outerX;
    const int itemMargin = outerX + menuRowInset; // distance from screen edge to menu item row (left/right)
    // Heading band: tighter on small screens (<= 170 px tall), and none at all when there is no title
    const bool hasTitle = title && title[0];
    const int titleY = STATUS_BAR_HEIGHT - max(0, 6 - unit);
    const int titleGap = max(1, unit - 1);
    int contentTop = titleY + max(2, unit / 2 + 1); // no title: just clear the status bar
    if (hasTitle) contentTop = titleY + LH * FP + titleGap;
#if defined(HAS_TOUCH)
    const int noBorderBottom = tftHeight - 5; // keep a gap above the footer buttons
#else
    const int noBorderBottom = tftHeight - BORDER_OFFSET_FROM_SCREEN_EDGE;
#endif
    const int contentBottom =
        hasBorder ? tftHeight - BORDER_OFFSET_BOTTOM - (itemMargin - BORDER_OFFSET_FROM_SCREEN_EDGE) : noBorderBottom;
    const int contentH = contentBottom - contentTop;

    // Always show at least 3 items
    // Preferred sizing first, if fewer than 3 fit, shrink gap, then row height, then text size.
#if !defined(HAS_TOUCH)
    const int minVisible = min(3, menuSize);
#endif
    const int textH = FM * LH;

    int itemGap = max(2, unit - 1);
#if defined(HAS_TOUCH)
    int itemH = (textH + 14) * 5 / 4; // touch - rows are 25% taller so they are easier to hit with a finger
#else
    int itemH = textH + 2 * unit + 2; // vertical padding per row scales with the screen
#endif
    int visibleItems = contentH / (itemH + itemGap);

#if defined(HAS_TOUCH)
    // Touch - rows never shrink below the finger-friendly height. If fewer than 3 fit, show fewer and scroll.
    visibleItems = (contentH + itemGap) / (itemH + itemGap); // n rows need n*itemH + (n-1)*gap
    if (visibleItems < 1) visibleItems = 1;
#else
    if (visibleItems < minVisible) {
        visibleItems = minVisible;
        itemGap = 3;
        itemH = (contentH - (visibleItems - 1) * itemGap) / visibleItems;
        if (itemH < textH + 4) { // still too tight: minimum gap
            itemGap = 1;
            itemH = (contentH - (visibleItems - 1) * itemGap) / visibleItems;
        }
    }
#endif
    // Final pass: gap stays fixed, rows grow so the list fills contentH exactly.
    itemH = (contentH + itemGap) / visibleItems - itemGap;

#if defined(HAS_TOUCH)
    // On Touch devices when the list overflows need to reserve space on the right for scroll arrows.
    const int arrowW = menuSize > visibleItems ? 34 : 0;
#else
    const int arrowW = 0;
#endif
    // A list that overflows gets a scrollbar at the far right: just inside the border, or at the screen edge
    // when there is no border. The rows give up only as much width as it needs, plus a 2 px gap.
    const bool hasScroll = menuSize > visibleItems;
    const int scrollW = 4;
    const int scrollX = outerX + outerW - scrollW;
    const int scrollSpace = hasScroll ? max(0, outerX + outerW - menuRowInset - (scrollX - 2)) : 0;
    const int itemTextSize = itemH >= textH + 2 ? FM : FP;

    // Keep the selected item visible while scrolling through long submenus. The view only moves when the
    // selection leaves it (it stays put otherwise); when the menu first opens the selection is centred.
    const int maxFirstRow = max(0, menuSize - visibleItems);
    int first = s_submenuViewFirst;
    if (first < 0) first = index - visibleItems / 2;
    else if (index < first) first = index;
    else if (index >= first + visibleItems) first = index - visibleItems + 1;
    if (first > maxFirstRow) first = maxFirstRow;
    if (first < 0) first = 0;

#if defined(HAS_TOUCH)
    // Touch scrolling moves whole rows (the selection stays where it is); -1 = automatic.
    if (s_subScrollRow >= 0) first = min(s_subScrollRow, maxFirstRow);

    // Publish the row layout for touch hit-testing in loopOptions().
    s_subRows = min(visibleItems, SUBMENU_MAX_ROWS);
    s_subFirst = first;
    s_subCardX = outerX + menuRowInset;
    s_subCardW = outerW - 2 * menuRowInset - arrowW - scrollSpace;
    s_subPitch = max(1, (contentH + itemGap) / visibleItems);
    s_subUpRow = max(0, first - visibleItems);
    s_subDownRow = min(maxFirstRow, first + visibleItems);
    for (int r = 0; r < s_subRows; r++) s_subRowY[r] = contentTop + (r * (contentH + itemGap)) / visibleItems;
#endif
    s_submenuViewFirst = first; // the next draw keeps this view unless the selection leaves it

    if (!partial) {
        tft.fillRect(outerX, contentTop, outerW, contentH, bruceConfig.bgColor);

        // Title.
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.setTextSize(FP);
        tft.setTextDatum(TL_DATUM);
        tft.drawString(title, BORDER_PAD_X, titleY);
    }

    const uint16_t primary = bruceConfig.priColor;
    const uint16_t secondary = bruceConfig.secColor;
    const uint16_t background = bruceConfig.bgColor;

    for (int row = 0; row < visibleItems; row++) {
        const int idx = first + row;
        if (idx >= menuSize) break;

#if defined(HAS_TOUCH)
        const bool selected = idx == index && !s_subHideSelection;
#else
        const bool selected = idx == index;
#endif
        if (partial && !selected && idx != repaintIndex) continue;
        const bool enabled = options[idx].enabled;
        const int x = outerX + menuRowInset;
        const int y = contentTop + (row * (contentH + itemGap)) / visibleItems;
        const int yNext = contentTop + ((row + 1) * (contentH + itemGap)) / visibleItems;
        const int h = yNext - y - itemGap;
        const int w = outerW - 2 * menuRowInset - arrowW - scrollSpace;
        options[idx].x = x;
        options[idx].y = y;
        options[idx].w = w;
        options[idx].h = h;

        uint16_t gradientStart =
            enabled ? selected ? blendColors(background, primary, 150) : blendColors(background, primary, 15)
                    : blendColors(background, TFT_DARKGREY, 30);
        uint16_t gradientEnd =
            enabled ? selected ? blendColors(background, primary, 250) : blendColors(background, primary, 60)
                    : blendColors(background, TFT_DARKGREY, 80);
        const bool rowPressed = pressed && idx == repaintIndex;
        // Two different things are shown on a row
        //  - The cursor ("selected" here): the item the user is moving with up/down/scroll: brighter
        //  gradient, secondary-colour border, dark text;
        //  - A marked option (Option::selected): the current setting(s), possibly several: a tick on the
        //  right and secondary-colour text. Option::color, when set, tints the border and text of the item.
        const bool marked = options[idx].selected;
        const uint16_t accent = options[idx].hasColor ? options[idx].color : primary;
        uint16_t borderColor;
        if (!enabled) borderColor = TFT_DARKGREY;
        else if (selected) borderColor = secondary;
        else borderColor = accent;

        drawGradientButton(x, y, w, h, gradientStart, gradientEnd, borderColor, 5, rowPressed);
#if defined(E_PAPER_DISPLAY)
        // No filled highlight there: the selection is shown by a thicker border (pri/sec are usually
        // the same colour).
        if (selected || rowPressed) {
            tft.drawRoundRect(x + 1, y + 1, w - 2, h - 2, 4, borderColor);
            tft.drawRoundRect(x + 2, y + 2, w - 4, h - 4, 3, borderColor);
        }
#endif

        tft.setTextSize(itemTextSize);
        String text = options[idx].label;

        // Long labels: the selected item scrolls (marquee), the others are truncated with "..".
        const int textPad = 2 * unit; // inner left padding of a row
        const int textPadR = textPad; // inner right padding matches the left (it is also where the tick sits)
        const int textX = x + textPad;
        const int tickW = 16 * min(h, 40) / 34; // tick width, scaled with the row height
        const int textPadRight =
            marked ? textPadR + tickW + 6 : textPadR; // marked items keep room for the tick
        const int charW =
            6 *
            itemTextSize; // glyph width of the font drawString() uses below (font 1 = 6 px); LW can differ
        const int maxChars = max(1, (w - (textX - x) - textPadRight) / charW);
        const int textLen = static_cast<int>(text.length());
#if defined(E_PAPER_DISPLAY)
        const bool marquee = false; // every step would cost a panel refresh
#else
        const bool marquee = selected;
#endif
        if (textLen > maxChars) {
            if (marquee) {
                const int overflow = textLen - maxChars;
                const uint32_t stepMs = 300;   // time per character shift
                const uint32_t pauseMs = 1200; // hold at start and at end
                const uint32_t period = 2 * pauseMs + overflow * stepMs;
                // Time within the current scroll cycle, from when item was selected.
                const uint32_t t = (millis() - s_submenuMarqueeStartMs) % period;
                const int offset =
                    t < pauseMs ? 0 : (t < pauseMs + overflow * stepMs ? (t - pauseMs) / stepMs : overflow);
                text = text.substring(offset, offset + maxChars);

                // Schedule the next redraw.
                const uint32_t nextT = offset >= overflow ? period : pauseMs + (offset + 1) * stepMs;
                s_submenuMarqueeActive = true;
                s_submenuMarqueeNextMs = millis() - t + nextT;
            } else if (maxChars > 2) {
                text = text.substring(0, maxChars - 2) + "..";
            } else {
                text = text.substring(0, maxChars);
            }
        }

#if defined(E_PAPER_DISPLAY)
        // no filled highlight there, so the selected text cannot be drawn in the background colour
        uint16_t textColor = rowPressed ? background
                                       : (!enabled ? TFT_DARKGREY
                                                   : (selected ? accent : (marked ? secondary : accent)));
#else
        uint16_t textColor =
            !enabled ? TFT_DARKGREY : (selected ? background : (marked ? secondary : accent));
#endif
        tft.setTextColor(textColor);
        // Compute top-left Y explicitly instead of relying on ML_DATUM, which M5GFX/LovyanGFX/Arduino_GFX
        // HAL backends omit in drawAlignedString() (causing submenu labels to drop by half a glyph height).
        tft.setTextDatum(TL_DATUM);
        tft.drawString(
            text, textX, y + h / 2 + itemTextSize / 2 - tft.fontHeight(SMOOTH_FONT) / 2, SMOOTH_FONT
        );

        if (marked) { // Tick at the right end of the row, scaled to the row height (designed for 34 px rows)
            const int sc = min(h, 40);
            const int tx =
                x + w - textPadR * 3 / 4 - 8 * sc / 34; // right end of the tick sits inside the padding
            const int ty = y + h / 2;
            const int x0 = tx - 6 * sc / 34, y0 = ty;
            const int x1 = tx - 2 * sc / 34, y1 = ty + 5 * sc / 34;
            const int x2 = tx + 8 * sc / 34, y2 = ty - 6 * sc / 34;
            const int thick = h >= 30 ? 1 : 0; // 3 px strokes on tall rows, 2 px on short ones
            for (int o = (thick ? -1 : 0); o <= 1; o++) {
                tft.drawLine(x0, y0 + o, x1, y1 + o, textColor);
                tft.drawLine(x1, y1 + o, x2, y2 + o, textColor);
            }
        }
    }

    if (partial) return; // marquee tick - nothing changed

    // Thin scrollbar on the right shows the current position in the submenu.
    // It travels only between the top and bottom of the menu rows (contentTop .. contentTop + contentH).
    // Height shows how much of the list is on screen, never less than a quarter of the track so it stays
    // easy to see on small screens.
    const int indicatorH = min(contentH, max(contentH / 4, contentH * visibleItems / menuSize));
    const int indicatorTravel = contentH - indicatorH;
#if defined(HAS_TOUCH)
    // While scrolled by touch track the first visible row (the selection may be off screen).
    const int indicatorY =
        contentTop + (s_subScrollRow >= 0 ? (first * indicatorTravel) / max(1, maxFirstRow)
                                          : (index * indicatorTravel) / max(1, menuSize - 1));
#else
    const int indicatorY = contentTop + (index * indicatorTravel) / max(1, menuSize - 1);
#endif
    if (hasScroll) { tft.fillRoundRect(scrollX, indicatorY, scrollW, indicatorH, 2, primary); }

#if defined(HAS_TOUCH)
    // Page up/down buttons fill the reserved right space, half of the vertical height each.
    // A button that cannot be used is drawn faded and ignores touch.
    s_pageUpVisible = false;
    s_pageDownVisible = false;
    if (arrowW > 0) {
        const int colX = outerX + outerW - menuRowInset - scrollSpace - arrowW;
        const int halfH = contentH / 2;

        s_pageUpVisible = first > 0; // top half
        s_pageUpX = colX;
        s_pageUpY = contentTop;
        s_pageUpW = arrowW;
        s_pageUpH = halfH;
        drawPageButton(colX + 2, contentTop, arrowW - 2, halfH - 2, true, s_pageUpVisible);

        s_pageDownVisible = first < maxFirstRow; // bottom half
        s_pageDownX = colX;
        s_pageDownY = contentTop + halfH;
        s_pageDownW = arrowW;
        s_pageDownH = contentH - halfH;
        drawPageButton(colX + 2, contentTop + halfH, arrowW - 2, contentH - halfH, false, s_pageDownVisible);
    }

    // Close button and footer never change so they are drawn once per menu.
    if (!s_submenuChromeDrawn) {
        drawCloseButton();
        TouchFooter();
        s_submenuChromeDrawn = true;
    }
#endif
}

void drawStatusBar(bool showBattery) {
#if defined(HIDE_STATUS_BAR)
    // Status bar hidden at build time: keep the border, skip battery, separator, clock and icons.
    if (BORDER_ENABLED) {
        tft.drawRoundRect(
            BORDER_OFFSET_FROM_SCREEN_EDGE,
            BORDER_OFFSET_FROM_SCREEN_EDGE,
            tftWidth - 2 * BORDER_OFFSET_FROM_SCREEN_EDGE,
            tftHeight - BORDER_OFFSET_FROM_SCREEN_EDGE - BORDER_OFFSET_BOTTOM,
            5,
            bruceConfig.priColor
        );
    }
    return;
#endif
    if (showBattery) {
        uint8_t bat = getBattery();
        if (bat > 0) drawBatteryStatus(bat);
    }

    if (bruceConfig.theme.border) {
        tft.drawRoundRect(
            BORDER_OFFSET_FROM_SCREEN_EDGE,
            BORDER_OFFSET_FROM_SCREEN_EDGE,
            tftWidth - 2 * BORDER_OFFSET_FROM_SCREEN_EDGE,
            tftHeight - BORDER_OFFSET_FROM_SCREEN_EDGE - BORDER_OFFSET_BOTTOM,
            5,
            bruceConfig.priColor
        );
        tft.drawLine(
            BORDER_OFFSET_FROM_SCREEN_EDGE,
            STATUS_BAR_HEIGHT - 5,
            tftWidth - BORDER_OFFSET_FROM_SCREEN_EDGE - 1,
            STATUS_BAR_HEIGHT - 5,
            bruceConfig.priColor
        );
    }

    if (clock_set) {
        setTftDisplay(BORDER_PAD_X, STATUS_TEXT_Y, bruceConfig.priColor, FP, bruceConfig.bgColor);
        tft.fillRect(BORDER_PAD_X, STATUS_TEXT_Y, LW * FP * 10, LH * FP, bruceConfig.bgColor);
#if defined(HAS_RTC)
        updateTimeStr(_rtc.getTimeStruct());
#else
        updateTimeStr(rtc.getTimeStruct());
#endif
        tft.print(timeStr);
    } else {
        setTftDisplay(BORDER_PAD_X, STATUS_TEXT_Y, bruceConfig.priColor, FP, bruceConfig.bgColor);
        tft.print("BRUCE " + String(BRUCE_VERSION));
    }

    int iconCount = 0;
    bool showSD = sdcardMounted;
    bool showGPS = gpsConnected;
#ifdef CONFIG_IDF_TARGET_ESP32P4
    bool showWifi = WiFi.isConnected() || WiFi.AP.started();
#else
    bool showWifi = (WiFi.getMode() != 0);
#endif
    bool showWeb = isWebUIActive;
    bool showBLE = BLEConnected;
    bool showWG = isConnectedWireguard;
    if (showSD) iconCount++;
    if (showGPS) iconCount++;
    if (showWifi) iconCount++;
    if (showWeb) iconCount++;
    if (showBLE) iconCount++;
    if (showWG) iconCount++;

    if (iconCount > 0) {
        // Icon glyphs are fixed-size bitmaps (not text), so they don't scale with FP/FM/FG;
        // only their position within the status bar is kept relative.
        const int IW = 16;
        const int IH = 16;
        const int GAP = 6;
        int totalW = iconCount * IW + (iconCount - 1) * GAP;
        int sx = (tftWidth - totalW) / 2;
        int iy = BORDER_OFFSET_FROM_SCREEN_EDGE + 2;
        int idx = 0;

        if (showSD) {
            int x = sx + idx * (IW + GAP);
            tft.fillRect(x, iy, IW, IH, bruceConfig.bgColor);
            drawSdSmall(x, iy);
            idx++;
        }
        if (showGPS) {
            int x = sx + idx * (IW + GAP);
            tft.fillRect(x, iy, IW, IH, bruceConfig.bgColor);
            drawGpsSmall(x, iy);
            idx++;
        }
        if (showWifi) {
            int x = sx + idx * (IW + GAP);
            tft.fillRect(x, iy, IW, IH, bruceConfig.bgColor);
            drawWifiSmall(x, iy);
            idx++;
        }
        if (showWeb) {
            int x = sx + idx * (IW + GAP);
            tft.fillRect(x, iy, IW, IH, bruceConfig.bgColor);
            drawWebUISmall(x, iy);
            idx++;
        }
        if (showBLE) {
            int x = sx + idx * (IW + GAP);
            tft.fillRect(x, iy, IW, IH, bruceConfig.bgColor);
            drawBLESmall(x, iy);
            idx++;
        }
        if (showWG) {
            int x = sx + idx * (IW + GAP);
            tft.fillRect(x, iy, IW, IH, bruceConfig.bgColor);
            drawWireguardStatus(x, iy);
            idx++;
        }
    }
}

void drawMainBorder(bool clear) {
    if (clear) {
        tft.drawPixel(0, 0, 0);
        tft.fillScreen(bruceConfig.bgColor);
    }
    setTftDisplay(BORDER_PAD_X, BORDER_PAD_X, bruceConfig.priColor, FP, bruceConfig.bgColor);
    tft.setTextDatum(0);

    // if(wifiConnected) {tft.print(timeStr);} else {tft.print("BRUCE 1.0b");}

    drawStatusBar();

#if defined(HAS_TOUCH)
    TouchFooter();
#endif
}

void drawMainBorderWithTitle(const String &title, bool clear) {
    drawMainBorder(clear);
    printTitle(title);
}

void printTitle(const String &title) {
    String t = title;
    t.toUpperCase();
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);

    // Scale down title font if it doesn't fit the screen width
    int titleSize = FM;
    while (titleSize > FP && (int)(t.length() * titleSize * LW) > tftWidth - 2 * BORDER_PAD_X) {
        titleSize--;
    }

    tft.setTextSize(titleSize);
    tft.setCursor((tftWidth - (t.length() * titleSize * LW)) / 2, BORDER_PAD_Y);
    tft.println(t);

    tft.setTextSize(FP);
}

void printSubtitle(const String &subtitle, bool withLine) {
    int16_t cursorX = (tftWidth - (subtitle.length() * FP * LW)) / 2;
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setTextSize(FP);

    tft.setCursor(cursorX, BORDER_PAD_Y + FM * LH);
    tft.println(subtitle);

    if (withLine) {
        String line = "";
        for (byte i = 0; i < subtitle.length(); i++) line += "-";

        tft.setCursor(cursorX, tft.getCursorY());
        tft.println(line);
    }
}

void printFootnote(const String &text) {
    tft.setTextSize(FP);
    tft.drawRightString(text, tftWidth - BORDER_PAD_X, tftHeight - BORDER_PAD_X - FP * LH, SMOOTH_FONT);
}

void printCenterFootnote(const String &text) {
    tft.fillRect(
        BORDER_PAD_X,
        tftHeight - BORDER_PAD_X - FP * LH,
        tftWidth - 2 * BORDER_PAD_X,
        FP * LH,
        bruceConfig.bgColor
    );
    tft.setTextSize(FP);
    tft.drawCentreString(text, tftWidth / 2, tftHeight - BORDER_PAD_X - FP * LH, SMOOTH_FONT);
}

void drawBatteryStatus(uint8_t bat) {
    if (bat == 0) return;

    bool charging = isCharging();

    uint16_t color = bruceConfig.priColor;
    uint16_t barcolor = bruceConfig.priColor;
    if (bat < 16) barcolor = color = TFT_RED;

    const int battH = STATUS_BAR_HEIGHT - (5 + BORDER_OFFSET_FROM_SCREEN_EDGE + FP * 2);
    const int battW = 2 * battH;
    const int battY = BORDER_OFFSET_FROM_SCREEN_EDGE + FP;
    const int battX = tftWidth - BORDER_OFFSET_FROM_SCREEN_EDGE - battW - FP;
    const int insetX = FP;
    const int insetY = FP;
    const int barW = battW - 2 * insetX;
    const int barH = battH - 2 * insetY;
    const int textGap = FP + 3;
    const int textClearW = 4 * LW * FP + 4; // fits "100%" / "CHG"

    tft.fillRect(battX - textGap - textClearW, battY, textClearW, battH + 1, bruceConfig.bgColor);
    int textY = STATUS_TEXT_Y; // top-align with the clock/version text drawn at STATUS_TEXT_Y

    tft.setTextSize(FP);
    if (charging) {
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.drawRightString("CHG", battX - textGap, textY, 1);
    } else {
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.drawRightString((bat == 100 ? "" : " ") + String(bat) + "%", battX - textGap, textY, 1);
    }

    tft.drawRoundRect(battX, battY, battW, battH, 2, color);
    tft.fillRoundRect(battX + insetX, battY + insetY, barW * bat / 100, barH, 1, barcolor);
    tft.drawLine(
        battX + insetX + barW / 3,
        battY + insetY,
        battX + insetX + barW / 3,
        battY + insetY + barH,
        bruceConfig.bgColor
    );
    tft.drawLine(
        battX + insetX + 2 * barW / 3,
        battY + insetY,
        battX + insetX + 2 * barW / 3,
        battY + insetY + barH,
        bruceConfig.bgColor
    );
}

void drawWireguardStatus(int x, int y) {
    tft.fillRect(x, y, 16, 16, bruceConfig.bgColor);
    if (isConnectedWireguard) {
        tft.drawRoundRect(x + 4, y + 2, 8, 8, 3, bruceConfig.priColor);
        tft.fillRoundRect(x + 3, y + 7, 10, 7, 1, bruceConfig.priColor);
    } else {
        tft.drawRoundRect(x + 4, y + 2, 8, 8, 3, bruceConfig.priColor);
        tft.drawRoundRect(x + 3, y + 7, 10, 7, 1, bruceConfig.priColor);
    }
}

// desenhos do menu principal, sprite "draw" com 80x80 pixels

void drawSdSmall(int x, int y) {
    tft.fillRect(x, y, 16, 16, bruceConfig.bgColor);
    tft.drawLine(x + 3, y + 2, x + 3, y + 14, bruceConfig.priColor);
    tft.drawLine(x + 3, y + 14, x + 13, y + 14, bruceConfig.priColor);
    tft.drawLine(x + 13, y + 14, x + 13, y + 5, bruceConfig.priColor);
    tft.drawLine(x + 13, y + 5, x + 10, y + 2, bruceConfig.priColor);
    tft.drawLine(x + 10, y + 2, x + 3, y + 2, bruceConfig.priColor);

    tft.drawLine(x + 5, y + 4, x + 5, y + 6, bruceConfig.priColor);
    tft.drawLine(x + 7, y + 4, x + 7, y + 6, bruceConfig.priColor);
    tft.drawLine(x + 9, y + 4, x + 9, y + 6, bruceConfig.priColor);
    tft.drawLine(x + 11, y + 5, x + 11, y + 6, bruceConfig.priColor);
}

void drawWifiSmall(int x, int y) {
    tft.fillRect(x, y, 16, 16, bruceConfig.bgColor);
    tft.fillCircle(x + 8, y + 13, 1, bruceConfig.priColor);
    tft.drawArc(x + 8, y + 13, 4, 6, 135, 225, bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawArc(x + 8, y + 13, 9, 11, 135, 225, bruceConfig.priColor, bruceConfig.bgColor);
}

void drawWebUISmall(int x, int y) {
    tft.fillRect(x, y, 16, 16, bruceConfig.bgColor);
    tft.drawCircle(x + 8, y + 8, 6, bruceConfig.priColor);
    tft.drawLine(x + 3, y + 4, x + 13, y + 4, bruceConfig.priColor);
    tft.drawLine(x + 2, y + 8, x + 14, y + 8, bruceConfig.priColor);
    tft.drawLine(x + 3, y + 12, x + 13, y + 12, bruceConfig.priColor);
}

void drawBLESmall(int x, int y) {
    tft.fillRect(x, y, 16, 16, bruceConfig.bgColor);
    tft.drawWideLine(x + 8, y + 8, x + 4, y + 4, 2, bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawWideLine(x + 8, y + 8, x + 4, y + 12, 2, bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawTriangle(x + 8, y + 8, x + 8, y + 2, x + 12, y + 5, bruceConfig.priColor);
    tft.drawTriangle(x + 8, y + 8, x + 8, y + 14, x + 12, y + 11, bruceConfig.priColor);
}

void drawBLE_beacon(int x, int y, uint16_t color) {
    tft.fillRect(x, y, 40, 80, bruceConfig.bgColor);
    tft.drawWideLine(40 + x, 53 + y, 2 + x, 26 + y, 5, color, bruceConfig.bgColor);
    tft.drawWideLine(40 + x, 26 + y, 2 + x, 53 + y, 5, color, bruceConfig.bgColor);
    tft.drawWideLine(40 + x, 53 + y, 20 + x, 68 + y, 5, color, bruceConfig.bgColor);
    tft.drawWideLine(40 + x, 26 + y, 20 + x, 12 + y, 5, color, bruceConfig.bgColor);
    tft.drawWideLine(20 + x, 12 + y, 20 + x, 68 + y, 5, color, bruceConfig.bgColor);
    tft.fillTriangle(40 + x, 26 + y, 20 + x, 40 + y, 20 + x, 12 + y, color);
    tft.fillTriangle(40 + x, 53 + y, 20 + x, 40 + y, 20 + x, 68 + y, color);
}

void drawGPS(int x, int y) {
    tft.fillRect(x, y, 80, 80, bruceConfig.bgColor);
    tft.drawEllipse(40 + x, 70 + y, 15, 8, bruceConfig.priColor);
    tft.drawArc(40 + x, 25 + y, 23, 7, 0, 340, bruceConfig.priColor, bruceConfig.bgColor);
    tft.fillTriangle(40 + x, 70 + y, 20 + x, 64 + y, 60 + x, 64 + y, bruceConfig.priColor);
}

void drawGpsSmall(int x, int y) {
    tft.fillRect(x, y, 16, 16, bruceConfig.bgColor);
    tft.drawEllipse(x + 8, y + 13, 4, 3, bruceConfig.priColor);
    tft.drawArc(x + 8, y + 5, 5, 2, 0, 360, bruceConfig.priColor, bruceConfig.bgColor);
    tft.fillTriangle(x + 8, y + 14, x + 4, y + 8, x + 12, y + 8, bruceConfig.priColor);
}

void drawCreditCard(int x, int y) {
    tft.fillRect(x, y, 70, 50, bruceConfig.bgColor);
    tft.fillRoundRect(x + 5, y + 5, 60, 40, 5, bruceConfig.priColor);
    tft.fillRect(x + 5, y + 15, 60, 10, getColorVariation(bruceConfig.priColor, 3, -1));
    tft.fillRect(x + 10, y + 30, 12, 10, getColorVariation(bruceConfig.priColor, 3, 1));
    tft.drawRect(x + 10, y + 30, 12, 10, getColorVariation(bruceConfig.priColor, 5, -1));
    tft.drawRect(x + 10 + 4, y + 30, 4, 10, getColorVariation(bruceConfig.priColor, 5, -1));
    tft.drawRect(x + 10, y + 33, 5, 4, getColorVariation(bruceConfig.priColor, 5, -1));
    tft.drawRect(x + 17, y + 33, 5, 4, getColorVariation(bruceConfig.priColor, 5, -1));
    tft.fillRect(x + 30, y + 35, 30, 5, getColorVariation(bruceConfig.priColor, 5, 1));
}

void drawMfkey32Icon(int x, int y) {
    tft.drawRect(x + 2, y + 15, 24, 40, bruceConfig.priColor);
    tft.drawRect(x + 5, y + 18, 18, 12, bruceConfig.priColor);
    tft.drawRect(x + 5, y + 34, 18, 18, bruceConfig.priColor);
    tft.drawLine(x + 5, y + 40, x + 22, y + 40, bruceConfig.priColor);
    tft.drawLine(x + 5, y + 46, x + 22, y + 46, bruceConfig.priColor);
    tft.drawLine(x + 11, y + 34, x + 11, y + 51, bruceConfig.priColor);
    tft.drawLine(x + 17, y + 34, x + 17, y + 51, bruceConfig.priColor);
    tft.drawRect(x + 30, y + 10, 25, 35, bruceConfig.priColor);
    int startX = x + 32;
    int startY = y + 12;
    int endX = x + 52;
    int endY = y + 32;
    int step = 2;
    int turns = 0;

    while (startX <= endX && startY <= endY && turns < 3) {
        for (int i = startX; i <= endX; i++) { tft.drawPixel(i, startY, bruceConfig.priColor); }
        startY += step;
        for (int i = startY; i <= endY; i++) { tft.drawPixel(endX, i, bruceConfig.priColor); }
        endX -= step;
        for (int i = endX; i >= startX; i--) { tft.drawPixel(i, endY, bruceConfig.priColor); }
        endY -= step;
        for (int i = endY; i >= startY; i--) { tft.drawPixel(startX, i, bruceConfig.priColor); }
        startX += step;
        turns++;
    }
    tft.fillRect(x + 40, y + 36, 6, 6, getColorVariation(bruceConfig.priColor, 3, 1));
}

void drawMfkey64Icon(int x, int y) {
    drawMfkey32Icon(x, y);
    tft.fillRoundRect(x + 40, y + 6, 24, 14, 4, bruceConfig.bgColor);
    tft.drawRoundRect(x + 40, y + 6, 24, 14, 4, getColorVariation(bruceConfig.priColor, 3, -1));
    tft.drawCircle(x + 48, y + 12, 4, getColorVariation(bruceConfig.priColor, 3, -1));
}

// ####################################################################################################
//  Draw a JPEG on the TFT, images will be cropped on the right/bottom sides if they do not fit
// ####################################################################################################
//  from:
//  https://github.com/Bodmer/TFT_eSPI/blob/master/examples/Generic/ESP32_SDcard_jpeg/ESP32_SDcard_jpeg.ino
//  This function assumes xpos,ypos is a valid screen coordinate. For convenience images that do not
//  fit totally on the screen are cropped to the nearest MCU size and may leave right/bottom borders.
void jpegRender(int xpos, int ypos) {

    // jpegInfo(); // Print information from the JPEG file (could comment this line out)

    uint16_t *pImg;
    uint16_t mcu_w = JpegDec.MCUWidth;
    uint16_t mcu_h = JpegDec.MCUHeight;
    uint32_t max_x = JpegDec.width;
    uint32_t max_y = JpegDec.height;

    bool swapBytes = tft.getSwapBytes();
    tft.setSwapBytes(true);

    // Jpeg images are draw as a set of image block (tiles) called Minimum Coding Units (MCUs)
    // Typically these MCUs are 16x16 pixel blocks
    // Determine the width and height of the right and bottom edge image blocks
    uint32_t min_w = jpg_min(mcu_w, max_x % mcu_w);
    uint32_t min_h = jpg_min(mcu_h, max_y % mcu_h);

    // save the current image block size
    uint32_t win_w = mcu_w;
    uint32_t win_h = mcu_h;

    // save the coordinate of the right and bottom edges to assist image cropping
    // to the screen size
    max_x += xpos;
    max_y += ypos;

    // Fetch data from the file, decode and display
    tft.fillRect(xpos, ypos, JpegDec.width, JpegDec.height, TFT_BLACK);
    while (JpegDec.read()) {   // While there is more data in the file
        pImg = JpegDec.pImage; // Decode a MCU (Minimum Coding Unit, typically a 8x8 or 16x16 pixel block)

        // Calculate coordinates of top left corner of current MCU
        int mcu_x = JpegDec.MCUx * mcu_w + xpos;
        int mcu_y = JpegDec.MCUy * mcu_h + ypos;

        // check if the image block size needs to be changed for the right edge
        if (mcu_x + mcu_w <= max_x) win_w = mcu_w;
        else win_w = min_w;

        // check if the image block size needs to be changed for the bottom edge
        if (mcu_y + mcu_h <= max_y) win_h = mcu_h;
        else win_h = min_h;

        // copy pixels into a contiguous block
        if (win_w != mcu_w) {
            uint16_t *cImg;
            int p = 0;
            cImg = pImg + win_w;
            for (int h = 1; h < win_h; h++) {
                p += mcu_w;
                for (int w = 0; w < win_w; w++) {
                    *cImg = *(pImg + w + p);
                    cImg++;
                }
            }
        }

        // calculate how many pixels must be drawn
        uint32_t mcu_pixels = win_w * win_h;

        // draw image MCU block only if it will fit on the screen
        if ((mcu_x + win_w) <= tft.width() && (mcu_y + win_h) <= tft.height())
            tft.pushImage(mcu_x, mcu_y, win_w, win_h, pImg);
        else if ((mcu_y + win_h) > tft.height())
            JpegDec.abort(); // Image has run off bottom of screen so abort decoding
    }

    tft.setSwapBytes(swapBytes);
}

bool showJpeg(FS &fs, const String &filename, int x, int y, bool center) {
    // record the current time so we can measure how long it takes to draw an image
    uint32_t drawTime = millis();
    File picture;
    if (fs.exists(filename)) picture = fs.open(filename, FILE_READ);
    else return false;

    const size_t data_size = picture.size();

    // Alloc memory into heap
    uint8_t *data_array = new uint8_t[data_size];
    if (data_array == nullptr) {
        // Fail allocating memory
        picture.close();
        delete[] data_array;
        return false;
    }

    uint8_t data;
    int i = 0;
    byte line_len = 0;

    while (picture.available()) {
        data = picture.read();
        data_array[i] = data;
        i++;

        // print array on Serial
        /*
        Serial.print("0x");
        if (abs(data) < 16) {
          Serial.print("0");
        }

        Serial.print(data, HEX);
        Serial.print(","); // Add value and comma
        line_len++;
        if (line_len >= 32) {
          line_len = 0;
          Serial.println();
        }
        */
    }

    picture.close();

    bool decoded = false;
    if (data_array) {
        decoded = JpegDec.decodeArray(data_array, data_size);
    } else {
        displayError(filename + " Fail");
        delay(2500);
        delete[] data_array; // free heap before leaving
        return false;
    }

    if (decoded) {
        if (center) {
            x = x + (tftWidth - JpegDec.width) / 2;
            y = y + (tftHeight - JpegDec.height) / 2;
        }
        jpegRender(x, y);
    }
    // calculate how long it took to draw the image
    drawTime = millis() - drawTime; // Calculate the time it took

    // print the results to the serial port
    Serial.print("Total render time was    : ");
    Serial.print(drawTime);
    Serial.println(" ms");
    Serial.println("=====================================");

    delete[] data_array; // free heap before leaving
    return true;
}

bool showJpeg(const uint8_t *data_array, size_t data_size, int x, int y, bool center) {
    bool decoded = false;
    if (data_array) {
        decoded = JpegDec.decodeArray(data_array, data_size);
    } else {
        return false;
    }

    if (decoded) {
        if (center) {
            x = x + (tftWidth - JpegDec.width) / 2;
            y = y + (tftHeight - JpegDec.height) / 2;
        }
        jpegRender(x, y);
    }

    return true;
}

#if !defined(LITE_VERSION)
// ####################################################################################################
//  Draw a GIF on the TFT
//  derived from
//  https://github.com/bitbank2/AnimatedGIF/blob/master/examples/TFT_eSPI_memory/TFT_eSPI_memory.ino and
//  https://github.com/bitbank2/AnimatedGIF/blob/master/examples/best_practices_example/best_practices_example.ino
// ####################################################################################################

Gif::Gif() : gifPosition(0, 0) {}

Gif::~Gif() {
    if (gif != nullptr) {
        gif->close();
        delete gif;
        gif = nullptr;
    }
}

FS *Gif::GifFs = NULL;

void *Gif::openFile(const char *fname, int32_t *pSize) {
    File GifFile;

    if (GifFs != NULL) {
        GifFile = GifFs->open(fname);
    } else {
        if (SD.exists(fname)) GifFile = SD.open(fname);
        else if (LittleFS.exists(fname)) GifFile = LittleFS.open(fname);
    }

    File *FSGifFile = new File(GifFile);

    if (FSGifFile) {
        *pSize = FSGifFile->size();
        return (void *)FSGifFile;
    }
    return NULL;
}

void Gif::closeFile(void *pHandle) {
    File *f = static_cast<File *>(pHandle);
    if (f != NULL) { f->close(); }
    delete f;
}

int32_t Gif::readFile(GIFFILE *pFile, uint8_t *pBuf, int32_t iLen) {
    int32_t iBytesRead;
    iBytesRead = iLen;
    File *f = static_cast<File *>(pFile->fHandle);
    // Note: If you read a file all the way to the last byte, seek() stops working
    if ((pFile->iSize - pFile->iPos) < iLen)
        iBytesRead = pFile->iSize - pFile->iPos - 1; // <-- ugly work-around
    if (iBytesRead <= 0) return 0;
    iBytesRead = (int32_t)f->read(pBuf, iBytesRead);
    pFile->iPos = f->position();
    return iBytesRead;
}

int32_t Gif::seekFile(GIFFILE *pFile, int32_t iPosition) {
    int i = micros();
    File *f = static_cast<File *>(pFile->fHandle);
    f->seek(iPosition);
    pFile->iPos = (int32_t)f->position();
    i = micros() - i;
    return pFile->iPos;
}

void Gif::GIFDraw(GIFDRAW *pDraw) {
    uint8_t *s;
    uint16_t *d, *usPalette, usTemp[tftWidth];
    int x, y, iWidth;

    GifPosition *position = (GifPosition *)(pDraw->pUser);

    iWidth = pDraw->iWidth;
    if (iWidth > tftWidth) iWidth = tftWidth;
    usPalette = pDraw->pPalette;
    y = pDraw->iY + pDraw->y; // current line

    s = pDraw->pPixels;
    if (pDraw->ucDisposalMethod == 2) { // restore to background color
        for (x = 0; x < iWidth; x++) {
            if (s[x] == pDraw->ucTransparent) s[x] = pDraw->ucBackground;
        }
        pDraw->ucHasTransparency = 0;
    }
    // Apply the new pixels to the main image
    if (pDraw->ucHasTransparency) { // if transparency used
        uint8_t *pEnd, c, ucTransparent = pDraw->ucTransparent;
        int x, iCount;
        pEnd = s + iWidth;
        x = 0;
        iCount = 0; // count non-transparent pixels
        while (x < iWidth) {
            c = ucTransparent - 1;
            d = usTemp;
            while (c != ucTransparent && s < pEnd) {
                c = *s++;
                if (c == ucTransparent) { // done, stop
                    s--;                  // back up to treat it like transparent
                } else {                  // opaque
                    *d++ = usPalette[c];
                    iCount++;
                }
            } // while looking for opaque pixels
            if (iCount) { // any opaque pixels?
                tft.drawPixel(0, 0, 0);
                tft.pushImage(pDraw->iX + x + position->x, y + position->y, iCount, 1, (uint16_t *)usTemp);
                x += iCount;
                iCount = 0;
            }
            // no, look for a run of transparent pixels
            c = ucTransparent;
            while (c == ucTransparent && s < pEnd) {
                c = *s++;
                if (c == ucTransparent) iCount++;
                else s--;
            }
            if (iCount) {
                x += iCount; // skip these
                iCount = 0;
            }
        }
    } else {
        s = pDraw->pPixels;
        // Translate the 8-bit pixels through the RGB565 palette (already byte reversed)
        for (x = 0; x < iWidth; x++) usTemp[x] = usPalette[*s++];
        tft.drawPixel(0, 0, 0);
        tft.pushImage(pDraw->iX + position->x, y + position->y, iWidth, 1, (uint16_t *)usTemp);
    }
} /* GIFDraw() */

bool Gif::openGIF(FS *fs, const char *filename) {
    if (fs != NULL) {
        GifFs = fs;
        if (!fs->exists(filename)) return false;
    } else {
        GifFs = NULL;
    }

    gif = new AnimatedGIF();
    gif->begin(BIG_ENDIAN_PIXELS);
    if (gif->open(filename, openFile, closeFile, readFile, seekFile, GIFDraw)) { return true; }

    log_e("GIF opening error: %d\n", gif->getLastError());
    return false;
}

// Play a single frame
// returns:
// 2 = skipped waiting for another frame
// 1 = good result and more frames exist
// 0 = no more frames exist, a frame may or may not have been played: use getLastError() and look for
// GIF_SUCCESS to know if a frame was played -1 = error
int Gif::playFrame(int x, int y, bool bSync) {
    if (gif == nullptr) return -1;

    gifPosition.x = x;
    gifPosition.y = y;
    return gif->playFrame(bSync, nullptr, &gifPosition);
}

int Gif::getLastError() { return gif->getLastError(); }

/*
 * playDurationMs:
 *  -1 : Play the GIF in an infinite loop
 *  0  : Play the GIF once
 * >0  : Play the GIF for the specified duration in milliseconds
 *       (e.g., 1000 = play for 1 second)
 */
bool showGif(
    FS *fs, const char *filename, int x, int y, bool center, int playDurationMs, bool resetButtonStatus
) {
    if (!fs->exists(filename)) return false;

    Gif gif;
    bool success = gif.openGIF(fs, filename);
    if (!success) { return false; }

    if (center) {
        x = x + (tftWidth - gif.getCanvasWidth()) / 2;
        y = y + (tftHeight - gif.getCanvasHeight()) / 2;
    }

    int result = 0;
    long timeStart = millis();
    do {
        result = gif.playFrame(x, y);
        if (result == -1) log_e("GIF playFrame error: %d\n", gif.getLastError());

        if (check(AnyKeyPress, resetButtonStatus)) break;

        if (playDurationMs > 0 && (millis() - timeStart) > playDurationMs) break;
        if (playDurationMs == 0 && result == 0) break;
    } while (result >= 0);

    return true;
}
#endif
/***************************************************************************************
** Function name: getComplementaryColor2
** Description:   Get simple complementary color in RGB565 format
***************************************************************************************/
uint16_t getComplementaryColor2(uint16_t color) {
    int r = 31 - ((color >> 11) & 0x1F);
    int g = 63 - ((color >> 5) & 0x3F);
    int b = 31 - (color & 0x1F);
    return (r << 11) | (g << 5) | b;
}
/***************************************************************************************
** Function name: getComplementaryColor
** Description:   Get complementary color in RGB565 format
***************************************************************************************/
uint16_t getComplementaryColor(uint16_t color) {
    double r = ((color >> 11) & 0x1F) / 31.0;
    double g = ((color >> 5) & 0x3F) / 63.0;
    double b = (color & 0x1F) / 31.0;

    double cmax = fmax(r, fmax(g, b));
    double cmin = fmin(r, fmin(g, b));
    double delta = cmax - cmin;

    double hue = 0.0;
    if (delta == 0) hue = 0.0;
    else if (cmax == r) hue = 60 * fmod((g - b) / delta, 6);
    else if (cmax == g) hue = 60 * ((b - r) / delta + 2);
    else hue = 60 * ((r - g) / delta + 4);

    if (hue < 0) hue += 360;

    double lightness = (cmax + cmin) / 2;
    double saturation = (delta == 0) ? 0 : delta / (1 - std::abs(2 * lightness - 1));

    double compHue = fmod(hue + 180, 360);

    double c = (1 - std::abs(2 * lightness - 1)) * saturation;
    double x = c * (1 - std::abs(fmod(compHue / 60, 2) - 1));
    double m = lightness - c / 2;

    double compR = 0, compG = 0, compB = 0;
    if (compHue >= 0 && compHue < 60) {
        compR = c;
        compG = x;
    } else if (compHue >= 60 && compHue < 120) {
        compR = x;
        compG = c;
    } else if (compHue >= 120 && compHue < 180) {
        compG = c;
        compB = x;
    } else if (compHue >= 180 && compHue < 240) {
        compG = x;
        compB = c;
    } else if (compHue >= 240 && compHue < 300) {
        compB = c;
        compR = x;
    } else {
        compB = x;
        compR = c;
    }

    uint16_t compl_color = uint8_t(compR * 31) << 11 | uint8_t(compG * 63) << 5 | uint8_t(compB * 31);

    // change black color
    if (compl_color == 0) compl_color = color - 0x1111;

    return compl_color;
}

/***************************************************************************************
** Function name: getColorVariation
** Description:   Get a variation of color in RGB565 format
***************************************************************************************/
uint16_t getColorVariation(uint16_t color, int delta, int direction) {
    uint8_t r = ((color >> 11) & 0x1F);
    uint8_t g = ((color >> 5) & 0x3F);
    uint8_t b = (color & 0x1F);

    float brightness = 0.299 * r / 31 + 0.587 * g / 63 + 0.114 * b / 31;

    if (direction < 0 || (direction == 0 && brightness >= 0.5)) {
        r = max(0, r - delta);
        g = max(0, g - 2 * delta);
        b = max(0, b - delta);
    } else {
        r = min(31, r + delta);
        g = min(63, g + 2 * delta);
        b = min(31, b + delta);
    }

    uint16_t compl_color = r << 11 | g << 5 | b;

    return compl_color;
}

uint16_t blendColors(uint16_t a, uint16_t b, uint8_t t) {
    int ar = (a >> 11) & 0x1f, ag = (a >> 5) & 0x3f, ab = a & 0x1f;
    int br = (b >> 11) & 0x1f, bg = (b >> 5) & 0x3f, bb = b & 0x1f;
    int r = ar + (br - ar) * t / 255;
    int g = ag + (bg - ag) * t / 255;
    int bl = ab + (bb - ab) * t / 255;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

void buildHeatPalette(uint16_t *lut, uint8_t n) {
    if (!lut || n < 2) return;
    uint16_t bg = bruceConfig.bgColor;
    uint16_t pri = bruceConfig.priColor;
    uint16_t hot = blendColors(pri, TFT_WHITE, 150);

    lut[0] = bg;
    for (uint8_t i = 1; i < n; i++) {
        int t = i * 255 / (n - 1);
        // ramp to the primary for the lower two thirds, then burn toward the
        // highlight so strong signals stay readable against a busy plot
        lut[i] = (t < 170) ? blendColors(bg, pri, 55 + t * 200 / 255)
                           : blendColors(pri, hot, (t - 170) * 255 / 85);
    }
}

// Draw BITMAP files
// These read 16- and 32-bit types from the SD card file.
// BMP data is stored little-endian, Arduino is little-endian too.
// May need to reverse subscript order if porting elsewhere.

uint16_t read16(fs::File &f) {
    uint16_t result = 0;                // Initialize to prevent undefined behavior
    ((uint8_t *)&result)[0] = f.read(); // LSB
    ((uint8_t *)&result)[1] = f.read(); // MSB
    return result;
}

uint32_t read32(fs::File &f) {
    uint32_t result = 0;                // Initialize to prevent undefined behavior
    ((uint8_t *)&result)[0] = f.read(); // LSB
    ((uint8_t *)&result)[1] = f.read();
    ((uint8_t *)&result)[2] = f.read();
    ((uint8_t *)&result)[3] = f.read(); // MSB
    return result;
}
bool drawBmp(FS &fs, const String &filename, int x, int y, bool center) {
    if ((x >= tft.width()) || (y >= tft.height())) return false;
    uint32_t startTime = millis();

    File bmpFS;

    // Open requested file on SD card
    bmpFS = fs.open(filename, "r");

    if (!bmpFS) {
        Serial.print("File not found");
        goto ERROR;
    }

    uint32_t seekOffset;
    uint16_t w, h, row, col;
    uint8_t r, g, b;

    if (read16(bmpFS) == 0x4D42) {
        read32(bmpFS);
        read32(bmpFS);
        seekOffset = read32(bmpFS);
        read32(bmpFS);
        w = read32(bmpFS);
        h = read32(bmpFS);
        if (center) {
            x = x + (tftWidth - w) / 2;
            y = y + (tftHeight - h) / 2;
        }

        if ((read16(bmpFS) == 1) && (read16(bmpFS) == 24) && (read32(bmpFS) == 0)) {
            y += h - 1;

            bool oldSwapBytes = tft.getSwapBytes();
            tft.setSwapBytes(true);
            bmpFS.seek(seekOffset);

            uint16_t padding = (4 - ((w * 3) & 3)) & 3;
            uint8_t lineBuffer[w * 3 + padding];

            for (row = 0; row < h; row++) {

                bmpFS.read(lineBuffer, sizeof(lineBuffer));
                uint8_t *bptr = lineBuffer;
                uint16_t *tptr = (uint16_t *)lineBuffer;
                // Convert 24 to 16-bit colours
                for (uint16_t col = 0; col < w; col++) {
                    b = *bptr++;
                    g = *bptr++;
                    r = *bptr++;
                    *tptr++ = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
                }

                // Push the pixel row to screen, pushImage will crop the line if needed
                // y is decremented as the BMP image is drawn bottom up
                tft.drawPixel(
                    0, 0, 0
                ); // shared TFT_Spi devices struggle to work, need call a line first sometimes
                tft.pushImage(x, y--, w, 1, (uint16_t *)lineBuffer);
            }
            tft.setSwapBytes(oldSwapBytes);
            Serial.print("BMP Loaded in ");
            Serial.print(millis() - startTime);
            Serial.println(" ms");
        } else {
            goto ERROR;
        }
    } else {
    ERROR:
        Serial.println("BMP format not recognized.");
        bmpFS.close();
        return false;
    }
    bmpFS.close();
    return true;
}

bool drawImg(
    FS &fs, const String &filename, int x, int y, bool center, int playDurationMs, bool resetButtonStatus
) {
    String ext = filename.substring(filename.lastIndexOf('.'));
    ext.toLowerCase();
    uint8_t fls = 2;         // 2 for Little FS
    if (&fs == &SD) fls = 0; // 0 for SD
    tft.imageToBin(fls, filename, x, y, center, playDurationMs);
    if (ext.endsWith("jpg")) return showJpeg(fs, filename, x, y, center);
    else if (ext.endsWith("bmp")) return drawBmp(fs, filename, x, y, center);
    else if (ext.endsWith("png")) return drawPNG(fs, filename, x, y, center);

#if !defined(LITE_VERSION)

    else if (ext.endsWith("gif"))
        return showGif(&fs, filename.c_str(), x, y, center, playDurationMs, resetButtonStatus);
#endif
    else log_e("Image not supported");

    return false;
}

#if !defined(LITE_VERSION)
/// Draw PNG files

#include <PNGdec.h>
#if TFT_WIDTH > TFT_HEIGHT
#define MAX_IMAGE_WIDTH TFT_WIDTH
#else
#define MAX_IMAGE_WIDTH TFT_HEIGHT
#endif
PNG *png = nullptr;
// Optional pointer to write decoded lines into a cached BIN file
static File *pngBinOut = nullptr;
static bool pngCacheOnly = false;
// Optionally use heap capabilities on ESP32 to pick the best memory region for the decoder
#if defined(ESP32)
#include <esp_heap_caps.h>
#endif
// Functions to access a file on the SD card
File myfile;
FS *_fs;

void *myOpen(const char *filename, int32_t *size) {
    // Serial.printf("Attempting to open %s\n", filename);
    myfile = _fs->open(filename);
    *size = myfile.size();
    return &myfile;
}
void myClose(void *handle) {
    if (myfile) myfile.close();
}
int32_t myRead(PNGFILE *handle, uint8_t *buffer, int32_t length) {
    if (!myfile) return 0;
    return myfile.read(buffer, length);
}
int32_t mySeek(PNGFILE *handle, int32_t position) {
    if (!myfile) return 0;
    return myfile.seek(position);
}
// Function to draw pixels to the display
int16_t xpos = 0;
int16_t ypos = 0;
int PNGDraw(PNGDRAW *pDraw) {
    uint16_t usPixels[MAX_IMAGE_WIDTH];
    // static uint16_t dmaBuffer[MAX_IMAGE_WIDTH]; // static so buffer persists after fn exit
    uint8_t r = ((uint16_t)bruceConfig.bgColor & 0xF800) >> 8;
    uint8_t g = ((uint16_t)bruceConfig.bgColor & 0x07E0) >> 3;
    uint8_t b = ((uint16_t)bruceConfig.bgColor & 0x001F) << 3;
    png->getLineAsRGB565(pDraw, usPixels, PNG_RGB565_BIG_ENDIAN, b << 16 | g << 8 | r);
    if (!pngCacheOnly) {
        tft.drawPixel(0, 0, 0);
        tft.drawPixel(0, 0, 0);
        tft.pushImage(xpos, ypos + pDraw->y, pDraw->iWidth, 1, usPixels);
    }
    if (pngBinOut) { pngBinOut->write((uint8_t *)usPixels, pDraw->iWidth * sizeof(uint16_t)); }
    return 1;
}

// Build a cache path alongside the PNG: <dir>/tmp/<basename>.bin
static String buildPngBinPath(const String &pngPath) {
    int slash = pngPath.lastIndexOf('/');
    String dir = (slash >= 0) ? pngPath.substring(0, slash) : "";
    String name = pngPath.substring(slash + 1);
    int dot = name.lastIndexOf('.');
    if (dot > 0) name = name.substring(0, dot);

    String tmpDir = dir.length() ? dir + "/tmp" : "/tmp";
    if (!tmpDir.startsWith("/")) tmpDir = "/" + tmpDir;

    return tmpDir + "/" + name + ".bin";
}

static bool ensureTmpDir(FS &fs, const String &binPath) {
    int slash = binPath.lastIndexOf('/');
    if (slash < 0) return false;
    String dir = binPath.substring(0, slash);
    if (fs.exists(dir)) return true;
    return fs.mkdir(dir);
}

// Render a previously cached BIN (RGB565 LE with 2-byte width/height header)
static bool drawPngBin(FS &fs, const String &binPath, int x, int y, bool center) {
    File f = fs.open(binPath, FILE_READ);
    if (!f) return false;

    uint16_t w = 0, h = 0;
    if (f.read((uint8_t *)&w, sizeof(uint16_t)) != sizeof(uint16_t) ||
        f.read((uint8_t *)&h, sizeof(uint16_t)) != sizeof(uint16_t)) {
        f.close();
        return false;
    }

    if (center) {
        x = x + (tftWidth - w) / 2;
        y = y + (tftHeight - h) / 2;
    }

    if (x >= tft.width() || y >= tft.height()) {
        f.close();
        return false;
    }

    std::unique_ptr<uint16_t[]> line(new (std::nothrow) uint16_t[w]);
    if (!line) {
        f.close();
        return false;
    }

    size_t rowBytes = w * sizeof(uint16_t);
    for (uint16_t row = 0; row < h; ++row) {
        if (f.read((uint8_t *)line.get(), rowBytes) != rowBytes) {
            f.close();
            return false;
        }
        tft.pushImage(x, y + row, w, 1, line.get());
    }

    f.close();
    return true;
}

bool drawPNG(FS &fs, const String &filename, int x, int y, bool center) {
    if ((x >= tft.width()) || (y >= tft.height())) return false;
    _fs = &fs;
    uint32_t dt = millis();

    String binPath = buildPngBinPath(filename);
    if (fs.exists(binPath)) {
        if (pngCacheOnly) return true; // cache already ready
        if (drawPngBin(fs, binPath, x, y, center)) return true;
        fs.remove(binPath); // stale cache, fall back to decode
    }

    // Allocate decoder only while drawing, then release to keep RAM available for Wi-Fi/AP usage
#if defined(ESP32)
    bool usedHeapCaps = true;
    void *mem = psramFound() ? heap_caps_malloc(sizeof(PNG), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                             : heap_caps_malloc(sizeof(PNG), MALLOC_CAP_8BIT);
    if (!mem) {
        mem = malloc(sizeof(PNG));
        usedHeapCaps = false;
    }
#else
    void *mem = malloc(sizeof(PNG));
#endif
#if !defined(ESP32)
    bool usedHeapCaps = false;
#endif

    if (!mem) {
        Serial.println("Fail alloc PNG!");
        bruceConfig.theme.label = true;
        return false;
    }

    png = new (mem) PNG();
    int16_t rc = png->open(filename.c_str(), myOpen, myClose, myRead, mySeek, PNGDraw);
    if (rc == PNG_SUCCESS) {
        // Serial.printf("image specs: (%d x %d), %d bpp, pixel type: %d\n", png->getWidth(),
        // png->getHeight(), png->getBpp(), png->getPixelType());

        File binFile;
        if (ensureTmpDir(fs, binPath)) {
            binFile = fs.open(binPath, FILE_WRITE);
            if (binFile) {
                uint16_t w = png->getWidth();
                uint16_t h = png->getHeight();
                binFile.write((uint8_t *)&w, sizeof(uint16_t));
                binFile.write((uint8_t *)&h, sizeof(uint16_t));
                pngBinOut = &binFile;
            }
        }

        if (center) {
            xpos = x + (tftWidth - png->getWidth()) / 2;
            ypos = y + (tftHeight - png->getHeight()) / 2;
        }

        if (png->getWidth() > MAX_IMAGE_WIDTH) {
            Serial.println("Image too wide for allocated line buffer size!");
        } else {
            rc = png->decode(NULL, 0);
            png->close();
        }

        if (pngBinOut) {
            pngBinOut->close();
            pngBinOut = nullptr;
        } else {
            if (fs.exists(binPath) && rc != PNG_SUCCESS) fs.remove(binPath);
        }
        if (rc != PNG_SUCCESS && fs.exists(binPath)) { fs.remove(binPath); }

        // How long did rendering take...
        Serial.print("PNG Loaded in ");
        Serial.print(millis() - dt);
        Serial.println("ms");
    } else {
        // Decode/open failed, ensure no stale cache
        if (fs.exists(binPath)) fs.remove(binPath);
    }

    // Destroy placement-new object and free memory so RAM is available after rendering
    png->~PNG();
#if defined(ESP32)
    if (usedHeapCaps) heap_caps_free(mem);
    else free(mem);
#else
    free(mem);
#endif
    png = nullptr;

    return rc == PNG_SUCCESS;
}

// Prepare (or verify) the cached BIN for a PNG without rendering it on screen
bool preparePngBin(FS &fs, const String &filename) {
    bool previous = pngCacheOnly;
    pngCacheOnly = true;
    bool ok = drawPNG(fs, filename, 0, 0, false);
    pngCacheOnly = previous;
    return ok;
}
#else
bool preparePngBin(FS &fs, const String &filename) {
    log_w("PNG: Not supported in this version");
    return true;
}
bool drawPNG(FS &fs, const String &filename, int x, int y, bool center) {
    log_w("PNG: Not supported in this version");
    return false;
}
#endif
