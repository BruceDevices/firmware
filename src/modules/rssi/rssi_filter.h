#ifndef __RSSI_FILTER_H__
#define __RSSI_FILTER_H__

#include <stdint.h>

class RssiFilter {
public:
    static constexpr int HISTORY_LEN = 120;
    static constexpr int RSSI_FLOOR = -95;
    static constexpr int RSSI_CEIL = -30;
    static constexpr uint32_t LOST_AFTER_MS = 3000;

    void reset() {
        hasValue_ = false;
        smoothed_ = RSSI_FLOOR;
        peak_ = RSSI_FLOOR;
        lastSeenMs_ = 0;
        head_ = 0;
        count_ = 0;
        totalSamples_ = 0;
        for (int i = 0; i < HISTORY_LEN; i++) history_[i] = RSSI_FLOOR;
    }

    RssiFilter() { reset(); }

    void feed(int avgRssi, int maxRssi, uint32_t nowMs) {
        if (avgRssi > 0 || avgRssi < -127) return;
        if (!hasValue_) {
            smoothed_ = (float)avgRssi;
            hasValue_ = true;
        } else {
            float alpha = (avgRssi > smoothed_) ? ALPHA_UP : ALPHA_DOWN;
            smoothed_ += alpha * ((float)avgRssi - smoothed_);
        }
        if (maxRssi > peak_) peak_ = maxRssi;
        lastSeenMs_ = nowMs;
        totalSamples_++;
    }

    void tick() {
        history_[head_] = (int8_t)(hasValue_ ? (int)(smoothed_ - (smoothed_ < 0 ? 0.5f : -0.5f)) : RSSI_FLOOR);
        head_ = (head_ + 1) % HISTORY_LEN;
        if (count_ < HISTORY_LEN) count_++;
    }

    bool hasSignal() const { return hasValue_; }

    bool isLost(uint32_t nowMs) const {
        if (!hasValue_) return true;
        return (uint32_t)(nowMs - lastSeenMs_) > LOST_AFTER_MS;
    }

    int smoothedDbm() const { return (int)(smoothed_ - (smoothed_ < 0 ? 0.5f : -0.5f)); }
    int peakDbm() const { return peak_; }
    uint32_t totalSamples() const { return totalSamples_; }
    uint32_t lastSeenMs() const { return lastSeenMs_; }

    int proximity() const {
        if (!hasValue_) return 0;
        float p = (smoothed_ - RSSI_FLOOR) * 100.0f / (float)(RSSI_CEIL - RSSI_FLOOR);
        if (p < 0.0f) p = 0.0f;
        if (p > 100.0f) p = 100.0f;
        return (int)p;
    }

    int historyCount() const { return count_; }

    int historyAt(int ageFromOldest) const {
        if (ageFromOldest < 0 || ageFromOldest >= count_) return RSSI_FLOOR;
        int start = (count_ < HISTORY_LEN) ? 0 : head_;
        return history_[(start + ageFromOldest) % HISTORY_LEN];
    }

    uint32_t clickIntervalMs() const {
        int p = proximity();
        return 900 - (uint32_t)p * 830 / 100;
    }

    uint32_t clickFreqHz() const { return 700 + (uint32_t)proximity() * 14; }

    void resetPeak() { peak_ = hasValue_ ? (int)smoothed_ : RSSI_FLOOR; }

private:
    static constexpr float ALPHA_UP = 0.45f;
    static constexpr float ALPHA_DOWN = 0.25f;

    bool hasValue_;
    float smoothed_;
    int peak_;
    uint32_t lastSeenMs_;
    uint32_t totalSamples_;
    int8_t history_[HISTORY_LEN];
    int head_;
    int count_;
};

#endif
