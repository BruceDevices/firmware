#pragma once
#include <stdint.h>

// Keep V2 full-detent validation, but anchor TWO03 to its real latch
// states (00 and 11), rather than to an arbitrary sampled starting phase.
class RotaryPollDecoder {
public:
    void begin(uint8_t ab, uint8_t stepsPerDetent = 2) {
        previous_ = ab & 3;
        divisor_ = stepsPerDetent ? stepsPerDetent : 2;
        partial_ = 0;
        position_ = 0;
        aligned_ = isLatch(previous_);
    }

    int32_t sample(uint8_t ab) {
        static constexpr int8_t transitions[16] = {
             0,  1, -1,  0,
            -1,  0,  0,  1,
             1,  0,  0, -1,
             0, -1,  1,  0
        };
        ab &= 3;
        if (ab == previous_) return position_;
        const int8_t delta = transitions[(previous_ << 2) | ab];
        previous_ = ab;
        if (divisor_ == 2) {
            if (!delta) {
                // Ambiguous movement: never invent a direction. Re-anchor
                // at the next physical latch, without carrying half a step.
                partial_ = 0;
                aligned_ = isLatch(ab);
                return position_;
            }
            if (aligned_) partial_ += delta;
            if (isLatch(ab)) {
                if (aligned_ && partial_ == 2) ++position_;
                else if (aligned_ && partial_ == -2) --position_;
                partial_ = 0;
                aligned_ = true;
            }
            return position_;
        }
        // Preserve V2 behavior for other latch modes.
        if (!delta) { partial_ = 0; return position_; }
        partial_ += delta;
        if (partial_ >= divisor_) { ++position_; partial_ -= divisor_; }
        else if (partial_ <= -divisor_) { --position_; partial_ += divisor_; }
        return position_;
    }

private:
    static bool isLatch(uint8_t ab) { return ab == 0 || ab == 3; }
    uint8_t previous_ = 0;
    int32_t divisor_ = 2;
    int32_t partial_ = 0;
    int32_t position_ = 0;
    bool aligned_ = false;
};
