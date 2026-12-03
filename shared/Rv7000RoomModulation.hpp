#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

namespace rv7000_reference {

// Clock and interpolated taps for Room's six modulated delay lines.
// Delay rings retain their own sample write positions.
class RoomModulation {
public:
    static constexpr int lanes = 6;
    static constexpr int blockSize = 64;

    struct Ring {
        int frames;
        int writeFrame;
        int baseDelay;
    };

    struct Tap {
        int cursor;
        int step;
        int span;

        float read(const float* ring) {
            const int frame = cursor >> fractionalBits;
            const int phase = (cursor & (scale - 2)) >> 1;
            const float weight = static_cast<float>(phase) * (1.f / (scale / 2));
            const float sample = (1.f - weight) * ring[frame] + weight * ring[frame + 1];
            advance();
            return sample;
        }

        void advance() {
            cursor += step;
            if (cursor >= span) cursor -= span - 1;
        }
    };

    struct State {
        std::uint32_t seed;
        float target, value;
    };

    explicit RoomModulation(std::uint32_t seed = 0) { reset(seed); }

    void reset(std::uint32_t seed) {
        for (auto& lane : states_) {
            lane = {seed, 0.f, 0.f};
            seed += 12345u;
        }
    }

    void update(int amount) {
        const float depth = static_cast<float>(std::clamp(amount, 0, 127));
        for (auto& lane : states_) {
            lane.seed = lane.seed * 0x0bb38435u + 0x3619636bu;
            const float signedSeed = static_cast<float>(std::bit_cast<std::int32_t>(lane.seed));
            const float jitter = signedSeed * depth * 1.7599798007861267e-10f;
            lane.target = (jitter + signedSeed * 5.587935447692871e-09f) + lane.target * .9f;
        }
    }

    std::array<Tap, lanes> begin(const std::array<Ring, lanes>& rings) {
        std::array<Tap, lanes> taps {};
        for (int i = 0; i < lanes; ++i) {
            auto& lane = states_[i];
            const auto start = lane.value;
            lane.value = lane.target * .1f + lane.value * .9f;
            const auto ring = rings[i];
            const int base = ring.baseDelay * scale;
            const int oldOffset = std::max(4 * scale, base + static_cast<int>(start) * blockSize);
            const int newOffset = std::max(4 * scale, base + static_cast<int>(lane.value) * blockSize);
            const int span = (ring.frames - 1) * scale;
            int cursor = ring.writeFrame * scale - oldOffset;
            if (cursor < 0) cursor += span;
            else if (cursor >= span) cursor -= span;
            taps[i] = {cursor, scale + (oldOffset - newOffset) / blockSize, span};
        }
        return taps;
    }

    const auto& state() const { return states_; }

private:
    static constexpr int fractionalBits = 9;
    static constexpr int scale = 1 << fractionalBits;
    std::array<State, lanes> states_ {};
};

} // namespace rv7000_reference
