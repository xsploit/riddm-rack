#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace grainrelay {

class SweeperFlangerReference {
public:
    static constexpr std::size_t frames = 64;
    using Block = std::array<float, frames>;

    struct Controls {
        float frequency = 0.31240010261535645f;
        float frequencyCvAmount = 0.03130006790161133f;
        float spread = 0.f;
        float feedback = 0.f;
        float wet = 0.f;
        float volume = 0.6563000679016113f;
        bool invert = true;
        bool muteDry = false;
        bool independentStereo = false;
    };

    void prepare(float sampleRate) {
        sampleRate_ = sampleRate;
        reset();
    }

    void reset() {
        delayBuffer_ = {};
        head_ = 0;
        startupLeft_ = 16;
        audioStarted_ = false;
        previousDelay_ = {};
        previousOutput_ = {};
        wetState_ = 0.f;
        volumeState_ = 0.f;
    }

    bool process(Block& left, Block& right, const Controls& controls, float frequencyCv) {
        if (startupLeft_ > 0) {
            --startupLeft_;
            left = {};
            right = {};
            return false;
        }
        processActive(left,right,controls,frequencyCv);
        return true;
    }

    void processActive(Block& left, Block& right, const Controls& controls, float frequencyCv,
                       bool discontinuity = false) {
        const float spread = std::clamp(controls.spread, 0.f, 1.f);
        const float rightPitchDivisor = 1.f + (spread * spread) * 1.414199948310852f;
        const float pitch = (controls.frequency * 1.25f - 0.4f) + controls.frequencyCvAmount * frequencyCv;
        const std::array delayTarget{length(pitch), length(pitch / rightPitchDivisor)};
        if (!audioStarted_ || discontinuity) {
            // A skipped rack slice resets interpolation and feedback without moving the delay ring.
            previousDelay_ = delayTarget;
            previousOutput_ = {};
            audioStarted_ = true;
        }
        const std::array delayIncrement{(delayTarget[0] - previousDelay_[0]) * (1.f / 64.f),
                                        (delayTarget[1] - previousDelay_[1]) * (1.f / 64.f)};

        const float polarity = controls.invert ? -1.f : 1.f;
        const float feedback = polarity * std::clamp(controls.feedback * 0.96f, 0.f, 0.96f);
        const float dry = controls.muteDry ? 0.f : 1.f;
        const float wetTarget = controls.muteDry ? 1.f : std::clamp(controls.wet, 0.f, 1.f) * polarity;
        const float wetIncrement = (wetTarget - wetState_) * 0.001f;
        float wet = wetState_;
        wetState_ = wetIncrement * 64.f + wetState_;

        const float volume = controls.volume + controls.volume;
        const float volumeIncrement = (volume * volume - volumeState_) * (1.f / 64.f);
        for (std::size_t i = 0; i < frames; ++i) {
            const float inputLeft = left[i];
            const float inputRight = right[i];
            const float common = (inputLeft + inputRight) * 0.5f;
            const float feedLeft = controls.independentStereo ? inputLeft : common;
            const float feedRight = controls.independentStereo ? inputRight : common;
            delayBuffer_[0][head_] = previousOutput_[0] * feedback + feedLeft;
            delayBuffer_[1][head_] = previousOutput_[1] * feedback + feedRight;
            previousOutput_[0] = interpolate(delayBuffer_[0], previousDelay_[0]);
            previousOutput_[1] = interpolate(delayBuffer_[1], previousDelay_[1]);

            left[i] = (wet * previousOutput_[0] + dry * inputLeft) * volumeState_;
            right[i] = (wet * previousOutput_[1] + dry * inputRight) * volumeState_;
            head_ = (head_ + 1) & ringMask;
            previousDelay_[0] += delayIncrement[0];
            previousDelay_[1] += delayIncrement[1];
            wet += wetIncrement;
            volumeState_ += volumeIncrement;
        }
    }

private:
    static constexpr unsigned ringSize = 8192;
    static constexpr unsigned ringMask = ringSize - 1;
    using Ring = std::array<float, ringSize>;

    float length(float logPitch) const {
        return std::max(4.f, sampleRate_ / (std::pow(128.f, logPitch) * 261.6255798339844f));
    }

    float interpolate(const Ring& ring, float delay) const {
        const auto integerDelay = static_cast<unsigned>(delay);
        const auto index = head_ - integerDelay;
        const float a = ring[(index + 1) & ringMask];
        const float b = ring[index & ringMask];
        const float c = ring[(index - 1) & ringMask];
        const float d = ring[(index - 2) & ringMask];
        const float fraction = delay - static_cast<float>(integerDelay);
        const float linear = c - a;
        const float cubic = ((b - c) * 3.f + d) - a;
        const float quadratic = ((c * 4.f + ((a + a) - b * 5.f)) - d);
        return (((cubic * fraction + quadratic) * fraction + linear) * (fraction * 0.5f)) + b;
    }

    std::array<Ring, 2> delayBuffer_{};
    std::array<float, 2> previousDelay_{};
    std::array<float, 2> previousOutput_{};
    float sampleRate_ = 48000.f;
    float wetState_ = 0.f;
    float volumeState_ = 0.f;
    unsigned head_ = 0;
    int startupLeft_ = 16;
    bool audioStarted_ = false;
};

} // namespace grainrelay
