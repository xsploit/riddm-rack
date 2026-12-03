#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace grainrelay {

class Comp01Reference {
public:
    static constexpr std::size_t blockSize = 64;
    using Block = std::array<float, blockSize>;

    struct Controls {
        int mode = 1;
        int ratio = 26;
        int threshold = 14;
        int attack = 40;
        int release = 84;
    };

    void prepare(int sampleRate) noexcept
    {
        const float inverseTicksPerMs = reciprocal(64000.0f / static_cast<float>(std::max(sampleRate, 1)));
        for (std::size_t i = 0; i < timings_.size(); ++i) {
            const float exponent = static_cast<float>(i) * .78125f;
            const float milliseconds = static_cast<float>(4.0 * std::pow(1.1, static_cast<double>(exponent)));
            timings_[i] = 1.0f - std::pow(.25f, reciprocal(milliseconds * inverseTicksPerMs));
            thresholds_[i] = thresholdFor(static_cast<int>(i));
        }
        reset();
    }

    void reset() noexcept
    {
        envelope_ = 0.0f;
        gain_ = 0.0f;
        configure(controls_);
    }

    void configure(Controls controls) noexcept
    {
        controls_ = controls;
        const float rawRatio = static_cast<float>(std::clamp(controls.ratio, 0, 127));
        float slope = (rawRatio * rawRatio) * .0005580011056736112f;
        if (slope > 4.0f)
            slope += (slope - 4.0f) * 2.5f;
        inverseRatio_ = 1.0f / (1.0f + slope);
        threshold_ = thresholds_[std::clamp(controls.threshold, 0, 127)];
        makeup_ = 1.0f + ((1.0f - inverseRatio_) / inverseRatio_) * (.02f / threshold_);
        attack_ = timings_[std::clamp(controls.attack, 0, 127) / 2];
        release_ = timings_[56 + std::clamp(controls.release, 0, 127) / 2];
    }

    // Right may be connected yet flagged silent. A mono connection selects a separate detector.
    void processBlock(Block& left, Block& right, bool mono = false, bool leftSilent = false,
                      bool rightSilent = false) noexcept
    {
        if (leftSilent)
            left.fill(0.0f);
        if (rightSilent || mono)
            right.fill(0.0f);

        if (controls_.mode == 2) {
            if (mono)
                right = left;
            return;
        }
        if (controls_.mode != 1) {
            left.fill(0.0f);
            right.fill(0.0f);
            return;
        }

        if (leftSilent && (mono || rightSilent)) {
            const float floor = mono ? 2e-8f : 2.4e-8f;
            for (std::size_t i = 0; i < blockSize; i += 4)
                gain_ = targetGain(floor);
            return;
        }

        for (std::size_t i = 0; i < blockSize; i += 4) {
            const float leftPair = left[i + 3] + left[i + 1];
            const float detector = mono ? std::abs(leftPair)
                                        : std::abs(((right[i + 3] + right[i + 1]) + leftPair) * .6f);
            const float step = (targetGain(detector) - gain_) * .25f;
            for (std::size_t j = i; j < i + 4; ++j) {
                gain_ += step;
                left[j] *= gain_;
                if (!mono)
                    right[j] *= gain_;
            }
        }
    }

private:
    static float thresholdFor(int raw) noexcept
    {
        if (raw == 0)
            return .02f + 1e-8f;
        const float control = static_cast<float>(raw) * (1.0f / 127.0f);
        const double power = std::pow(16.0, static_cast<double>(raw) / 128.0);
        return .02f + static_cast<float>((static_cast<double>(control) * power) * .06386857479810715);
    }

    static float reciprocal(float value) noexcept
    {
#if defined(__SSE__) || defined(_M_X64)
        const float estimate = _mm_cvtss_f32(_mm_rcp_ss(_mm_set_ss(value)));
        return (estimate + estimate) - ((estimate * estimate) * value);
#else
        return 1.0f / value;
#endif
    }

    float targetGain(float detector) noexcept
    {
        const float difference = detector - envelope_;
        envelope_ += difference * (detector > envelope_ ? attack_ : release_);
        if (envelope_ <= threshold_)
            return makeup_;
        const float target = ((envelope_ - threshold_) * inverseRatio_) + threshold_;
        return (target * makeup_) / envelope_;
    }

    Controls controls_;
    std::array<float, 128> timings_{};
    std::array<float, 128> thresholds_{};
    float attack_ = 0.0f;
    float release_ = 0.0f;
    float threshold_ = 0.0f;
    float inverseRatio_ = 1.0f;
    float makeup_ = 1.0f;
    float envelope_ = 0.0f;
    float gain_ = 0.0f;
};

} // namespace grainrelay
