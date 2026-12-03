#pragma once

#include <array>

namespace rv7000_reference {

inline int rackClearSlices(float rate) noexcept
{
    // RV7000 algorithms share the largest buffer, which Reverse determines.
    constexpr std::array durations {
        0.00964018144f, 0.00588858034f, 0.0127304783f, 0.00501885358f,
        0.00663161930f, 0.00820574630f, 0.0134649724f, 0.00765589764f,
        0.0287960880f, 0.0306900926f
    };
    int samples = 48 + 2 * static_cast<int>(rate * 4.0f);
    for (float duration : durations)
        samples += static_cast<int>(rate * duration);
    return (samples + 4999) / 5000;
}

} // namespace rv7000_reference
