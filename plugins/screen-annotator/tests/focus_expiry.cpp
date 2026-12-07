#include "../src/focus_expiry.h"

#include <cassert>

using namespace std::chrono_literals;

int main() {
    const FocusExpiry::Clock::time_point start{};

    FocusExpiry never_focused;
    assert(!never_focused.update(false, start));
    assert(!never_focused.update(false, start + 9min + 59s));
    assert(never_focused.update(false, start + 10min));

    FocusExpiry focus_returned;
    assert(!focus_returned.update(false, start));
    assert(!focus_returned.update(true, start + 9min));
    assert(!focus_returned.update(true, start + 30min));
    assert(!focus_returned.update(false, start + 32min));
    assert(!focus_returned.update(false, start + 41min + 59s));
    assert(focus_returned.update(false, start + 42min));

    FocusExpiry late_focus;
    assert(!late_focus.update(false, start));
    assert(late_focus.update(true, start + 10min));
}
