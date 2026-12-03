#pragma once

#include <algorithm>
#include <cmath>

namespace grainrelay {

class SynchronousHighpassReference {
public:
    void prepare(float sampleRate) {
        rateScale_ = 44100.f / sampleRate;
        low_ = band_ = 0.f;
    }

    void configure(float frequency, float resonance) {
        frequency = std::clamp(frequency, -4.f, 4.f);
        resonance = std::clamp(resonance, 0.f, 1.f);
        gain_ = 1.f - .6f * resonance;
        const float scaledFrequency = frequency * 4.81f - 3.292f;
        step_ = std::min(2.f, std::exp(scaledFrequency) * rateScale_);
        damping_ = std::max(.15f * step_, std::min(2.f - .5f * step_, 2.f - 2.f * resonance));
        ceiling_ = 2.f / (1.f + damping_);
    }

    float process(float input, float modulation = 0.f) {
        const float coefficient = std::max(0.f, std::min(ceiling_, modulation * step_ + step_));
        float high = input * gain_;
        low_ += band_ * coefficient;
        high -= low_;
        high -= band_ * damping_;
        band_ += high * coefficient;
        return high;
    }

private:
    float rateScale_ = 1.f;
    float low_ = 0.f;
    float band_ = 0.f;
    float step_ = 0.f;
    float damping_ = 0.f;
    float ceiling_ = 0.f;
    float gain_ = 1.f;
};

} // namespace grainrelay
