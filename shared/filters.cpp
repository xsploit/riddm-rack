#include "filters.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace relay {
namespace {
constexpr float tau = 2 * std::numbers::pi_v<float>;
}

void Filter::reset() {
    delay_.fill(0.f);
    write_ = 0;
    y1_ = y2_ = amPhase_ = 0;
    previousMode_ = 0;
}

float Filter::process(float x, int mode, float hz, float resonance, float sampleRate) {
    if (mode != previousMode_) {
        y1_ = y2_ = amPhase_ = 0.f;
        previousMode_ = mode;
    }
    if (mode == 0) return x;
    const float frequency = std::clamp(hz, 10.0f, sampleRate * 0.44f);
    if (mode == 3 || mode == 4) {
        const float delay = std::clamp(sampleRate / frequency, 2.f, static_cast<float>(delaySize - 2));
        const int whole = static_cast<int>(delay);
        const float part = delay - whole;
        const auto a = delay_[(write_ - whole) & (delaySize - 1)];
        const auto b = delay_[(write_ - whole - 1) & (delaySize - 1)];
        const auto back = a + part * (b - a);
        const float sign = mode == 3 ? 1.f : -1.f;
        const float feedback = 0.015f + resonance * 0.955f;
        delay_[write_] = x + sign*feedback*back;
        write_ = (write_ + 1) & (delaySize - 1);
        return (x + sign * back) * (0.62f - 0.32f * resonance);
    }
    if (mode == 5) {
        amPhase_ += frequency/sampleRate;
        amPhase_ -= std::floor(amPhase_);
        return x * ((1.f-resonance) + resonance * std::sin(tau*amPhase_));
    }
    const float theta = tau * frequency / sampleRate;
    const float radius = std::exp(-theta / (1.40f + 13.0f * resonance * resonance));
    const float a = 2.f * radius * std::cos(theta);
    const float b = -radius * radius;
    const float y = (a*y1_ + x) + b*y2_;
    const float differentiated = y-y1_;
    y2_ = y1_;
    y1_ = std::abs(y) < 1.0e-20f ? 0.f : y;
    if (mode == 1)
        return y * std::max(0.000001f, (1.f-a-b)) * (1.f-0.45f*resonance);
    return differentiated * (1.f-radius) * (1.f + 0.8f*resonance);
}

float shape(float x, int mode, float drive, unsigned& noise) {
    if (mode == 0) return x;
    switch (mode) {
        case 1: return std::sin(x * (1.f + 9.f*drive));
        case 2: return std::tanh(x * (1.f + 12.f*drive));
        case 3: return std::clamp(x * (1.f + 10.f*drive), -1.f, 1.f);
        case 4: {
            const float steps = std::exp2(3.f + 12.f * (1.f - drive));
            return std::round(x * steps) / steps;
        }
        default: {
            noise ^= noise << 13;
            noise ^= noise >> 17;
            noise ^= noise << 5;
            const auto n = static_cast<float>(noise >> 8)*(2.f/16777215.f)-1.f;
            return x + n * drive * std::min(1.f,std::abs(x)*2.f);
        }
    }
}
} // namespace relay
