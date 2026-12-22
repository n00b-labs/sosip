#pragma once

// Auto answer: an incoming call is answered kDelayMs after it arrives,
// unless it ends (or is answered by hand) first. Pure: the caller passes
// a millisecond clock.

#include <cstdint>

namespace sosip {

class AutoAnswer {
public:
    static constexpr std::int64_t kDelayMs = 1000;

    void arm(std::int64_t now_ms) {
        armed_ = true;
        due_at_ = now_ms + kDelayMs;
    }
    void cancel() { armed_ = false; }
    bool armed() const { return armed_; }
    // True once, when the delay has passed: the call should be answered now.
    bool fire(std::int64_t now_ms) {
        if (!armed_ || now_ms < due_at_)
            return false;
        armed_ = false;
        return true;
    }

private:
    bool armed_ = false;
    std::int64_t due_at_ = 0;
};

} // namespace sosip
