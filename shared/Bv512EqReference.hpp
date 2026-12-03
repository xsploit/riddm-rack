#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace grainrelay {

// Time-domain BV512 EQ. A sample-domain interface with a
// 64-frame internal coefficient clock matches Reason's four-lane render kernel.
class Bv512EqReference {
public:
    using Block = std::array<float, 64>;

    struct Controls {
        int mode = 2;
        int bands = 3;
        int shift = 0;
        std::array<int, 32> levels {};
        unsigned mutedCvPorts = 0;
    };

    void prepare(int sampleRate) {
        sampleRate_ = std::clamp(sampleRate, 8000, 384000);
        const double base = std::pow(16.0, 1.0 / 128.0);
        level_[0] = 1e-8f;
        for (int raw = 1; raw < int(level_.size()); ++raw) {
            const float normalized = float(raw) * (1.0f / 127.0f);
            level_[raw] = float(double(normalized) * std::pow(base, raw) * 0.06386857479810715);
        }
        reset();
    }

    void reset() {
        channel_ = {};
        activeBands_ = -1;
        activeShift_ = 128;
        activeMode_ = 2;
        clock_ = 0;
    }

    void configure(Controls controls) { controls_ = controls; }

    std::pair<float, float> process(float left, float right) {
        if (clock_ == 0)
            beginBlock();
        if (++clock_ == 64)
            clock_ = 0;
        if (activeMode_ == 0)
            return {};
        if (activeMode_ != 1)
            return {left, right};
        return {tick(channel_[0], left), tick(channel_[1], right)};
    }

    bool processRackBlock(Block& left, Block& right, std::array<bool, 2> inputActive) {
        beginBlock();
        if (activeMode_ == 0) {
            left.fill(silentSample);
            right.fill(silentSample);
            return false;
        }
        if (activeMode_ != 1)
            return inputActive[0] || inputActive[1];
        renderRackChannel(channel_[0], left, inputActive[0]);
        renderRackChannel(channel_[1], right, inputActive[1]);
        return !channel_[0].asleep || !channel_[1].asleep;
    }

private:
    static constexpr float silentSample = 1.e-8f;

    struct Coefficients {
        float a = 0;
        float b = 0;
        float c = 0;
        float d = 0;
        float output = 0;
    };
    struct Band {
        float a1 = 0;
        float a2 = 0;
        float b1 = 0;
        float b2 = 0;
        float gain = 0;
        float step = 0;
    };
    struct Channel {
        float x1 = 0;
        float x2 = 0;
        float x3 = 0;
        std::array<Band, 32> band {};
        bool asleep = false;
    };

    bool tailIsQuiet(const Channel& channel) const {
        constexpr float threshold = 4.e-5f;
        for (int index = 0; index < (4 << activeBands_); ++index) {
            const auto& band = channel.band[index];
            const float scale = coefficient_[index].output;
            if (std::abs(band.a1 * scale) >= threshold || std::abs(band.a2 * scale) >= threshold ||
                std::abs(band.b1 * scale) >= threshold || std::abs(band.b2 * scale) >= threshold)
                return false;
        }
        return true;
    }

    void renderRackChannel(Channel& channel, Block& audio, bool inputActive) const {
        channel.asleep = !inputActive && (channel.asleep || tailIsQuiet(channel));
        if (channel.asleep) {
            audio.fill(silentSample);
            return;
        }
        for (auto& sample : audio)
            sample = tick(channel, inputActive ? sample : silentSample);
    }

    void updateCoefficients(int bands, int shift) {
        constexpr std::array<float, 4> separation {0.4f, 0.66f, 0.825f, 0.91f};
        const float spacing = separation[bands];
        const float width = 1.0f - spacing;
        float frequency = (1.0f / float(sampleRate_)) * 11000.0f;
        const float shiftRatio = std::pow(2.0f, -1.0f - float(shift) * 0.015748031437397003f) * 2.0f;
        const float normalizedDamping = 1.0f / (1.6f / width);
        const float widthAdjusted = std::abs(width * 0.15f + spacing);

        for (int index = (4 << bands) - 1; index >= 0; --index) {
            const float upper = (1.0f / shiftRatio) * frequency;
            const float lower = upper * spacing;
            const float a = std::cos(upper * 6.2831854820251465f);
            const float b = std::exp((upper * -3.1415927410125732f) * normalizedDamping);
            const float secondPower = std::exp((upper * -6.2831854820251465f) * normalizedDamping);
            const float c = std::cos(lower * 6.2831854820251465f);
            const float d = std::exp((lower * -3.1415927410125732f) * normalizedDamping);
            auto& coefficient = coefficient_[index];
            coefficient.a = b * (a + a);
            coefficient.b = secondPower;
            coefficient.c = d * (c + c);
            coefficient.d = std::exp((lower * -6.2831854820251465f) * normalizedDamping);
            coefficient.output = ((1.0f - coefficient.a) + coefficient.b) * (width * width);
            frequency *= widthAdjusted * widthAdjusted;
        }
    }

    void beginBlock() {
        const int mode = controls_.bands == 4 ? 2 : std::clamp(controls_.mode, 0, 2);
        const int bands = std::clamp(controls_.bands, 0, 3);
        const int shift = std::clamp(controls_.shift, -64, 63);
        if (activeMode_ == 1 && mode != 1)
            channel_ = {};
        activeMode_ = mode;
        if (bands != activeBands_) {
            channel_ = {};
            activeBands_ = bands;
            activeShift_ = 128;
        }
        if (activeMode_ != 1)
            return;
        if (shift != activeShift_) {
            updateCoefficients(bands, shift);
            activeShift_ = shift;
        }
        for (int index = 0; index < (4 << bands); ++index) {
            const float level = level_[std::clamp(controls_.levels[index], 0, 127)];
            const int port = bands == 3 ? index / 2 : index;
            const float target = controls_.mutedCvPorts & (1u << port) ? 0.f :
                                 coefficient_[index].output * (level * 2.5f + 1e-8f);
            for (auto& channel : channel_)
                channel.band[index].step = (target - channel.band[index].gain) * (1.0f / 64.0f);
        }
    }

    float tick(Channel& channel, float input) const {
        const float pre = (((input - channel.x1) - channel.x2) + channel.x3) + 1e-10f;
        channel.x3 = channel.x2;
        channel.x2 = channel.x1;
        channel.x1 = input;

        std::array<float, 4> sum {};
        for (int index = 0; index < (4 << activeBands_); ++index) {
            auto& band = channel.band[index];
            const auto& coeff = coefficient_[index];
            const float first = (pre + band.a1 * coeff.a) - band.a2 * coeff.b;
            const float second = (band.b1 * coeff.c + first) - band.b2 * coeff.d;
            band.a2 = band.a1;
            band.a1 = first;
            band.b2 = band.b1;
            band.b1 = second;
            band.gain += band.step;
            sum[index & 3] += second * band.gain;
        }
        return (sum[0] + sum[1]) + (sum[2] + sum[3]);
    }

    int sampleRate_ = 44100;
    int clock_ = 0;
    int activeBands_ = -1;
    int activeShift_ = 128;
    int activeMode_ = 2;
    Controls controls_ {};
    std::array<Channel, 2> channel_ {};
    std::array<Coefficients, 32> coefficient_ {};
    std::array<float, 128> level_ {};
};

} // namespace grainrelay
