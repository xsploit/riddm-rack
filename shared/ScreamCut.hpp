#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace relay {

inline constexpr float screamCutLogGainStep = .03275590389966965f;

inline double screamCutDecibels(float position) {
    const float centered = 2.f * position - 1.f;
    const auto step = std::lround(centered * (centered >= 0.f ? 63.f : 64.f));
    return step * (20. * screamCutLogGainStep / std::log(10.));
}

struct CutBand {
    float gain = 0.f;
    float previousGain = 0.f;
    float olderWeight = 0.f;
    float previousWeight = 0.f;
};

inline CutBand cutBand(float angularFrequency, float linearGain) {
    float q = 1.f;
    if (linearGain < 0.f)
        q *= 1.f + linearGain;
    const float t = (q - angularFrequency * .5f) / (q + q + angularFrequency);
    const float p = std::cos(angularFrequency) * (t + .5f);
    const float mix = (.5f - t) * linearGain;
    return {mix, mix, t + t, p + p};
}

struct CutChannel {
    std::array<float, 3> last {};
    std::array<float, 3> older {};

    void process(std::span<float,64> block, const std::array<CutBand,3>& bands) {
        std::array<float,3> mix {}, step {};
        for (std::size_t n = 0; n < bands.size(); ++n) {
            const auto& band = bands[n];
            step[n] = (band.gain - band.previousGain) * .015625f;
            mix[n] = band.gain - step[n] * 64.f;
        }
        for (float& sample : block) {
            for (std::size_t n = 0; n < bands.size(); ++n) {
                const auto& band = bands[n];
                const float state = last[n] * band.previousWeight + sample - older[n] * band.olderWeight;
                const float output = (state - older[n]) * mix[n];
                older[n] = last[n];
                last[n] = state;
                sample += output;
                mix[n] += step[n];
            }
        }
    }
};

inline std::array<CutBand,3> screamCutCoefficients(
    const std::array<int,3>& cut, float sampleRate, const std::array<CutBand,3>& previous) {
    constexpr std::array<float,3> frequencies {.017999999225139618f,.14000000059604645f,1.399999976158142f};
    std::array<CutBand,3> bands {};
    const float ratio = std::min(3.f,44100.f / sampleRate);
    for (std::size_t i = 0; i < bands.size(); ++i) {
        const float gain = std::exp(static_cast<float>(cut[i]) * .03275590389966965f) - 1.f;
        bands[i] = cutBand(frequencies[i]*ratio,gain);
        bands[i].previousGain = previous[i].gain;
    }
    return bands;
}

} // namespace relay
