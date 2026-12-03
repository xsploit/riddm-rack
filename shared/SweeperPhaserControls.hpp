#pragma once

#include "SweeperPhaserReference.hpp"

#include <array>
#include <cstdint>
#include <span>

namespace grainrelay {

class SweeperPhaserControls {
public:
    struct Knobs {
        float frequency{0.5f};
        float frequencyCvAmount{1.f};
        float spread{};
        float spreadCvAmount{1.f};
        float bandwidth{0.5f};
        float feedback{};
        float feedbackCvAmount{1.f};
        int stages{1};
        bool muteDry{};
        bool invert{};
        bool independentStereo{};
        float wet{};
        float wetCvAmount{1.f};
        float volume{0.5f};
        int lfoWave{};
        float lfoRate{0.5f};
        float lfoFrequencyDepth{0.5f};
        float envelopeRate{0.5f};
        float envelopeFrequencyDepth{0.5f};
    };

    struct Cv {
        float frequency{};
        float spread{};
        float feedback{};
        float wet{};
    };

    void prepare(float sampleRate) {
        sampleRate_ = sampleRate;
        reset();
    }

    void reset() {
        lfoPhase_ = 0.f;
        envelopePhase_ = 0.f;
        blocks_ = 0;
    }

    void setCurve(std::span<const std::uint8_t> bytes) {
        envelope_ = {};
        int previousTime = 0;
        float previousLevel = 0.f;
        int previousCurve = 129;
        for (std::size_t i = 0; i + 2 < bytes.size(); i += 3) {
            const int time = std::clamp(int(bytes[i]) - 1, 0, 160);
            const float level = float(int(bytes[i + 1]) - 1) * .00625f;
            if (time < previousTime)
                continue;
            envelope_[previousTime * 2 + 1] = previousLevel;
            if (time > previousTime) {
                const float exponent = std::pow(2.f, float(previousCurve - 129) * .125f);
                const float spacing = 1.f / float(time - previousTime);
                const float difference = level - previousLevel;
                const float inverse = 1.f / exponent;
                float progress = exponent > 1.f ? 0.f : 1.f;
                for (int j = previousTime + 1; j < time; ++j) {
                    float value;
                    if (exponent > 1.f) {
                        progress += spacing;
                        value = std::pow(progress, exponent) * difference + previousLevel;
                    } else {
                        progress -= spacing;
                        value = (difference + previousLevel) - std::pow(progress, inverse) * difference;
                    }
                    envelope_[j * 2] = value;
                    envelope_[j * 2 + 1] = value;
                }
                envelope_[time * 2] = level;
            }
            previousTime = time;
            previousLevel = level;
            previousCurve = bytes[i + 2];
        }
    }

    SweeperPhaserReference::Controls advance(const Knobs& knobs, const Cv& cv) {
        if (blocks_ < 16) {
            ++blocks_;
            return {};
        }
        return advanceActive(knobs,cv);
    }

    SweeperPhaserReference::Controls advanceActive(const Knobs& knobs, const Cv& cv) {
        const float lfoRate = mapRate(knobs.lfoRate);
        const float lfoHz = std::pow(2.f, lfoRate * 7.f) * 8.175799369812012f;
        lfoPhase_ += std::min(.01171875f, lfoHz / sampleRate_) * 64.f;
        if (lfoPhase_ > 1.f)
            lfoPhase_ -= 1.f;
        const float lfo = lfoWave(knobs.lfoWave, lfoPhase_);

        const int index = static_cast<int>(envelopePhase_);
        const float offset = envelopePhase_ - static_cast<float>(index);
        const float envelopeLeft = envelope_[index * 2 + 1];
        const float envelopeRight = envelope_[index * 2 + 2];
        const float envelope = offset * (envelopeRight - envelopeLeft) + envelopeLeft;
        const float envelopeRate = mapRate(knobs.envelopeRate);
        const float envelopeStep = std::pow(2.f, envelopeRate * 7.f) * (83720.1875f / sampleRate_);
        envelopePhase_ = std::min(envelopePhase_ + envelopeStep, 159.f);

        const float frequencyMod = (cv.frequency * knobs.frequencyCvAmount
                                  + envelope * bipolarSquare(knobs.envelopeFrequencyDepth, 1.f))
                                  + lfo * bipolarSquare(knobs.lfoFrequencyDepth, .5f);
        const float gain = knobs.volume + knobs.volume;
        SweeperPhaserReference::Controls output;
        output.logPitch = (knobs.frequency * 1.25f - .4f) + frequencyMod;
        output.spread = cv.spread * knobs.spreadCvAmount + knobs.spread;
        output.inverseBandwidth = 1.f - knobs.bandwidth;
        output.feedback = cv.feedback * knobs.feedbackCvAmount + knobs.feedback * .96f;
        output.stages = knobs.stages;
        output.muteDry = knobs.muteDry;
        output.polarity = knobs.invert ? -1.f : 1.f;
        output.independentStereo = knobs.independentStereo;
        output.wet = cv.wet * knobs.wetCvAmount + knobs.wet;
        output.volumeGain = gain * gain;
        return output;
    }

private:
    static float mapRate(float raw) {
        constexpr float lo = -1.0499999523162842f;
        constexpr float hi = .37325000762939453f;
        return raw * (hi - lo) + lo;
    }

    static float bipolarSquare(float raw, float limit) {
        const float u = raw * 2.f - 1.f;
        const float mapped = std::copysign(u * u, u) * .5f + .5f;
        return mapped * (limit + limit) - limit;
    }

    static float lfoWave(int wave, float phase) {
        if (wave == 1) {
            const float scaled = phase * 4.f;
            if (phase < .25f)
                return scaled;
            return phase < .75f ? 2.f - scaled : scaled - 4.f;
        }
        const float p = phase + (phase > .75f ? -1.25f : -.25f);
        const float t = p * p;
        return (((-61.0011100769043f * t + 61.571754455566406f) * t - 19.589359283447266f) * t
                 + 1.001099944114685f);
    }

    std::array<float, 321> envelope_{};
    float sampleRate_{48000.f};
    float lfoPhase_{};
    float envelopePhase_{};
    unsigned blocks_{};
};

} // namespace grainrelay
