#pragma once

struct Board {
    static Board& GetInstance() {
        static Board board;
        return board;
    }
    bool GetBatteryLevel(int& level, bool& charging, bool& discharging) {
        level = 82;
        charging = false;
        discharging = true;
        return true;
    }
};
