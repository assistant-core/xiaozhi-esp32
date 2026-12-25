#ifndef TOUCH_GESTURE_H
#define TOUCH_GESTURE_H

#include <cstdint>
#include <cstdlib>

// Turns the polled touch state into gestures: a tap, a double tap, a hold that starts
// and ends, and a swipe in one of four directions. A touch that only woke the
// screen or silenced an alarm is none of them. A finger that moves is not
// tapping or holding: two quick swipes are no double tap, and a slow swipe does
// not open the microphone. Once a hold has started, moving does not end it.
class TouchGesture {
public:
    static constexpr int64_t kTapMaxUs = 300 * 1000;        // longer is not a tap
    static constexpr int64_t kDoubleTapGapUs = 400 * 1000;  // release to next press
    static constexpr int64_t kHoldUs = 500 * 1000;
    // A release the controller never reports must not keep the microphone open.
    static constexpr int64_t kHoldMaxUs = 60 * 1000 * 1000;
    static constexpr int kMovedPx = 20;  // a resting finger wanders less
    static constexpr int kSwipePx = 45;  // of a 296 x 240 px screen

    enum class Event {
        kNone,
        kPress,
        kTap,  // let go before a hold, and not the second of a double tap
        kDoubleTap,
        kHoldStart,
        kHoldEnd,
        kSwipeLeft,
        kSwipeRight,
        kSwipeUp,
        kSwipeDown,
    };

    // Call on every poll; x and y count only while touched. After kPress, call
    // IgnorePress() if the touch was used up by waking the device.
    Event Update(bool touched, int64_t now_us, int x = 0, int y = 0) {
        if (touched && !touched_) {
            touched_ = true;
            ignored_ = false;
            moved_ = false;
            press_us_ = now_us;
            press_x_ = x;
            press_y_ = y;
            return Event::kPress;
        }
        if (touched) {
            if (holding_ && now_us - press_us_ >= kHoldMaxUs) {
                holding_ = false;
                return Event::kHoldEnd;
            }
            if (holding_ || ignored_) {
                return Event::kNone;
            }
            const int dx = x - press_x_;
            const int dy = y - press_y_;
            if (std::abs(dx) >= kMovedPx || std::abs(dy) >= kMovedPx) {
                moved_ = true;
            }
            // Clearly one way: at least 1.5 times as far as the other.
            if (std::abs(dx) >= kSwipePx && 2 * std::abs(dx) >= 3 * std::abs(dy)) {
                ignored_ = true;  // one swipe per touch
                return dx < 0 ? Event::kSwipeLeft : Event::kSwipeRight;
            }
            if (std::abs(dy) >= kSwipePx && 2 * std::abs(dy) >= 3 * std::abs(dx)) {
                ignored_ = true;
                return dy < 0 ? Event::kSwipeUp : Event::kSwipeDown;
            }
            if (!moved_ && now_us - press_us_ >= kHoldUs) {
                holding_ = true;
                ignored_ = true;  // one hold per touch
                tap_release_us_ = 0;
                return Event::kHoldStart;
            }
            return Event::kNone;
        }
        if (!touched_) {
            return Event::kNone;
        }
        touched_ = false;
        if (holding_) {
            holding_ = false;
            return Event::kHoldEnd;
        }
        if (ignored_ || moved_) {
            tap_release_us_ = 0;
            return Event::kNone;
        }
        if (now_us - press_us_ > kTapMaxUs) {
            tap_release_us_ = 0;
        } else if (tap_release_us_ != 0 && press_us_ - tap_release_us_ <= kDoubleTapGapUs) {
            tap_release_us_ = 0;
            return Event::kDoubleTap;
        } else {
            tap_release_us_ = now_us;
        }
        return Event::kTap;
    }

    void IgnorePress() { ignored_ = true; }

    // Call after kTap if it did something: the next tap is then a first one.
    void UseTap() { tap_release_us_ = 0; }

private:
    bool touched_ = false;
    bool ignored_ = false;
    bool holding_ = false;
    bool moved_ = false;
    int press_x_ = 0;
    int press_y_ = 0;
    int64_t press_us_ = 0;
    int64_t tap_release_us_ = 0;  // a first tap waiting for its second, or 0
};

#endif  // TOUCH_GESTURE_H
