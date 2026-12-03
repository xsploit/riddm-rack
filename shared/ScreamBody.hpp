#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>

namespace relay {

struct ScreamBodyControls {
    int resonance = 68;
    int scale = 127;
    int autoAmount = 127;
    int type = 1;
    bool enabled = true;
};

class ScreamBody {
public:
    static constexpr std::size_t blockSize = 64;
    using DryBlock = std::span<const float, blockSize>;
    using AudioBlock = std::span<float, blockSize>;

    void prepare(double sampleRate) noexcept {
        if (!std::isfinite(sampleRate) || sampleRate < 1.)
            sampleRate = 44100.;
        ratio_ = std::min(44100.f / static_cast<float>(sampleRate), 3.f);
        reset();
    }

    void reset() noexcept {
        clearHistory();
        scale_ = {};
        resonance_ = {};
        wet_ = controls_.enabled ? 1.f : 0.f;
        configure(controls_);
    }

    void clearHistory() noexcept { channels_ = {}; }

    void configure(ScreamBodyControls controls) noexcept {
        controls.resonance = std::clamp(controls.resonance, 0, 127);
        controls.scale = std::clamp(controls.scale, 0, 127);
        controls.autoAmount = std::clamp(controls.autoAmount, 0, 127);
        controls.type = std::clamp(controls.type, 0, 4);
        controls_ = controls;
        scale_.setTarget(((1.05f - normalized(controls.scale)) * 2.5f) / ratio_);
        resonance_.setTarget(normalized(controls.resonance));
        auto_ = normalized(controls.autoAmount) / ratio_;
    }

    void settleControls(ScreamBodyControls controls) noexcept {
        loadControls(controls);
        scale_.current = scale_.target;
        resonance_.current = resonance_.target;
    }

    void loadControls(ScreamBodyControls controls) noexcept {
        configure(controls);
        wet_ = controls_.enabled ? 1.f : 0.f;
    }

    void advanceControls() noexcept {
        scale_.advance();
        resonance_.advance();
    }

    // The detector sees the Scream input, while the audio path sees the output of Cut.
    void processBlock(DryBlock dryLeft, DryBlock dryRight, AudioBlock left, AudioBlock right) noexcept {
        const float targetWet = controls_.enabled ? 1.f : 0.f;
        if (targetWet + wet_ > .01f) advanceControls();
        processChannel(channels_[0], dryLeft, left, targetWet);
        processChannel(channels_[1], dryRight, right, targetWet);
    }

    void processBlock(AudioBlock left, AudioBlock right) noexcept {
        processBlock(left, right, left, right);
    }

private:
    struct BodyType {
        float feedback;
        float bodyDelay;
        float firstDelay;
        float secondDelay;
        float firstAllpass;
        float secondAllpass;
        float firstMix;
        float secondMix;
    };

    static constexpr std::array<BodyType, 5> types_ {{
        {-.50688f, .003631f, .001f, .000502f, -.665f, -.1862f, 1.f, .56f},
        {-.93024f, .002393f, .000268f, .000502f, .6517f, -.665f, .024f, 1.f},
        { .62784f, .002393f, .000854f, .000502f, -.0665f, -.0665f, -.826f, -.622f},
        {-.7488f, .00007f, .000502f, .000737f, .6517f, .4123f, -.574f, -.574f},
        { .56736f, .000412f, .000781f, .000854f, .7714f, .7562f, .686f, .686f},
    }};

    struct Smoother {
        float current = 1.e-8f;
        float target = 1.e-8f;
        float retention = 1.e-8f;

        void setTarget(float value) noexcept {
            if (value != target) {
                target = value;
                retention = std::clamp(1.f - (std::abs(current - target) * .4f) / 2.f, .75f, .9999f);
            }
        }

        void advance() noexcept {
            if (current != target) {
                current = (1.f - retention) * target + retention * current;
                if (std::abs(current - target) < 2.e-5f)
                    current = target;
            }
        }
    };

    struct Channel {
        std::array<float, 128> first {};
        std::array<float, 128> second {};
        std::array<float, 512> body {};
        std::array<float, 3> delay {2.f, 2.f, 2.f};
        unsigned position = 0;
        float feedback = 0.f;
        float follower = 0.f;
    };

    static float normalized(int raw) noexcept {
        return static_cast<float>(raw) * (1.f / 127.f);
    }

    template <std::size_t length>
    static float readDelay(const std::array<float, length>& ring, unsigned position, float delay) noexcept {
        constexpr auto mask = static_cast<unsigned>(length - 1);
        const auto whole = static_cast<unsigned>(delay);
        const float fraction = delay - static_cast<float>(whole);
        const auto index = position - whole;
        return (1.f - fraction) * ring[index & mask] + fraction * ring[(index - 1) & mask];
    }

    static float allpass(std::array<float, 128>& ring, unsigned position, float delay,
                         float coefficient, float input) noexcept {
        const float delayed = readDelay(ring, position, delay);
        const float transfer = input - delayed * coefficient;
        ring[position & 127u] = transfer;
        return transfer * coefficient + delayed;
    }

    void render(Channel& channel, AudioBlock audio) const noexcept {
        const auto& shape = types_[static_cast<std::size_t>(controls_.type)];
        const float delayScale = (scale_.current - channel.follower * auto_) * 16383.f;
        const std::array<float, 3> targetDelay {
            std::max(delayScale * shape.firstDelay, 2.f),
            std::max(delayScale * shape.secondDelay, 2.f),
            std::max(delayScale * shape.bodyDelay, 2.f),
        };
        std::array<float, 3> delay = channel.delay;
        std::array<float, 3> step {};
        for (std::size_t i = 0; i < delay.size(); ++i)
            step[i] = (targetDelay[i] - delay[i]) * (1.f / 64.f);
        channel.delay = targetDelay;

        const float feedbackGain = resonance_.current * shape.feedback;
        const float feedbackSmoothing = std::min(ratio_ * .5f, 1.f);
        const float feedbackRetention = 1.f - feedbackSmoothing;
        for (float& sample : audio) {
            const float input = feedbackGain * channel.feedback + sample;
            const auto position = channel.position++;
            const float first = allpass(channel.first, position, delay[0], shape.firstAllpass, input);
            const float second = allpass(channel.second, position, delay[1], shape.secondAllpass, first);
            sample = second * shape.secondMix + first * shape.firstMix;
            channel.body[position & 511u] = sample;
            const float delayed = readDelay(channel.body, position, delay[2]);
            channel.feedback = delayed * feedbackSmoothing + channel.feedback * feedbackRetention;
            for (std::size_t i = 0; i < delay.size(); ++i)
                delay[i] += step[i];
        }
    }

    void processChannel(Channel& channel, DryBlock detector, AudioBlock audio, float targetWet) noexcept {
        float follower = channel.follower * .05f;
        const float tracking = ratio_ * .002f;
        for (std::size_t i = 0; i < blockSize; i += 4)
            follower += (std::abs(detector[i] + detector[i + 2]) - follower) * tracking;
        channel.follower = std::min(follower * 20.f, 10.f);

        const float enableSum = targetWet + wet_;
        if (enableSum > 1.99f) {
            render(channel, audio);
        } else if (enableSum > .01f) {
            std::array<float, blockSize> wetAudio {};
            std::copy(audio.begin(), audio.end(), wetAudio.begin());
            render(channel, wetAudio);
            const float step = (targetWet * .1f + wet_ * .9f - wet_) * (1.f / 32.f);
            float dry = 1.f - wet_;
            for (std::size_t i = 0; i < blockSize; i += 2) {
                audio[i] = wetAudio[i] * wet_ + audio[i] * dry;
                audio[i + 1] = wetAudio[i + 1] * wet_ + audio[i + 1] * dry;
                wet_ += step;
                dry -= step;
            }
        }
    }

    std::array<Channel, 2> channels_ {};
    ScreamBodyControls controls_ {};
    Smoother scale_ {};
    Smoother resonance_ {};
    float ratio_ = 1.f;
    float auto_ = 1.f;
    float wet_ = 1.f;
};

} // namespace relay
