#pragma once

#include "Rv7000RoomEarly.hpp"
#include "Rv7000RoomModulation.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace rv7000_reference {

// Wet algorithm core. Controls describe the native 64-frame coefficient update.
class RoomWet {
public:
    using Audio = RoomEarly::Audio;
    using Group = Audio::value_type;
    static constexpr int ringCount = 12;

    struct LateControls {
        int modAmount;
        std::array<int,RoomModulation::lanes> baseDelay;
        int inputDelay;
        std::array<int,4> fixedSpan;
        float damping, gain, cross, diffusion;
    };

    struct Controls {
        RoomEarly::Controls early;
        LateControls late;
    };

    void prepare(const std::array<int,ringCount>& capacity, int initialModAmount, std::uint32_t seed = 0) {
        for (std::size_t i = 0; i < fixed_.size(); ++i)
            fixed_[i].resize(capacity[i < diffusionCount ? i : 9]);
        for (std::size_t i = 0; i < modulated_.size(); ++i)
            modulated_[i].resize(capacity[diffusionCount + i]);
        early_.prepare({capacity[10],capacity[11]});
        reset(initialModAmount, seed);
    }

    void reset(int initialModAmount, std::uint32_t seed = 0) noexcept {
        early_.reset();
        for (auto& ring : fixed_) std::fill(ring.begin(),ring.end(),1.e-8f);
        for (auto& ring : modulated_) std::fill(ring.begin(),ring.end(),1.e-8f);
        resetHeads();
        modulation_.reset(seed);
        modulation_.update(initialModAmount);
    }

    void resetHeads() noexcept {
        early_.resetHeads();
        fixedWrite_ = {};
        modulatedWrite_ = {};
        previous_ = {};
    }

    void tickModulation(int amount) noexcept { modulation_.update(amount); }

    void begin(const Controls& controls, bool updateModulation = true) {
        if (updateModulation) tickModulation(controls.late.modAmount);
        std::array<RoomModulation::Ring,RoomModulation::lanes> rings {};
        for (std::size_t i = 0; i < rings.size(); ++i) {
            rings[i] = {static_cast<int>(modulated_[i].size()),modulatedWrite_[i],controls.late.baseDelay[i]};
        }
        taps_ = modulation_.begin(rings);
    }

    Audio process(const Audio& input, const Controls& controls, Audio* measuredLate = nullptr) {
        const auto& settings = controls.late;
        std::array<Group,RoomModulation::lanes> filtered {};
        for (std::size_t lane = 0; lane < modulated_.size(); ++lane) {
            for (auto& sample : filtered[lane]) {
                previous_[lane] = taps_[lane].read(modulated_[lane].data()) + settings.damping * previous_[lane];
                sample = previous_[lane];
            }
        }

        Audio late {};
        for (std::size_t channel = 0; channel < late.size(); ++channel) {
            const int first = static_cast<int>(channel) * diffusionCount;
            for (std::size_t sample = 0; sample < RoomEarly::groupSize; ++sample) {
                late[channel][sample] = ((filtered[first][sample] + filtered[first+1][sample]) +
                                         filtered[first+2][sample]) * settings.gain;
            }
        }
        if (measuredLate) *measuredLate = late;

        auto diffused = early_.lateInput(settings.inputDelay,controls.early.ringSpan);
        const auto output = early_.process(input,late,controls.early);
        for (int stage = 0; stage < diffusionCount; ++stage) {
            auto& write = fixedWrite_[stage];
            auto& ring = fixed_[stage];
            for (auto& sample : diffused) {
                const float delayed = ring[write];
                const float value = sample - delayed * settings.diffusion;
                ring[write] = value;
                sample = value * settings.diffusion + delayed;
                if (++write == settings.fixedSpan[stage]) write = 0;
            }
        }

        Audio crossfeed {};
        auto& crossRing = fixed_[diffusionCount];
        auto& crossWrite = fixedWrite_[diffusionCount];
        for (std::size_t sample = 0; sample < diffused.size(); ++sample) {
            crossfeed[0][sample] = late[1][sample] * settings.cross + diffused[sample];
            crossfeed[1][sample] = late[0][sample] * settings.cross + crossRing[crossWrite];
            crossRing[crossWrite] = diffused[sample];
            if (++crossWrite == settings.fixedSpan[diffusionCount]) crossWrite = 0;
        }

        for (std::size_t lane = 0; lane < modulated_.size(); ++lane) {
            const auto& source = filtered[(lane+diffusionCount) % modulated_.size()];
            const auto& mix = crossfeed[lane/diffusionCount];
            auto& ring = modulated_[lane];
            auto& write = modulatedWrite_[lane];
            for (std::size_t sample = 0; sample < mix.size(); ++sample) {
                const float next = source[sample] * settings.gain + mix[sample];
                ring[write] = next;
                if (++write == static_cast<int>(ring.size())) {
                    ring[0] = next;
                    write = 1;
                }
            }
        }
        return output;
    }

private:
    static constexpr int diffusionCount = 3;
    std::array<std::vector<float>,diffusionCount+1> fixed_;
    std::array<std::vector<float>,RoomModulation::lanes> modulated_;
    std::array<int,diffusionCount+1> fixedWrite_ {};
    std::array<int,RoomModulation::lanes> modulatedWrite_ {};
    std::array<float,RoomModulation::lanes> previous_ {};
    std::array<RoomModulation::Tap,RoomModulation::lanes> taps_ {};
    RoomModulation modulation_;
    RoomEarly early_;
};

} // namespace rv7000_reference
