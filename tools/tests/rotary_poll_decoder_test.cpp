#include "../../src/hal/inputs/rotary_poll_decoder.h"
#include <cassert>
#include <cstdio>
int main() {
    RotaryPollDecoder wheel;
    int checks = 0;
    auto expect = [&](int32_t actual, int32_t wanted) { assert(actual == wanted); ++checks; };
    const uint8_t cw[4] = {1,3,0,2};
    const uint8_t ccw[4] = {2,0,3,1};
    for (uint8_t initial = 0; initial < 4; ++initial) {
        for (int dir = -1; dir <= 1; dir += 2) {
            const uint8_t *forward = dir > 0 ? cw : ccw;
            const uint8_t *reverse = dir > 0 ? ccw : cw;
            wheel.begin(initial, 2);
            uint8_t ab = initial;
            if (ab == 1 || ab == 2) { ab = forward[ab]; expect(wheel.sample(ab), 0); }
            for (int i = 0; i < 10; ++i) {
                expect(wheel.sample(forward[ab]), 0); expect(wheel.sample(ab), 0);
                uint8_t other = forward[forward[ab]];
                expect(wheel.sample(forward[ab]), 0); expect(wheel.sample(other), dir);
                expect(wheel.sample(reverse[other]), dir); expect(wheel.sample(other), dir);
                expect(wheel.sample(reverse[other]), dir); expect(wheel.sample(ab), 0);
            }
            // Missed sample at either stable or intermediate phase.
            expect(wheel.sample(ab ^ 3), 0); ab ^= 3;
            expect(wheel.sample(forward[ab]), 0); ab = forward[ab];
            expect(wheel.sample(ab ^ 3), 0); ab ^= 3;
            ab = forward[ab]; expect(wheel.sample(ab), 0);
            ab = forward[ab]; expect(wheel.sample(ab), 0);
            ab = forward[ab]; expect(wheel.sample(ab), dir);
            for (int i = 0; i < 32; ++i) {
                ab = forward[ab]; expect(wheel.sample(ab), dir * (1 + (i+1)/2));
            }
            for (int i = 0; i < 34; ++i) {
                ab = reverse[ab]; expect(wheel.sample(ab), dir * (17 - (i+1)/2));
            }
            // FOUR modes retain V2 counting behavior.
            wheel.begin(initial, 4); ab = initial;
            for (int i = 1; i <= 16; ++i) { ab = forward[ab]; expect(wheel.sample(ab), dir * (i/4)); }
            for (int i = 1; i <= 16; ++i) { ab = reverse[ab]; expect(wheel.sample(ab), dir * (4-i/4)); }
        }
    }
    std::printf("%d checks passed\n", checks);
}
