#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace grainrelay {

// Per-lane sleep gate used by rack effects with a shared stereo wake detector.
class RackVoiceGate {
public:
    static constexpr int blockSize = 64;
    using Block = std::array<float, blockSize>;

    void prepare(double sampleRate, int startupSlices = 16, float tailSeconds = 1.f) {
        startupLeft_ = startupSlices;
        initialSelector_ = startupSlices & 31;
        tailLength_ = static_cast<int>(sampleRate * tailSeconds / blockSize) + 1;
        restart();
    }

    void restart() noexcept {
        channels_ = {};
        selector_ = initialSelector_;
    }

    bool laneActive(std::size_t channel) const noexcept { return !channels_[channel].asleep; }

    template <class Render>
    void process(Block& left, Block& right, Render&& render) {
        if (startupLeft_ > 0) {
            --startupLeft_;
            left.fill(0.f);
            right.fill(0.f);
            return;
        }
        const bool inputActive = std::ranges::any_of(left, audible) || std::ranges::any_of(right, audible);
        if (inputActive) {
            for (auto& channel : channels_) channel.asleep = false;
        }
        if (!channels_[0].asleep || !channels_[1].asleep)
            render();

        const bool pollSilence = selector_ == 0;
        selector_ = (selector_ + 1) & 31;
        updateSleep(channels_[0],left,inputActive,pollSilence);
        updateSleep(channels_[1],right,inputActive,pollSilence);
    }

private:
    struct Channel {
        int tailLeft = 1000;
        bool asleep = false;
    };

    static bool audible(float sample) noexcept { return std::abs(sample) > 2.e-6f; }

    void updateSleep(Channel& channel, Block& output, bool inputActive, bool pollSilence) const {
        if (channel.asleep) {
            output.fill(0.f);
            return;
        }
        if (channel.tailLeft > 0) {
            if (inputActive || std::ranges::any_of(output,audible)) {
                channel.tailLeft = 0;
            } else {
                channel.asleep = --channel.tailLeft == 0;
            }
        } else if (pollSilence && std::ranges::none_of(output,audible)) {
            channel.tailLeft = tailLength_;
        }
    }

    std::array<Channel,2> channels_;
    int startupLeft_ = 0, tailLength_ = 0, selector_ = 0, initialSelector_ = 0;
};

} // namespace grainrelay
