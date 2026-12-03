#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>

namespace relay {

struct ScreamDamageCoefficients {
    float driveStart = 1.f;
    float driveEnd = 1.f;
    float envelopeAmount = 0.f;
    float historyWeight = 0.f;
    float feedback = 0.f;
    float feed = 1.f;
};

// The 64-frame Tape kernel independently transcribed from Scream 4.
struct TapeChannel {
    float envelope = 0.f;
    float first = 0.f;
    float firstPrevious = 0.f;
    float second = 0.f;
    float secondPrevious = 0.f;

    void process(std::span<float, 64> block, const ScreamDamageCoefficients& c) {
        float drive = c.driveStart;
        const float increment = (c.driveEnd - c.driveStart) * .015625f;
        for (float& sample : block) {
            const float input = drive * sample;
            drive += increment;
            const float magnitude = std::abs(input);
            envelope = (magnitude - envelope) * (magnitude > envelope ? .01f : .001f) + envelope;
            const float divisor = envelope * c.envelopeAmount + 1.f;
            float squared = std::clamp((input / divisor) * .1f,-.25f,.25f) + .25f;
            squared *= squared;
            const float shaped = ((61.571754455566406f - squared * 61.0011100769043f) *
                squared - 19.58936882019043f) * squared + .998714029788971f;
            const float nextFirst = (shaped * c.feed + c.historyWeight * first) - c.feedback * firstPrevious;
            const float nextSecond = (c.feed * nextFirst + c.historyWeight * second) -
                c.feedback * secondPrevious;
            firstPrevious = first;
            first = nextFirst;
            secondPrevious = second;
            second = nextSecond;
            sample = second * .49799999594688416f;
        }
    }
};

inline ScreamDamageCoefficients screamDamageFilterCoefficients(float pitch) {
    const float c1 = (2.f * std::cos(pitch)) * std::exp(pitch * -.8333333134651184f);
    const float c2 = std::exp(pitch * -1.6666666269302368f);
    const float c0 = (1.f - c1) + c2;
    return {1.f,1.f,0.f,c1,c2,c0};
}

} // namespace relay
