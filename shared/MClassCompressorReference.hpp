#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace mclass_compressor_reference {

class Compressor {
public:
    struct Settings {
        int inputGain = 64;
        int threshold = 92;
        bool softKnee = false;
        int ratio = 64;
        bool sidechainSolo = false;
        int attack = 0;
        int release = 42;
        bool adapt = false;
        int outputGain = 74;

        bool operator==(const Settings&) const noexcept = default;
    };

    void prepare(unsigned sampleRate, const Settings& settings) noexcept
    {
        rate = static_cast<float>(sampleRate);
        previous = false;
        reset();
        configure(settings);
    }

    void reset() noexcept { channels = {}; }

    void configure(const Settings& settings) noexcept
    {
        if (previous && settings == settings_)
            return;
        previous = true;
        settings_ = settings;
        const float input = std::exp(static_cast<float>(settings.inputGain) * 0.021674999967217445f - 1.3871999979019165f);
        const float output = std::exp(static_cast<float>(settings.outputGain) * 0.021674999967217445f - 1.3871999979019165f);
        gain = input * output;
        detectorGain = input * 0.5f;
        threshold = std::exp(static_cast<float>(settings.threshold) * 0.032768502831459045f - 4.161600112915039f);
        const float ratio = 1.0f - static_cast<float>(settings.ratio) * (1.0f / 127.0f);
        ratioCoefficient = ratio * ratio;
        if (settings.softKnee)
            ratioCoefficient = ((1.0f - ratioCoefficient) * 0.6f) / threshold;
        const float attackTime = static_cast<float>(1 + 99 * settings.attack / 127) * 0.001f;
        attack = 1.0f - std::exp(-4.6f / (attackTime * rate));
        releaseTime = static_cast<float>(50 + 550 * settings.release / 127) * 0.001f;
        adaptPole = std::exp(-10.0f / rate);
        const float adaptDifference = 1.0f - adaptPole;
        adaptScale = adaptDifference * adaptDifference;
    }

    void processBlock(const float* inputL, const float* inputR, float* outputL, float* outputR,
                      const float* sidechainL = nullptr, const float* sidechainR = nullptr) noexcept
    {
        process(inputL, sidechainL, outputL, channels[0]);
        process(inputR, sidechainR, outputR, channels[1]);
    }

private:
    struct Channel {
        float gain = 0.0f;
        float adaptFirst = 0.0f;
        float adaptSecond = 0.0f;
    };

    void process(const float* input, const float* sidechain, float* output, Channel& channel) const noexcept
    {
        if (settings_.sidechainSolo) {
            if (!sidechain || sidechain == input)
                std::fill_n(output, 64, 1e-8f);
            else if (sidechain != output)
                std::copy_n(sidechain, 64, output);
            return;
        }
        const float* detector = sidechain ? sidechain : input;
        const float extension = settings_.adapt
            ? std::clamp((adaptScale * channel.adaptSecond - 0.1f) * 0.3f, 0.0f, 0.3f) : 0.0f;
        const float release = 1.0f - std::exp(-4.6f / ((extension + releaseTime) * rate));
        for (int i = 0; i < 64; i += 2) {
            const float level = detector ? (std::abs(detector[i + 1]) + std::abs(detector[i])) * detectorGain : 0.0f;
            if (settings_.adapt) {
                channel.adaptFirst = channel.adaptFirst * adaptPole + level;
                channel.adaptSecond = channel.adaptSecond * adaptPole + channel.adaptFirst;
            }
            float target = gain;
            if (level >= threshold) {
                const float excess = (level - threshold) * ratioCoefficient;
                target *= settings_.softKnee ? 1.0f / (1.0f + excess) : (threshold + excess) / level;
            }
            float difference = target - channel.gain;
            difference *= difference > 0.0f ? release : attack;
            channel.gain += difference;
            output[i] = input ? input[i] * channel.gain : 0.0f;
            channel.gain += difference;
            output[i + 1] = input ? input[i + 1] * channel.gain : 0.0f;
        }
        if (std::abs(channel.adaptFirst) < 1e-8f)
            channel.adaptFirst = 0.0f;
        if (std::abs(channel.adaptSecond) < 1e-8f)
            channel.adaptSecond = 0.0f;
    }

    std::array<Channel, 2> channels;
    Settings settings_;
    float rate = 44100.0f;
    float gain = 1.0f;
    float detectorGain = 0.5f;
    float threshold = 1.0f;
    float ratioCoefficient = 1.0f;
    float attack = 0.0f;
    float releaseTime = 0.05f;
    float adaptPole = 0.0f;
    float adaptScale = 0.0f;
    bool previous = false;
};

} // namespace mclass_compressor_reference
