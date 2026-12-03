#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace grainrelay {

class D11FoldbackReference {
public:
    struct Controls {
        int mode = 2;
        int amount = 0;
        int foldback = 0;
        float amountCv = 0.0f;
    };

    void prepare(int) {
        const double base = std::pow(16.0, 1.0 / 128.0);
        level_[0] = floor_;
        for (int raw = 1; raw < int(level_.size()); ++raw) {
            const float normalized = float(raw) * (1.0f / 127.0f);
            level_[raw] = float(double(normalized) * std::pow(base, raw) * 0.06386857479810715);
        }
        reset();
    }

    void reset() {
        remaining_ = 0;
        mode_ = 2;
        current_ = {};
        latched_ = {};
    }

    void configure(Controls controls) { controls_ = controls; }

    std::pair<float, float> process(float left, float right) {
        if (remaining_ == 0) {
            beginBlock();
            remaining_ = 64;
        }
        --remaining_;
        if (mode_ == 0)
            return {};
        if (mode_ == 2)
            return {left, right};
        return {shape(left), shape(right)};
    }

private:
    static constexpr float floor_ = 1e-8f;

    struct Coefficients {
        float gain = floor_;
        float threshold = floor_;
        float slope = floor_;
    };

    static float smooth(float current, float target) {
        return target * 0.19999998807907104f + current * 0.8f;
    }

    void beginBlock() {
        mode_ = std::clamp(controls_.mode, 0, 2);
        if (mode_ != 1)
            return;
        const float amount = std::clamp(float(std::clamp(controls_.amount, 0, 127)) * (1.0f / 127.0f)
                                        + controls_.amountCv, floor_, 1.0f);
        const float fold = float(std::clamp(controls_.foldback, 0, 127)) * (1.0f / 127.0f);
        const float threshold = level_[127 - int(amount * 127.0f)] * 0.05f + 0.005f;
        const float slope = 0.5f - fold;
        const float ratio = 0.15f / (threshold + 0.05f);
        float gain = ratio * ratio;
        if (slope > 0.0f)
            gain *= fold + 0.2f;
        gain = std::max(gain, 1.0f);
        latched_ = {smooth(current_.gain, gain), smooth(current_.threshold, threshold), smooth(current_.slope, slope)};
        current_ = {smooth(latched_.gain, gain), smooth(latched_.threshold, threshold), smooth(latched_.slope, slope)};
    }

    float shape(float sample) const {
        const float limit = latched_.threshold;
        const float slope = latched_.slope;
        for (int fold = 0; fold < 8; ++fold) {
            if (sample > limit) {
                sample = (sample - limit) * slope + limit;
                if (sample >= 0.0f)
                    break;
            } else if (sample < -limit) {
                sample = (sample - -limit) * slope + -limit;
                if (sample <= 0.0f)
                    break;
            } else {
                break;
            }
            sample = -sample;
        }
        return sample * latched_.gain;
    }

    int remaining_ = 0;
    int mode_ = 2;
    Controls controls_ {};
    Coefficients current_ {};
    Coefficients latched_ {};
    std::array<float, 128> level_ {};
};

} // namespace grainrelay
