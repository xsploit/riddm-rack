#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace grainrelay {

class SweeperPhaserReference {
public:
    using Block = std::array<float, 64>;

    struct Controls {
        float logPitch{};
        float spread{};
        float inverseBandwidth{};
        float feedback{};
        int stages{1};
        bool muteDry{};
        float polarity{1.f};
        bool independentStereo{};
        float wet{};
        float volumeGain{1.f};
    };

    void prepare(float sampleRate) {
        sampleRate_ = sampleRate;
        reset();
    }

    void reset() {
        filters_ = {};
        previousOutput_ = {};
        state_ = {};
        master_ = 0.f;
        blocks_ = 0;
        started_ = false;
    }

    void process(Block& left, Block& right, const Controls& controls) {
        if (blocks_ < 16) {
            ++blocks_;
            left = {};
            right = {};
            return;
        }
        processActive(left,right,controls);
    }

    void processActive(Block& left, Block& right, const Controls& controls) {
        const int stages = std::clamp(controls.stages, 0, maxStages);
        const float spread = std::clamp(controls.spread, 0.f, 1.f);
        const float rightPitchDivisor = (spread * spread) * 1.414199948310852f + 1.f;
        const float pitch = std::min(1.149999976158142f, controls.logPitch + 0.29600000381469727f);
        const float calculatedBase = std::pow(128.f, pitch) * ((25132.7421875f / sampleRate_) * 0.0078125f);
        // Keep the filter inside its measured pitch range at unusually low host rates.
        const float base = sampleRate_ < 44100.f ? std::min(calculatedBase,1.18f) : calculatedBase;
        const float squared = base * base;
        const float cubed = squared * base;
        const double pitchCorrected = double(base) - (double(cubed) * 0.133 + double(squared) * 0.034);
        const float pitchCoefficient = static_cast<float>(pitchCorrected + pitchCorrected);
        const Coefficients target{pitchCoefficient, pitchCoefficient / rightPitchDivisor,
                                  1.f / ((controls.inverseBandwidth * controls.inverseBandwidth) * 5.f + 0.3f),
                                  std::clamp(controls.feedback, 0.f, 0.96f),
                                  controls.muteDry ? 0.f : 1.f,
                                  controls.muteDry ? 1.f : std::clamp(controls.wet, 0.f, 1.f) * controls.polarity};
        if (!started_) {
            state_ = target;
            started_ = true;
        }
        Coefficients current = state_;
        const Coefficients increment{smooth(state_.leftPitch, target.leftPitch, 0.004f),
                                     smooth(state_.rightPitch, target.rightPitch, 0.004f),
                                     smooth(state_.damping, target.damping, 0.001f),
                                     smooth(state_.feedback, target.feedback, 0.001f),
                                     smooth(state_.dry, target.dry, 0.001f),
                                     smooth(state_.wet, target.wet, 0.001f)};

        const float masterIncrement = (controls.volumeGain - master_) * (1.f / 64.f);
        for (std::size_t i = 0; i < left.size(); ++i) {
            const float dryL = left[i];
            const float dryR = right[i];
            const float middle = (dryL + dryR) * 0.5f;
            const float feedL = controls.independentStereo ? dryL : middle;
            const float feedR = controls.independentStereo ? dryR : middle;
            float valueL = previousOutput_[0] * current.feedback + feedL;
            float valueR = previousOutput_[1] * current.feedback + feedR;
            const float coefficientL = prewarp(current.leftPitch, current.damping);
            const float coefficientR = prewarp(current.rightPitch, current.damping);
            for (int stage = 0; stage < stages; ++stage) {
                valueL = filters_[0][stage].process(valueL, coefficientL, current.damping);
                valueR = filters_[1][stage].process(valueR, coefficientR, current.damping);
            }
            previousOutput_[0] = valueL * current.wet + dryL * current.dry;
            previousOutput_[1] = valueR * current.wet + dryR * current.dry;
            left[i] = previousOutput_[0] * master_;
            right[i] = previousOutput_[1] * master_;
            master_ += masterIncrement;
            current.leftPitch += increment.leftPitch;
            if (!controls.independentStereo)
                current.rightPitch += increment.rightPitch;
            current.damping += increment.damping;
            current.feedback += increment.feedback;
            current.dry += increment.dry;
            current.wet += increment.wet;
        }
    }

private:
    static constexpr int maxStages = 100;

    struct Coefficients {
        float leftPitch{};
        float rightPitch{};
        float damping{};
        float feedback{};
        float dry{};
        float wet{};
    };

    struct Filter {
        float low{};
        float band{};

        float process(float input, float coefficient, float damping) {
            const float newLow = coefficient * band + low;
            const float high = (input - newLow) - damping * band;
            const float newBand = coefficient * high + band;
            const float output = (newLow + high) - damping * newBand;
            low = newLow;
            band = newBand;
            return output;
        }
    };

    static float prewarp(float pitch, float damping) {
        const float t = pitch * damping;
        const float squared = t * t;
        const float norm = (squared * 0.019600000232458115f + 1.f) + t * 0.27309998869895935f;
        return pitch / norm;
    }

    static float smooth(float& state, float target, float step) {
        const float change = (target - state) * step;
        state = change * 64.f + state;
        return change;
    }

    std::array<std::array<Filter, maxStages>, 2> filters_{};
    std::array<float, 2> previousOutput_{};
    Coefficients state_{};
    float sampleRate_ = 48000.f;
    float master_ = 0.f;
    unsigned blocks_ = 0;
    bool started_ = false;
};

} // namespace grainrelay
