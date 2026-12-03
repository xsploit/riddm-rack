#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <vector>

namespace grainrelay {

class SynchronousWaveguideReference {
public:
    void prepare(int sampleRate) {
        sampleRate = std::clamp(sampleRate, 8000, 384000);
        const auto length = std::bit_ceil(static_cast<unsigned>(static_cast<double>(sampleRate) * .15));
        for (auto& bank : lines_)
            for (auto& line : bank)
                line.resize(length);
        mask_ = length - 1;
        rate_ = static_cast<float>(sampleRate);
        rateScale_ = 44100.f / rate_;
        reset();
    }

    void reset() {
        for (auto& bank : lines_)
            for (auto& line : bank)
                std::fill(line.begin(), line.end(), 0.f);
        dampingState_ = {};
        crossState_ = {};
        centers_ = {};
        targets_ = {};
        cursor_ = 0;
        frames_ = 0;
        crossfade_ = 0;
        size_ = 0.f;
    }

    void configure(float decay, float sizeFactor = 1.8f, float damping = 40.f) {
        sizeTarget_ = sizeFactor * rate_;
        const float decayDistance = 1.f - std::clamp(decay, 0.f, 1.f);
        feedback_ = 1.f - decayDistance * decayDistance;
        crossGain_ = -0.246f * feedback_;
        dampingInput_ = cubicWeight(1.f + (damping * rateScale_) * -.27f);
        dampingPole_ = 1.f - dampingInput_;
        crossPole_ = 1.f - cubicWeight(1.f + ((1.f - .9999f) * rateScale_) * -.27f);
        crossInput_ = 1.f - crossPole_;
    }

    void process(float& left, float& right) {
        if (lines_[0][0].empty())
            return;
        if ((frames_ & 1023u) == 0 && size_ != sizeTarget_)
            retune();
        const float oldWeight = static_cast<float>(crossfade_) * (1.f / 512.f);
        const float newWeight = 1.f - oldWeight;
        auto sum = std::array{0.f, 0.f};
        for (unsigned bank = 0; bank < 2; ++bank) {
            for (unsigned lane = 0; lane < 8; ++lane) {
                const auto& ring = lines_[bank][lane];
                auto& state = dampingState_[bank][lane];
                float delayed = ring[(cursor_ - centers_[bank][lane]) & mask_];
                if (crossfade_ > 0) {
                    const float next = ring[(cursor_ - targets_[bank][lane]) & mask_];
                    delayed = next * newWeight + delayed * oldWeight;
                }
                state = state * dampingPole_ + delayed * dampingInput_;
                if (lane == 0)
                    sum[bank] = state;
                else
                    sum[bank] += state;
            }
        }
        left += sum[0];
        right += sum[1];
        crossState_[0] = crossState_[0] * crossPole_ + left * crossInput_;
        crossState_[1] = crossState_[1] * crossPole_ + right * crossInput_;
        const auto cross = std::array{(right - crossState_[1]) * crossGain_,
                                      (left - crossState_[0]) * crossGain_};
        for (unsigned bank = 0; bank < 2; ++bank)
            for (unsigned lane = 0; lane < 8; ++lane)
                lines_[bank][lane][cursor_] = dampingState_[1 - bank][lane] * feedback_ + cross[bank];
        cursor_ = (cursor_ + 1) & mask_;
        if (crossfade_ > 0 && --crossfade_ == 0)
            centers_ = targets_;
        ++frames_;
    }

private:
    static float cubicWeight(float x) {
        return x < 0.f ? 1.f : 1.f - (x * x) * x;
    }

    void retune() {
        size_ = sizeTarget_;
        std::uint32_t seed = 0xffffffffu;
        for (auto& bank : targets_)
            for (auto& target : bank) {
                seed = seed * 0x0bb38435u + 0x3619636bu;
                const float random = static_cast<float>(seed) * 0x1p-32f;
                target = static_cast<unsigned>((random * .095f + .005f) * size_);
            }
        crossfade_ = 512;
    }

    std::array<std::array<std::vector<float>, 8>, 2> lines_{};
    std::array<std::array<float, 8>, 2> dampingState_{};
    std::array<float, 2> crossState_{};
    std::array<std::array<unsigned, 8>, 2> centers_{};
    std::array<std::array<unsigned, 8>, 2> targets_{};
    float rate_ = 48000.f;
    float rateScale_ = 1.f;
    float size_ = 0.f;
    float sizeTarget_ = 0.f;
    float feedback_ = 0.f;
    float crossGain_ = 0.f;
    float dampingInput_ = 1.f;
    float dampingPole_ = 0.f;
    float crossInput_ = 0.f;
    float crossPole_ = 1.f;
    unsigned mask_ = 0;
    unsigned cursor_ = 0;
    unsigned frames_ = 0;
    unsigned crossfade_ = 0;
};

} // namespace grainrelay
