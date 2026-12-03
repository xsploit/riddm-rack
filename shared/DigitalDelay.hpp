#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

namespace delay_reference {

enum class Mode { off, active, bypass };

struct Parameters {
    int milliseconds = 500;
    int steps = 3;
    int feedback = 40;
    int pan = 0;
    int balance = 127;
    bool sync = true;
    bool triplet = false;
    Mode mode = Mode::active;
};

inline double delaySeconds(const Parameters& controls, double bpm) {
    if (!controls.sync)
        return std::clamp(controls.milliseconds, 1, 2000) * 0.001;
    return std::clamp(controls.steps, 1, 16) * 60.0 /
        (std::max(1., bpm) * (controls.triplet ? 3. : 4.));
}

class DigitalDelay {
public:
    static constexpr std::size_t blockSize = 64;
    using AudioBlock = std::span<float, blockSize>;

    void prepare(double sampleRate) {
        sampleRate_ = std::isfinite(sampleRate)
            ? static_cast<int>(std::clamp(sampleRate, 1000., 768000.)) : 44100;
        buffer_.resize(static_cast<std::size_t>(2 * sampleRate_));
        reset();
    }

    void reset() noexcept {
        clearDelay();
        cursor_ = 0;
        blockPosition_ = 0;
        configured_ = false;
        continuous_ = false;
        moving_ = false;
        tempoSmooth_ = 120000.;
        tempoCurrent_ = 120000.;
        tempoBlend_ = static_cast<double>(.4f);
        pan_ = {};
        feedback_ = {};
        balance_ = {};
    }

    void configure(const Parameters& controls, double bpm) noexcept {
        constexpr float byteToUnit = 1.f / 127.f;
        const int pan = std::clamp(controls.pan, -64, 63);
        pan_.set(std::clamp(static_cast<float>(pan) * (pan > 0 ? (1.f / 63.f) : (1.f / 64.f)) + noise,
                            -1.f, 1.f));
        feedback_.set(std::clamp(std::clamp(controls.feedback, 0, 127) * byteToUnit + noise, -1.f, 1.f));
        balance_.set(std::clamp(controls.balance, 0, 127) * byteToUnit);

        double milliseconds = std::clamp(controls.milliseconds, 1, 2000);
        if (controls.sync) {
            const double validBpm = std::isfinite(bpm) ? std::clamp(bpm, 1., 1000.) : 120.;
            const int transportTempo = static_cast<int>(std::round(validBpm * 1000.));
            tempoSmooth_ = transportTempo * .09999999999999998 + tempoSmooth_ * .9;
            if (std::abs(static_cast<int>(tempoSmooth_) - static_cast<int>(tempoCurrent_)) <= 1000) {
                if (tempoBlend_ > .001)
                    tempoBlend_ *= .986;
            } else {
                tempoBlend_ = 1.;
            }
            tempoCurrent_ = (1. - tempoBlend_) * tempoCurrent_ + tempoBlend_ * tempoSmooth_;
            const int subdivisions = controls.triplet ? 3 : 4;
            const int tempo = std::max(static_cast<int>(tempoCurrent_), 1);
            milliseconds = (60000000. * std::clamp(controls.steps, 1, 16)) / (tempo * subdivisions);
        }

        targetDelay_ = std::clamp(static_cast<int>((sampleRate_ * milliseconds) * .001),
                                  1, static_cast<int>(buffer_.size()) - 1);
        if (!configured_ || std::abs(static_cast<int>(currentDelay_) - targetDelay_) <= 1)
            currentDelay_ = targetDelay_;
        if (configured_ && mode_ == Mode::active && controls.mode != Mode::active)
            clearDelay();
        mode_ = controls.mode;
        configured_ = true;
    }

    void process(float& left, float& right) noexcept {
        if (!configured_)
            return;
        if (mode_ != Mode::active) {
            if (mode_ == Mode::off)
                left = right = 0.f;
            continuous_ = false;
            return;
        }

        if (blockPosition_ == 0) {
            moving_ = static_cast<int>(currentDelay_) != targetDelay_;
            pan_.beginBlock(continuous_);
            feedback_.beginBlock(continuous_);
            balance_.beginBlock(continuous_);
            continuous_ = true;
        }

        if (moving_)
            currentDelay_ = .9999 * currentDelay_ + .00009999999999998899 * targetDelay_;
        const int integer = static_cast<int>(currentDelay_);
        const int count = static_cast<int>(buffer_.size());
        int tapPosition = cursor_ - integer;
        if (tapPosition < 0)
            tapPosition += count;
        float tap = readTap(tapPosition,count);
        if (moving_) {
            const int previous = tapPosition > 0 ? tapPosition - 1 : count - 1;
            const float portion = static_cast<float>(currentDelay_ - integer);
            tap = (1.f - portion) * tap + portion * readTap(previous,count);
        }

        const float loopInput = tap * feedback_.value[blockPosition_] + (left + right);
        // Keep the unity-feedback detent usable without allowing sustained input to grow the loop indefinitely.
        buffer_[cursor_] = std::isfinite(loopInput) ? std::clamp(loopInput,-loopCeiling,loopCeiling) : 0.f;
        if (validFrames_ < count) ++validFrames_;
        if (++cursor_ == count)
            cursor_ = 0;
        const float pan = pan_.value[blockPosition_];
        const float mix = balance_.value[blockPosition_];
        const float dry = 1.f - mix;
        left = left * dry + ((1.f - pan) * tap) * mix;
        right = right * dry + ((1.f + pan) * tap) * mix;
        blockPosition_ = (blockPosition_ + 1) % blockSize;
    }

    void processBlock(AudioBlock left, AudioBlock right) noexcept {
        for (std::size_t i = 0; i < blockSize; ++i)
            process(left[i], right[i]);
    }

private:
    static constexpr float noise = 1.e-8f;
    static constexpr float loopCeiling = 4.f;

    struct Smoother {
        std::array<float, blockSize> value{};
        float target = 0.f;
        bool settled = true;

        void set(float next) noexcept {
            if (next != target) {
                target = next;
                settled = false;
            }
        }

        void beginBlock(bool continuous) noexcept {
            if (settled)
                return;
            if (!continuous) {
                value.fill(target);
                settled = true;
                return;
            }
            const float feed = .002f * target;
            float current = value.back();
            for (float& sample : value) {
                current = .998f * current + feed;
                sample = current;
            }
            if (std::abs(target - current) < .0001f) {
                value.fill(current);
                settled = true;
            }
        }
    };

    void clearDelay() noexcept {
        validFrames_ = 0;
        currentDelay_ = targetDelay_;
    }

    float readTap(int index, int count) const noexcept {
        const int age = cursor_ - index;
        return (age > 0 ? age : age + count) <= validFrames_ ? buffer_[index] : noise;
    }

    std::vector<float> buffer_{noise, noise};
    int sampleRate_ = 44100;
    int cursor_ = 0;
    int validFrames_ = 0;
    int targetDelay_ = 1;
    double currentDelay_ = 1.;
    double tempoSmooth_ = 120000.;
    double tempoCurrent_ = 120000.;
    double tempoBlend_ = static_cast<double>(.4f);
    std::size_t blockPosition_ = 0;
    Smoother pan_;
    Smoother feedback_;
    Smoother balance_;
    Mode mode_ = Mode::active;
    bool configured_ = false;
    bool continuous_ = false;
    bool moving_ = false;
};

}  // namespace delay_reference
