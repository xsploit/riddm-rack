#pragma once

#include "parameters.h"

namespace relay {

inline constexpr std::array rackMacroSources {
    rackRotary1, rackRotary2, rackRotary3, rackRotary4, rackSwitch1, rackSwitch2, modWheel,
};

// Keep the imported native integer ranges in the preset. Converting the endpoints
// first would change intermediate positions for signed, stepped and reversed ranges.
enum class RackMacroValue : unsigned { unit, signedByte, choice, bypass, power, fixed };
inline constexpr unsigned rackSelectorScale = 1u << 17;
inline constexpr unsigned rackRangeScale = 1u << 23;
inline constexpr int rackRangeBias = 128;
inline constexpr unsigned rackTargetMask = (1u << 10) - 1;
static_assert(paramCount < rackTargetMask);

inline bool hasRackMacros(const Parameters& p) {
    return p[rackRoute1] > 0.f;
}

inline float rackMacroValue(Param target, RackMacroValue kind, int raw) {
    switch (kind) {
        case RackMacroValue::unit: return raw / 127.f;
        case RackMacroValue::signedByte: return .5f + .5f * raw / (raw > 0 ? 63.f : 64.f);
        case RackMacroValue::choice: return raw / static_cast<float>(std::max(1, int(specs[target].steps)));
        case RackMacroValue::bypass: return raw == 1 ? 1.f : 0.f;
        case RackMacroValue::power: return (2 - raw) * .5f;
        case RackMacroValue::fixed: return raw * (1.f / 4194304.f);
    }
    return specs[target].initial;
}

template<class Set>
void applyRackMacro(const Parameters& p, Param source, float value, Set&& set) {
    if (!hasRackMacros(p)) return;
    const auto position = std::ranges::find(rackMacroSources, source);
    if (position == rackMacroSources.end()) return;
    const auto sourceIndex = static_cast<unsigned>(position - rackMacroSources.begin());
    const auto position127 = std::round(value * 127.f) / 127.;
    for (auto slot = static_cast<unsigned>(rackRoute1); slot <= rackRoute11; slot += 3) {
        const auto selector = static_cast<unsigned>(std::round(p[slot] * rackSelectorScale));
        if (!selector) break;
        if ((selector >> 10 & 7u) != sourceIndex) continue;
        const auto id = (selector & rackTargetMask);
        const auto kind = static_cast<RackMacroValue>(selector >> 13 & 7u);
        if (id == 0 || id > paramCount || kind > RackMacroValue::fixed) continue;
        const auto target = static_cast<Param>(id - 1);
        if (specs[target].hidden || std::ranges::find(rackMacroSources, target) != rackMacroSources.end()) continue;
        const auto minimum = static_cast<int>(std::round(p[slot + 1] * rackRangeScale)) - rackRangeBias;
        const auto maximum = static_cast<int>(std::round(p[slot + 2] * rackRangeScale)) - rackRangeBias;
        const auto distance = maximum - minimum;
        // Older imports set the rounding flag for classic stepped and power targets.
        // Their native descriptors truncate the interpolated distance.
        const bool classicDiscrete = kind == RackMacroValue::choice || kind == RackMacroValue::bypass ||
                                     kind == RackMacroValue::power;
        const double rounding = (selector >> 16) && !classicDiscrete ? .5 : 0.;
        const auto steps = static_cast<int>(std::abs(distance) * position127 + rounding);
        const auto raw = minimum + (distance < 0 ? -steps : steps);
        set(target, normalise(target, rackMacroValue(target, kind, raw)));
    }
}

template<class Set>
void applyRackMacro(const Parameters& p, Param source, Set&& set) {
    applyRackMacro(p,source,p[source],set);
}

} // namespace relay
