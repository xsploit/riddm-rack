#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>

namespace relay {

struct StereoImagerControls {
    int lowWidth = -64;
    int highWidth = 0;
    int crossover = 54;
    int monitor = 0;
    bool separateHigh = false;
    bool enabled = true;
};

class StereoImager {
public:
    static constexpr std::size_t blockSize = 64;
    using AudioBlock = std::span<float, blockSize>;

    void prepare(double sampleRate) noexcept {
        rate_ = std::isfinite(sampleRate) && sampleRate > 0. ? static_cast<float>(sampleRate) : 44100.f;
        lastCrossover_ = -1;
        configure(controls_);
        reset();
    }

    void reset() noexcept {
        leftState_ = {};
        rightState_ = {};
    }

    void configure(StereoImagerControls controls) noexcept {
        controls.lowWidth = std::clamp(controls.lowWidth, -64, 63);
        controls.highWidth = std::clamp(controls.highWidth, -64, 63);
        controls.crossover = std::clamp(controls.crossover, 0, 127);
        controls.monitor = std::clamp(controls.monitor, 0, 2);
        controls_ = controls;
        low_.set(controls.lowWidth);
        high_.set(controls.highWidth);
        if (controls.crossover != lastCrossover_) {
            lastCrossover_ = controls.crossover;
            const float angle = std::exp(static_cast<float>(controls.crossover) * .032239001244306564f)
                * (628.3185424804688f / rate_);
            history_ = (2.f * std::cos(angle)) * std::exp(angle * -.6797145009040833f);
            feedback_ = std::exp(angle * -1.3594290018081665f);
            feed_ = (1.f - history_) + feedback_;
        }
    }

    void processBlock(AudioBlock left, AudioBlock right) noexcept {
        render(left, right, nullptr, nullptr);
    }

    void processBlock(AudioBlock left, AudioBlock right, AudioBlock separateLeft, AudioBlock separateRight) noexcept {
        render(left, right, separateLeft.data(), separateRight.data());
    }

private:
    struct StereoSample {
        float left;
        float right;
    };

    struct Width {
        float gain = 1.f;
        float cross = 0.f;
        bool widen = false;

        void set(int raw) noexcept {
            const float value = static_cast<float>(raw) * (1.f / 64.f);
            widen = raw > 0;
            gain = widen ? 1.f - value * .5f : 1.f + value * .5f;
            cross = widen ? value : value * -.5f;
        }

        StereoSample apply(float left, float right) const noexcept {
            const float leftScaled = left * gain;
            const float rightScaled = right * gain;
            if (widen) {
                const float adjustment = (left - right) * cross;
                return {leftScaled + adjustment, rightScaled - adjustment};
            }
            return {leftScaled + right * cross, rightScaled + left * cross};
        }
    };

    struct LowpassState {
        float current = 0.f;
        float previous = 0.f;
    };

    float lowpass(float sample, LowpassState& state) const noexcept {
        const float low = (sample * feed_ + state.current * history_) - state.previous * feedback_;
        state.previous = state.current;
        state.current = low;
        return low;
    }

    void render(AudioBlock left, AudioBlock right, float* separateLeft, float* separateRight) noexcept {
        if (!controls_.enabled) {
            if (separateLeft != nullptr) {
                std::fill_n(separateLeft, blockSize, 0.f);
                std::fill_n(separateRight, blockSize, 0.f);
            }
            return;
        }
        for (std::size_t i = 0; i < blockSize; ++i) {
            const float lowLeft = lowpass(left[i], leftState_);
            const float lowRight = lowpass(right[i], rightState_);
            const auto low = low_.apply(lowLeft, lowRight);
            const auto high = high_.apply(left[i] - lowLeft, right[i] - lowRight);
            if (controls_.monitor == 1) {
                left[i] = low.left;
                right[i] = low.right;
            } else if (controls_.monitor == 2) {
                left[i] = high.left;
                right[i] = high.right;
            } else {
                left[i] = low.left + high.left;
                right[i] = low.right + high.right;
            }
            if (separateLeft != nullptr) {
                const auto separate = controls_.separateHigh ? high : low;
                separateLeft[i] = separate.left;
                separateRight[i] = separate.right;
            }
        }
    }

    StereoImagerControls controls_ {};
    Width low_ {};
    Width high_ {};
    LowpassState leftState_ {};
    LowpassState rightState_ {};
    float rate_ = 44100.f;
    float feed_ = 1.f;
    float history_ = 0.f;
    float feedback_ = 0.f;
    int lastCrossover_ = -1;
};

} // namespace relay
