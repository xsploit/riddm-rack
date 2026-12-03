#pragma once

#include "RackVoiceGate.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace quartet_reference {

struct ChorusControls {
    float delay{}, depth{}, rate{}, feedback{}, width{1.f}, mix{1.f};
    bool stereoInput{};
};

class Chorus {
public:
    void prepare(double rate, ChorusControls controls) {
        sampleRate_ = static_cast<float>(rate);
        configure(controls);
        reset();
    }

    void reset() {
        left_.fill(0.f);
        right_.fill(0.f);
        write_ = 0;
        position_ = 0;
        phase_ = 0.f;
        resume();
    }

    void resume() noexcept {
        leftWet_ = rightWet_ = 0.f;
        initial_ = true;
    }

    void configure(ChorusControls controls) {
        delaySeconds_ = .001f + .029f * normalized(controls.delay);
        depth_ = .9f * normalized(controls.depth);
        rateHz_ = static_cast<float>(.1 * std::pow(50., normalized(controls.rate)));
        feedback_ = .8f * normalized(controls.feedback);
        mixTarget_ = normalized(controls.mix);
        widthTarget_ = normalized(controls.width);
        stereoInput_ = controls.stereoInput;
    }

    std::array<float, 2> process(float dryLeft, float dryRight) {
        if (position_ == 0)
            beginBlock();

        const float mono = .35f * (dryLeft + dryRight);
        const float inputLeft = stereoInput_ ? .7f * dryLeft : mono;
        const float inputRight = stereoInput_ ? .7f * dryRight : mono;
        const float nextLeft = inputLeft + leftWet_ * feedback_;
        const float nextRight = inputRight + rightWet_ * feedback_;
        left_[write_ & mask] = nextLeft;
        right_[write_ & mask] = nextRight;
        leftWet_ = interpolate(left_, leftDelay_);
        rightWet_ = interpolate(right_, stereoInput_ ? leftDelay_ : rightDelay_);
        const float wetLeft = (stereoInput_ ? nextLeft : inputLeft) + leftWet_;
        const float wetRight = (stereoInput_ ? nextRight : inputRight) + rightWet_;
        const float center = .5f * (wetLeft + wetRight);
        const float wideLeft = (wetLeft - center) * width_ + center;
        const float wideRight = (wetRight - center) * width_ + center;
        const float outputLeft = (wideLeft - dryLeft) * mix_ + dryLeft;
        const float outputRight = (wideRight - dryRight) * mix_ + dryRight;

        leftDelay_ += leftStep_;
        if (!stereoInput_) rightDelay_ += rightStep_;
        width_ += widthStep_;
        mix_ += mixStep_;
        ++write_;
        position_ = (position_ + 1) & 63u;
        return {outputLeft, outputRight};
    }

private:
    static constexpr std::uint32_t ringSize = 8192;
    static constexpr std::uint32_t mask = ringSize - 1;
    using Ring = std::array<float, ringSize>;

    static float normalized(float value) { return std::clamp(value, 0.f, 1.f); }

    void beginBlock() {
        phase_ += 64.f * rateHz_ / sampleRate_;
        if (phase_ >= 1.f) phase_ -= 1.f;
        const float triangle = phase_ < .5f ? 4.f * phase_ - 1.f : 3.f - 4.f * phase_;
        const float modulation = ((delaySeconds_ * depth_) * triangle) * sampleRate_;
        const float center = delaySeconds_ * sampleRate_;
        const float leftTarget = center + modulation;
        const float rightTarget = center - modulation;
        if (initial_) {
            leftDelay_ = leftTarget;
            rightDelay_ = rightTarget;
            mix_ = mixTarget_;
            width_ = widthTarget_;
            initial_ = false;
        }
        leftStep_ = (leftTarget - leftDelay_) * (1.f / 64.f);
        rightStep_ = (rightTarget - rightDelay_) * (1.f / 64.f);
        mixStep_ = (mixTarget_ - mix_) * .001f;
        widthStep_ = (widthTarget_ - width_) * .001f;
    }

    float interpolate(const Ring& samples, float delay) const {
        const auto whole = static_cast<std::uint32_t>(delay);
        const auto index = write_ - whole;
        const float fraction = delay - static_cast<float>(whole);
        const float next = samples[(index + 1) & mask];
        const float here = samples[index & mask];
        const float prev = samples[(index - 1) & mask];
        const float prev2 = samples[(index - 2) & mask];
        const float third = ((here - prev) * 3.f + prev2) - next;
        const float second = (prev * 4.f + (next + next - here * 5.f)) - prev2;
        return (((third * fraction + second) * fraction + (prev - next)) * (fraction * .5f)) + here;
    }

    Ring left_{}, right_{};
    std::uint32_t write_{}, position_{};
    float sampleRate_{48000.f};
    float delaySeconds_{.001f}, depth_{}, rateHz_{.1f}, feedback_{};
    float leftDelay_{}, rightDelay_{}, leftStep_{}, rightStep_{};
    float mixTarget_{1.f}, widthTarget_{1.f}, mix_{}, width_{}, mixStep_{}, widthStep_{};
    float leftWet_{}, rightWet_{}, phase_{};
    bool stereoInput_{}, initial_{true};
};

class RackChorus {
public:
    using Block = grainrelay::RackVoiceGate::Block;

    void prepare(double sampleRate) {
        chorus_.prepare(sampleRate,{});
        gate_.prepare(sampleRate);
        active_ = renderedLastSlice_ = false;
    }

    void deactivate() noexcept { active_ = false; }

    void resolveIdleOutput(Block& left, Block& right, float idle) const {
        if (!renderedLastSlice_ || !gate_.laneActive(0)) left.fill(idle);
        if (!renderedLastSlice_ || !gate_.laneActive(1)) right.fill(idle);
    }

    void process(Block& left, Block& right, const ChorusControls& settings) {
        if (!active_) {
            chorus_.reset();
            gate_.restart();
            active_ = true;
        }
        chorus_.configure(settings);
        const bool continuous = renderedLastSlice_;
        renderedLastSlice_ = false;
        gate_.process(left,right,[&] {
            // After a gap, the rack snaps the ramps and clears the per-tap feedback.
            if (!continuous) chorus_.resume();
            renderedLastSlice_ = true;
            for (std::size_t frame = 0; frame < left.size(); ++frame) {
                const auto [wetLeft, wetRight] = chorus_.process(left[frame], right[frame]);
                left[frame] = wetLeft;
                right[frame] = wetRight;
            }
        });
    }

private:
    Chorus chorus_;
    grainrelay::RackVoiceGate gate_;
    bool active_ = false;
    bool renderedLastSlice_ = false;
};

}
