#include "rf_peerchat.h"

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/utils.h"
#include "rf_utils.h"
#include <ELECHOUSE_CC1101_SRC_DRV.h>
#include <globals.h>
#include <vector>

// Packet format: 'B' 'R' seq text...  (variable-length packet mode, CRC on)
#define PEER_MAGIC0 'B'
#define PEER_MAGIC1 'R'
#define PEER_MAX_TEXT 48
#define PEER_MAX_MSGS 6

void rf_peer_chat() {
    if (bruceConfigPins.rfModule != CC1101_SPI_MODULE) {
        displayError("Peer Chat needs CC1101!", true);
        return;
    }

    static const float FREQS[] = {315.0f, 390.0f, 433.92f, 868.3f, 915.0f};
    float freq = bruceConfigPins.rfFreq;
    if (freq < 280 || freq > 928) freq = 433.92f;
    int freqIdx = 2;
    for (int i = 0; i < 5; i++)
        if (fabsf(FREQS[i] - freq) < 0.01f) freqIdx = i;

    if (!initRfModule("rx", freq)) {
        displayError("CC1101 init failed", true);
        return;
    }
    setMHZ(freq); // also drives the T-Embed antenna switch

    // Packet-mode setup on top of Bruce's radio init (GFSK + sync + CRC).
    ELECHOUSE_cc1101.setModulation(1); // GFSK (OOK presets cannot do packet sync)
    ELECHOUSE_cc1101.setDeviation(47.6);
    ELECHOUSE_cc1101.setDRate(9.6);
    ELECHOUSE_cc1101.setSyncWord(0x42, 0x52); // "BR"
    ELECHOUSE_cc1101.setLengthConfig(1);      // variable packet length
    ELECHOUSE_cc1101.setCrc(true);
    ELECHOUSE_cc1101.setAppendStatus(true); // ReceiveData() reads 2 status bytes
    ELECHOUSE_cc1101.setAddr(0);
    ELECHOUSE_cc1101.SetRx();

    std::vector<String> messages;
    uint8_t seq = 0;

    auto drawScreen = [&]() {
        tft.fillScreen(bruceConfig.bgColor);
        drawMainBorderWithTitle("Peer Chat");
        tft.setTextSize(FP);
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.setCursor(12, BORDER_PAD_Y + FM * LH + 6);
        tft.printf("%.2f MHz", freq);
        int y = BORDER_PAD_Y + FM * LH + 26;
        tft.setTextSize(FM);
        for (auto &msg : messages) {
            tft.setCursor(12, y);
            tft.print(msg.substring(0, 28));
            y += LH * FM + 3;
            if (y > tftHeight - BORDER_PAD_Y - LH * FM - 4) break;
        }
        tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
        tft.setTextSize(FP);
        tft.setCursor(12, tftHeight - BORDER_PAD_Y - LH * FP - 2);
        tft.print("rotate: freq   OK: send   Esc: exit");
    };

    drawScreen();

    while (true) {
        if (check(EscPress)) break;

        if (check(NextPress) || check(PrevPress)) {
            freqIdx = (freqIdx + 1) % 5;
            freq = FREQS[freqIdx];
            setMHZ(freq);
            ELECHOUSE_cc1101.SetRx();
            drawScreen();
        }

        if (ELECHOUSE_cc1101.CheckRxFifo(0)) {
            byte buf[64];
            byte len = ELECHOUSE_cc1101.ReceiveData(buf);
            if (len >= 3 && buf[0] == PEER_MAGIC0 && buf[1] == PEER_MAGIC1 && ELECHOUSE_cc1101.CheckCRC()) {
                String text;
                for (byte i = 3; i < len; i++) text += (char)buf[i];
                text += " (" + String(ELECHOUSE_cc1101.getRssi()) + "dBm)";
                messages.push_back("< " + text);
                if ((int)messages.size() > PEER_MAX_MSGS) messages.erase(messages.begin());
                drawScreen();
            }
        }

        if (check(SelPress)) {
            String text = keyboard("Message:", PEER_MAX_TEXT);
            if (text != "\x1B") {
                text.trim();
                if (!text.isEmpty()) {
                    byte pkt[3 + PEER_MAX_TEXT];
                    pkt[0] = PEER_MAGIC0;
                    pkt[1] = PEER_MAGIC1;
                    pkt[2] = seq++;
                    int n = min((int)text.length(), PEER_MAX_TEXT);
                    memcpy(pkt + 3, text.c_str(), n);
                    ELECHOUSE_cc1101.SendData(pkt, (byte)(3 + n));
                    ELECHOUSE_cc1101.SetRx();
                    messages.push_back("> " + text.substring(0, PEER_MAX_TEXT));
                    if ((int)messages.size() > PEER_MAX_MSGS) messages.erase(messages.begin());
                    drawScreen();
                }
            }
        }
        delay(20);
    }

    deinitRfModule();
    tft.fillScreen(bruceConfig.bgColor);
}
