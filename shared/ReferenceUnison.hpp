#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>

namespace relay {

struct ReferenceUnisonControls {
    int voices = 2;
    int detune = 12;
    int wet = 8;
    bool enabled = true;
};

class ReferenceUnison {
public:
    using AudioBlock = std::span<float, 64>;

    void prepare(double sampleRate) noexcept {
        sampleRate_ = std::isfinite(sampleRate)
            ? static_cast<int>(std::clamp(sampleRate, 8000., 384000.)) : 44100;
        reset();
    }

    void reset() noexcept {
        channels_ = {};
        random_ = 0;
        retargetInterval_ = 0;
        retargetCountdown_ = 0;
        retargetVoice_ = 0;
        configure(controls_);
    }

    void configure(ReferenceUnisonControls controls, float detuneCV = 0.f) noexcept {
        controls.voices = std::clamp(controls.voices, 0, 2);
        controls.detune = std::clamp(controls.detune, 0, 127);
        controls.wet = std::clamp(controls.wet, 0, 127);
        voiceCount_ = 16 >> controls.voices;
        controls_ = controls;
        const float wet = static_cast<float>(controls.wet) * (1.f / 127.f);
        wetGain_ = wet + 1.e-8f;
        dryGain_ = 1.f - wet;
        const float cv = std::isfinite(detuneCV) ? std::clamp(detuneCV, -1.f, 1.f) : 0.f;
        const int detune = std::clamp(controls.detune + static_cast<int>(cv * 127.f), 0, 127);
        const int interval = sampleRate_ / (2 * detune + 8);
        if (interval != retargetInterval_) {
            retargetInterval_ = interval;
            retargetCountdown_ = interval / 16 - 1;
            for (auto& channel : channels_)
                for (int voice = 0; voice < 16; ++voice)
                    retarget(channel, voice);
            retargetVoice_ = 0;
        }
    }

    void processBlock(AudioBlock left, AudioBlock right) noexcept {
        if (!controls_.enabled)
            return;

        advanceRetargetCountdown();
        renderChannel<false>(channels_[0], left, nullptr);
        renderChannel<false>(channels_[1], right, nullptr);
    }

    void processMonoToStereo(AudioBlock left, AudioBlock right) noexcept {
        if (!controls_.enabled) {
            std::copy(left.begin(), left.end(), right.begin());
            return;
        }

        advanceRetargetCountdown();
        renderChannel<true>(channels_[0], left, right.data());
    }

private:
    struct Channel {
        std::array<int, 16> delayQ15{};
        std::array<int, 16> step{};
        std::array<float, 4096> ring{};
        int writeIndex = 0;
    };

    void advanceRetargetCountdown() noexcept {
        if (retargetCountdown_ == 0) {
            retargetVoice_ = (retargetVoice_ + 1) & 15;
            retargetCountdown_ = retargetInterval_ / 16;
        }
        --retargetCountdown_;
    }

    void retarget(Channel& channel, int voice) noexcept {
        random_ = 0x0bb38435u * random_ + 0x3619636bu;
        const std::uint32_t product = (random_ >> 8) * static_cast<std::uint32_t>(sampleRate_ / 1000);
        const auto delay = std::bit_cast<std::int32_t>(product) / 44;
        channel.step[voice] = (delay - channel.delayQ15[voice]) / (retargetInterval_ * 32);
    }

    template<bool split>
    void renderChannel(Channel& channel, AudioBlock samples, float* right) noexcept {
        if (retargetCountdown_ == 0)
            retarget(channel, retargetVoice_);

        for (std::size_t i = 0; i < samples.size(); i += 2) {
            const float dryFirst = samples[i];
            const float drySecond = samples[i + 1];
            channel.ring[channel.writeIndex] = dryFirst;
            channel.ring[(channel.writeIndex + 1) & 4095] = drySecond;
            channel.writeIndex = (channel.writeIndex + 2) & 4095;

            for (int voice = 0; voice < 16; ++voice)
                channel.delayQ15[voice] += channel.step[voice];

            float wet[2][2]{};
            for (int voice = 0; voice < voiceCount_; ++voice) {
                const int delay = channel.delayQ15[voice];
                const int tap = channel.writeIndex - (delay >> 15);
                const float past = static_cast<float>((delay >> 7) & 255) * (1.f / 256.f);
                const float current = 1.f - past;
                const float first = channel.ring[tap & 4095];
                const float second = channel.ring[(tap + 1) & 4095];
                const float third = channel.ring[(tap + 2) & 4095];
                const float pastFirst = first * past;
                const float currentFirst = second * current;
                const float pastSecond = second * past;
                const float currentSecond = third * current;
                auto& [wetFirst, wetSecond] = wet[split ? voice & 1 : 0];
                if ((voice & (split ? 2 : 1)) == 0) {
                    wetFirst = (wetFirst + pastFirst) + currentFirst;
                    wetSecond = currentSecond + (wetSecond + pastSecond);
                } else {
                    wetFirst = (wetFirst - pastFirst) - currentFirst;
                    wetSecond = (wetSecond - pastSecond) - currentSecond;
                }
            }
            samples[i] = mix(dryFirst, wet[0][0]);
            samples[i + 1] = mix(drySecond, wet[0][1]);
            if constexpr (split) {
                right[i] = mix(dryFirst, wet[1][0]);
                right[i + 1] = mix(drySecond, wet[1][1]);
            }
        }
    }

    float mix(float dry, float wet) const noexcept {
        const float wetSample = wet * .25f;
        return controls_.wet == 127 ? wetSample : dry * dryGain_ + wetSample * wetGain_;
    }

    std::array<Channel, 2> channels_{};
    ReferenceUnisonControls controls_{};
    std::uint32_t random_ = 0;
    int sampleRate_ = 44100;
    int voiceCount_ = 4;
    int retargetInterval_ = 0;
    int retargetCountdown_ = 0;
    int retargetVoice_ = 0;
    float wetGain_ = 0.f;
    float dryGain_ = 1.f;
};

}  // namespace relay
