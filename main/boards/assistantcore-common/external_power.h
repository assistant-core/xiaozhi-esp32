#ifndef EXTERNAL_POWER_H
#define EXTERNAL_POWER_H

#include <cstdint>

// Is a cable powering the board? The only signal is the charger's status pin,
// low while charging. It goes high again when the battery is full, which looks
// the same as pulling the cable. So a battery that reads full counts as on the
// cable, until it has clearly drained.
//
// The price: unplugged with a full battery, the board keeps its screen on
// until the level drops below kDrainedLevel, and only then counts idle time.
class ExternalPower {
public:
    // A level older than this says nothing: reads fail while Wi-Fi holds ADC2.
    static constexpr int64_t kMaxReadingAgeUs = 5 * 60 * 1000000LL;
    static constexpr int kFullLevel = 95;     // about 4.12 V
    static constexpr int kDrainedLevel = 90;  // about 4.07 V, above a usual recharge at 4.05 V

    // reading_us: when level was read, 0 for never. Returns true when the
    // answer of connected() changed.
    bool Update(bool charging, int level, int64_t reading_us, int64_t now_us) {
        const bool known = reading_us != 0 && now_us - reading_us <= kMaxReadingAgeUs;
        full_ = known && level >= (full_ ? kDrainedLevel : kFullLevel);
        const bool connected = charging || full_;
        const bool changed = connected != connected_;
        connected_ = connected;
        return changed;
    }

    bool connected() const { return connected_; }

private:
    bool full_ = false;
    bool connected_ = false;
};

#endif  // EXTERNAL_POWER_H
