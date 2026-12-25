#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct AlarmService {
    struct Upcoming {
        bool timer;
        int64_t due_us;
        int hour, minute;
        uint8_t days;
        std::string label;
    };
    static AlarmService& GetInstance() {
        static AlarmService service;
        return service;
    }
    bool ringing = false;
    bool IsRinging() const { return ringing; }
    std::vector<Upcoming> GetUpcoming() { return {}; }
    std::optional<Upcoming> GetNext() { return std::nullopt; }
};
