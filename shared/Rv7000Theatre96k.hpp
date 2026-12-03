#pragma once

#include "Rv7000TheatreImpulse.hpp"

#include <array>
#include <cmath>
#include <cstddef>

namespace rv7000_reference {

struct RateBiquad {
    float input;
    float last;
    float prior;
};

inline RateBiquad rateBiquad(float angle, float width, float scale = 1.f) noexcept {
    const float prior = (width - angle) / (width + angle);
    const float last = std::cos(angle) * (1.f + prior);
    return {((1.f - last) + prior) * scale, last, prior};
}

struct RateHistory {
    float last{};
    float prior{};

    float filter(float sample, RateBiquad coefficient) noexcept {
        const float next = (last * coefficient.last - prior * coefficient.prior)
            + sample * coefficient.input;
        prior = last;
        last = next;
        return next;
    }
};

// Fixed 2:1 stage around MM07's 48 kHz wet convolution. Reduce every input
// frame, send even frames to the convolver, and restore each result twice.
class Theatre96k {
public:
    Theatre96k() noexcept
        : inputCoefficients_(analysisCoefficients()),
          outputCoefficients_(rateBiquad(2.5132741928100586f * .5f, 1.7f)),
          rackCoefficients_(mm07WetEq(96000.f)) {}

    void resetInput() noexcept { input_ = {}; }

    void resetOutput() noexcept {
        output_ = {};
        rackHistory_ = {};
    }

    float reduce(Sample frame) noexcept { return analyze(frame.left + frame.right); }

    Sample restore(Sample input, float gain) noexcept {
        Sample wet{output_[0].filter(input.left, outputCoefficients_),
                   output_[1].filter(input.right, outputCoefficients_)};
        wet.left = rackHistory_[0].filter(wet.left * gain, rackCoefficients_);
        wet.right = rackHistory_[1].filter(wet.right * gain, rackCoefficients_);
        return wet;
    }

private:
    static std::array<RateBiquad, 3> analysisCoefficients() noexcept {
        constexpr float ratio = .5f;
        const float omega = ratio * 3.1415927410125732f;
        const float square = (ratio * ratio) * 9.86960506439209f;
        const float width0 = (square * omega) * .01076700072735548f + 1.1100000143051147f;
        const float width1 = 2.690000057220459f - square * .05380000174045563f;
        const float width2 = std::cos(omega * .38499999046325684f) * 10.600000381469727f;
        return {rateBiquad(omega * .49000000953674316f, width0),
                rateBiquad(omega * .7250000238418579f, width1, .5f),
                rateBiquad(omega * .9700000286102295f, width2, .5f)};
    }

    float analyze(float sample) noexcept {
        const float first = input_[0].filter(sample, inputCoefficients_[0]);
        const float second = input_[1].filter(first, inputCoefficients_[1]);
        const float third = input_[2].filter(second + input_[1].prior, inputCoefficients_[2]);
        return third + input_[2].prior;
    }

    std::array<RateBiquad, 3> inputCoefficients_;
    RateBiquad outputCoefficients_;
    WetEq rackCoefficients_;
    std::array<RateHistory, 3> input_{};
    std::array<RateHistory, 2> output_{};
    std::array<EqHistory, 2> rackHistory_{};
};

} // namespace rv7000_reference
