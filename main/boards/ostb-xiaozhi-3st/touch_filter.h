#ifndef TOUCH_FILTER_H
#define TOUCH_FILTER_H

#include <cstdint>
#include <cstdlib>

// Turns what the touch controller reports on each poll into "a finger is down".
//
// Only a new press wakes the screen, so a touch that never ends would leave the
// board asleep for good. The filter ends such a touch: one the controller goes on
// reporting with no finger there, or one it stopped answering in.
class TouchFilter {
public:
    // Longer than the longest hold (TouchGesture::kHoldMaxUs).
    static constexpr int64_t kStuckUs = 65 * 1000 * 1000;
    static constexpr int kMaxFailures = 50;  // a second at the 20 ms poll of a touch
    static constexpr int kMovedPx = 20;

    // The first byte is the finger count. Some CST816 parts answer 0xFF while
    // idle, which is no finger.
    static bool IsTouch(uint8_t count) {
        return count != 0xFF && (count & 0x0F) >= 1 && (count & 0x0F) <= 2;
    }

    // Call on every poll that was read; x and y count only while touched.
    bool Update(bool touched, int64_t now_us, int x = 0, int y = 0) {
        failures_ = 0;
        if (!touched) {
            stuck_ = false;
        } else if (!IsStuck(now_us, x, y)) {
            x_ = x;
            y_ = y;
            lifted_once_ = false;
            return down_ = true;
        }
        // A moving finger can read as lifted for one poll: it takes two.
        down_ = down_ && !lifted_once_;
        lifted_once_ = true;
        return down_;
    }

    // Call on every poll that failed: the last state holds for a while.
    bool Failed() {
        if (++failures_ >= kMaxFailures) {
            down_ = false;
            stuck_ = false;
        }
        return down_;
    }

    // The controller reports a finger that is not there.
    bool stuck() const { return stuck_; }
    int failures() const { return failures_; }  // in a row
    // Where the finger is, or was last.
    int x() const { return x_; }
    int y() const { return y_; }

private:
    bool IsStuck(int64_t now_us, int x, int y) {
        if (stuck_) {
            // A real finger lands somewhere else.
            stuck_ = std::abs(x - x_) < kMovedPx && std::abs(y - y_) < kMovedPx;
            since_us_ = now_us;
        } else if (!down_) {
            since_us_ = now_us;
        } else {
            stuck_ = now_us - since_us_ >= kStuckUs;
        }
        return stuck_;
    }

    bool down_ = false;
    bool stuck_ = false;
    bool lifted_once_ = false;
    int failures_ = 0;
    int x_ = 0;
    int y_ = 0;
    int64_t since_us_ = 0;
};

#endif  // TOUCH_FILTER_H
