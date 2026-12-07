#pragma once

#include <chrono>
#include <optional>

class FocusExpiry {
public:
    using Clock = std::chrono::steady_clock;

    bool update(bool focused, Clock::time_point now) {
        if (unfocused_since_ && now - *unfocused_since_ >= std::chrono::minutes(10)) return true;
        if (focused) unfocused_since_.reset();
        else if (!unfocused_since_) unfocused_since_ = now;
        return false;
    }

private:
    std::optional<Clock::time_point> unfocused_since_;
};
