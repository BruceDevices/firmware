#include "modules/others/scp3008_game.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "modules/others/audio.h"
#include <globals.h>
#include <SD.h>

namespace {
static constexpr const char *SAVE_FILE = "/scp3008_save.txt";
static constexpr const char *BGM_MP3   = "/scp3008_bgm.mp3";
static constexpr const char *BGM_WAV   = "/scp3008_bgm.wav";
static constexpr int W = 16, H = 10;

static const uint8_t MAP[H][W] = {
    {1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1},
    {1,0,0,0,0,1,0,0,0,0,0,1,0,0,0,1},
    {1,0,1,1,0,0,0,1,1,0,0,0,0,1,0,1},
    {1,0,1,0,0,1,0,0,0,0,1,1,0,1,0,1},
    {1,0,0,0,0,0,0,1,0,0,0,0,0,0,0,1},
    {1,0,1,1,0,1,0,1,0,1,0,1,1,0,0,1},
    {1,0,0,0,0,1,0,0,0,1,0,0,0,0,0,1},
    {1,0,1,0,0,0,0,1,0,0,0,1,0,1,0,1},
    {1,0,0,0,1,0,0,0,0,0,0,0,0,0,0,1},
    {1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1}
};

struct Pt { int x, y; };

bool sdOk = false, night = false, over = false, bgm = false, dirty = true, running = false;
int day = 1, score = 0, step = 0;
Pt p{1, 1}, f{5, 5}, s[2]{{W - 2, H - 2}, {W - 2, 1}};
unsigned long tMove = 0, tAi = 0, tBgm = 0;

void ensureBgm() {
    if (!bruceConfig.soundEnabled || !sdOk) return;
    unsigned long now = millis();
    if (bgm && now - tBgm < 1500) return;
    tBgm = now;
    if (isAudioPlaying()) return;
    if (SD.exists(BGM_MP3)) bgm = playAudioFile(&SD, BGM_MP3, PLAYBACK_ASYNC);
    else if (SD.exists(BGM_WAV)) bgm = playAudioFile(&SD, BGM_WAV, PLAYBACK_ASYNC);
}

void saveState() {
    if (!sdOk) return;
    File out = SD.open(SAVE_FILE, FILE_WRITE);
    if (!out) return;
    out.printf("1 %d %d %d %d %d %d %d %d %d %d %d %d\n",
               day, score, step, night ? 1 : 0, p.x, p.y, f.x, f.y, s[0].x, s[0].y, s[1].x, s[1].y);
    out.close();
}

bool loadState() {
    if (!sdOk || !SD.exists(SAVE_FILE)) return false;
    File in = SD.open(SAVE_FILE, FILE_READ);
    if (!in) return false;
    if (in.parseInt() != 1) { in.close(); return false; }
    day = max(1, in.parseInt());
    score = max(0, in.parseInt());
    step = constrain(in.parseInt(), 0, 39);
    night = (in.parseInt() != 0);
    p = {constrain(in.parseInt(), 1, W - 2), constrain(in.parseInt(), 1, H - 2)};
    f = {constrain(in.parseInt(), 1, W - 2), constrain(in.parseInt(), 1, H - 2)};
    s[0] = {constrain(in.parseInt(), 1, W - 2), constrain(in.parseInt(), 1, H - 2)};
    s[1] = {constrain(in.parseInt(), 1, W - 2), constrain(in.parseInt(), 1, H - 2)};
    in.close();
    if (MAP[p.y][p.x]) p = {1, 1};
    return true;
}

void drawGame() {
    int tile = max(8, min(tftWidth / W, (tftHeight - 26) / H));
    int ox = (tftWidth - W * tile) / 2, oy = 16;
    uint16_t bgc = night ? 0x0000 : 0x2104;
    uint16_t wc  = night ? 0x0010 : 0x001F;
    uint16_t sc  = night ? 0xF800 : 0xFD20;

    tft.fillRect(0, 0, tftWidth, 15, 0x000F);
    tft.setTextSize(1);
    tft.setTextColor(0xFFFF, 0x000F);
    tft.setCursor(4, 4);
    tft.printf("3008 D:%d S:%d %s", day, score, night ? "NIGHT" : "DAY");

    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            tft.fillRect(ox + x * tile, oy + y * tile, tile - 1, tile - 1, MAP[y][x] ? wc : bgc);
        }
    }
    tft.fillCircle(ox + f.x * tile + tile / 2, oy + f.y * tile + tile / 2, max(2, tile / 3), 0xFFE0);
    for (int i = 0; i < 2; i++) {
        tft.fillRect(ox + s[i].x * tile + 2, oy + s[i].y * tile + 2, max(3, tile - 4), max(3, tile - 4), sc);
    }
    tft.fillRect(ox + p.x * tile + 2, oy + p.y * tile + 2, max(3, tile - 4), max(3, tile - 4), 0x07E0);

    tft.fillRect(0, tftHeight - 12, tftWidth, 12, 0x0000);
    tft.setCursor(4, tftHeight - 10);
    tft.print("OK:Luu  ESC:Thoat");
}
} // namespace

void scp3008_setup() {
    sdOk = (SD.cardType() != CARD_NONE);
    night = false; over = false; bgm = false; dirty = true; running = true;
    day = 1; score = 0; step = 0;
    p = {1, 1}; f = {5, 5};
    s[0] = {W - 2, H - 2}; s[1] = {W - 2, 1};
    tMove = millis(); tAi = millis(); tBgm = 0;
    setAudioPlaybackVolume(120);
    if (!loadState()) {
        do { f = {(int)random(1, W - 1), (int)random(1, H - 1)}; } while (MAP[f.y][f.x]);
    }
    tft.fillScreen(0x0000);
}

void scp3008_loop() {
    if (!running) return;
    ensureBgm();

    if (check(EscPress)) {
        saveState();
        stopAudioPlayback();
        running = false;
        return;
    }

    if (over) {
        if (dirty) {
            tft.fillRect(14, tftHeight / 2 - 22, tftWidth - 28, 44, 0x7800);
            tft.setTextColor(0xFFFF, 0x7800);
            tft.setCursor(22, tftHeight / 2 - 12);
            tft.printf("BI BAT! D:%d S:%d", day, score);
            tft.setCursor(22, tftHeight / 2 + 4);
            tft.print("OK:Choi lai  ESC:Thoat");
            dirty = false;
        }
        if (check(SelPress)) {
            day = 1; score = 0; step = 0; night = false; over = false; bgm = false;
            p = {1, 1}; s[0] = {W - 2, H - 2}; s[1] = {W - 2, 1};
            saveState();
            tft.fillScreen(0x0000);
            dirty = true;
        }
        delay(20);
        return;
    }

    if (check(SelPress)) saveState();

    unsigned long now = millis();
    if (now - tMove > 135) {
        Pt n = p; bool mv = false;
        if (check(UpPress)) { n.y--; mv = true; }
        else if (check(DownPress)) { n.y++; mv = true; }
        else if (check(PrevPress)) { n.x--; mv = true; }
        else if (check(NextPress)) { n.x++; mv = true; }
        if (mv && n.x >= 0 && n.x < W && n.y >= 0 && n.y < H && !MAP[n.y][n.x]) {
            p = n; tMove = now; dirty = true;
            if (p.x == f.x && p.y == f.y) {
                score++;
                do { f = {(int)random(1, W - 1), (int)random(1, H - 1)}; }
                while (MAP[f.y][f.x] || (f.x == p.x && f.y == p.y));
            }
        }
    }

    if (now - tAi > (unsigned long)(night ? 360 : 720)) {
        tAi = now;
        step = (step + 1) % 40;
        if (!step) day++;
        night = (step >= 22);
        dirty = true;
        for (int i = 0; i < 2; i++) {
            int dx = (p.x > s[i].x) - (p.x < s[i].x);
            int dy = (p.y > s[i].y) - (p.y < s[i].y);
            if (!night && random(100) < 60) { dx = random(-1, 2); dy = random(-1, 2); }
            if (s[i].x + dx >= 0 && s[i].x + dx < W && !MAP[s[i].y][s[i].x + dx]) s[i].x += dx;
            else if (s[i].y + dy >= 0 && s[i].y + dy < H && !MAP[s[i].y + dy][s[i].x]) s[i].y += dy;
            if (s[i].x == p.x && s[i].y == p.y) {
                over = true;
                saveState();
                stopAudioPlayback();
                bgm = false;
                if (bruceConfig.soundEnabled) playTone(160, 350, 2, PLAYBACK_ASYNC);
                break;
            }
        }
    }

    if (dirty) {
        drawGame();
        dirty = false;
    }
    delay(10);
}
