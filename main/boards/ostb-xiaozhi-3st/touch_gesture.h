#ifndef TOUCH_GESTURE_H
#define TOUCH_GESTURE_H

#include <cstdint>

// Turns the polled touch state into gestures: a double tap, and a hold that
// starts and ends. A touch that only woke the screen or silenced an alarm is
// neither a tap nor a hold.
class TouchGesture {
public:
    static constexpr int64_t kTapMaxUs = 300 * 1000;        // longer is not a tap
    static constexpr int64_t kDoubleTapGapUs = 400 * 1000;  // release to next press
    static constexpr int64_t kHoldUs = 500 * 1000;
    // A release the controller never reports must not keep the microphone open.
    static constexpr int64_t kHoldMaxUs = 60 * 1000 * 1000;

    enum class Event { kNone, kPress, kDoubleTap, kHoldStart, kHoldEnd };

    // Call on every poll. After kPress, call IgnorePress() if the touch was
    // used up by waking the device.
    Event Update(bool touched, int64_t now_us) {
        if (touched && !touched_) {
            touched_ = true;
            ignored_ = false;
            press_us_ = now_us;
            return Event::kPress;
        }
        if (touched) {
            if (holding_ && now_us - press_us_ >= kHoldMaxUs) {
                holding_ = false;
                return Event::kHoldEnd;
            }
            if (!holding_ && !ignored_ && now_us - press_us_ >= kHoldUs) {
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
        if (ignored_ || now_us - press_us_ > kTapMaxUs) {
            tap_release_us_ = 0;
        } else if (tap_release_us_ != 0 && press_us_ - tap_release_us_ <= kDoubleTapGapUs) {
            tap_release_us_ = 0;
            return Event::kDoubleTap;
        } else {
            tap_release_us_ = now_us;
        }
        return Event::kNone;
    }

    void IgnorePress() { ignored_ = true; }

private:
    bool touched_ = false;
    bool ignored_ = false;
    bool holding_ = false;
    int64_t press_us_ = 0;
    int64_t tap_release_us_ = 0;  // a first tap waiting for its second, or 0
};

#endif  // TOUCH_GESTURE_H
