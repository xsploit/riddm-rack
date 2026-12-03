#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace relay {

class MaximizerReference {
public:
    static constexpr int blockSize = 64;

    struct Settings {
        int input = 64;
        bool limiter = true;
        bool lookahead = false;
        int attack = 0;
        int release = 0;
        int output = 64;
        bool softClip = false;
        int softClipAmount = 127;
    };

    struct GainRamp {
        float inputStart;
        float inputEnd;
        float outputStart;
        float outputEnd;
    };

    void prepare(unsigned sampleRate) noexcept {
        sampleRate_ = static_cast<float>(sampleRate);
        channels_ = {};
        inputGain_ = {};
        outputGain_ = {};
        configure(settings_);
    }

    void configure(Settings settings) noexcept {
        settings_ = settings;
        constexpr std::array attackTimes{0.004f, 0.016f, 0.064f};
        attack_ = 1.f - std::exp(-4.6f / (sampleRate_ * attackTimes[std::clamp(settings.attack, 0, 2)]));
        releaseSeconds_ = settings.release == 1 ? 0.4f : 0.15f;
        peakRelease_ = 1.f - std::exp(-57.5f / sampleRate_);
        autoFactor_ = std::exp(-10.f / sampleRate_);
        const float oneMinusAutoFactor = 1.f - autoFactor_;
        autoScale_ = oneMinusAutoFactor * oneMinusAutoFactor;
        lookahead_ = settings.lookahead
            ? std::clamp(static_cast<int>(sampleRate_ * 0.004f), 0, 1023)
            : 0;
        ceiling_ = settings.lookahead ? 0.93f : 0.8f;
        clipAmount_ = static_cast<float>(std::clamp(settings.softClipAmount, 0, 127))
            * 0.005118110217154026f + 0.01f;
        const float inputTarget = amplitude(settings.input);
        const float outputTarget = amplitude(settings.output) * 0.99f;
        configureGain(inputGain_, inputTarget);
        configureGain(outputGain_, outputTarget);
    }

    // Invoke once at the audio quantum boundary. Both channels share the same
    // control trajectory and have their own peak, gain and delay state.
    void processBlock(const float* left, const float* right, float* outLeft, float* outRight) noexcept {
        const GainRamp gains = advanceGains();
        if (outLeft)
            processChannel(0, left, outLeft, gains);
        if (outRight)
            processChannel(1, right, outRight, gains);
    }

    void processChannel(unsigned channel, const float* input, float* output, GainRamp gains) noexcept {
        auto& state = channels_[channel];
        float inputGain = gains.inputStart;
        const float inputStep = (gains.inputEnd - inputGain) * (1.f / blockSize);
        for (int i = 0; i < blockSize; ++i) {
            output[i] = input ? inputGain * input[i] : 1.0e-8f;
            inputGain += inputStep;
        }

        if (settings_.limiter) {
            const bool adaptive = settings_.release == 2;
            const float releaseSeconds = releaseSeconds_ + (adaptive
                ? std::clamp((state.autoSecond * autoScale_ - 0.4f) * 0.4f, 0.f, 0.3f)
                : 0.f);
            const float release = 1.f - std::exp(-4.6f / (sampleRate_ * releaseSeconds));
            float outputGain = gains.outputStart;
            const float outputStep = (gains.outputEnd - outputGain) * (1.f / blockSize);
            for (int i = 0; i < blockSize; ++i) {
                const float driven = output[i];
                const float magnitude = std::abs(driven);
                if (adaptive) {
                    state.autoFirst = state.autoFirst * autoFactor_ + magnitude;
                    state.autoSecond = state.autoSecond * autoFactor_ + state.autoFirst;
                }

                float sample = driven;
                float detected = magnitude;
                if (lookahead_ > 0) {
                    sample = state.delay[state.position];
                    state.delay[state.position] = driven;
                    int tap = state.position - lookahead_ / 2;
                    if (tap < 0)
                        tap += lookahead_;
                    detected = std::max(std::abs(state.delay[tap]), magnitude);
                    if (++state.position > lookahead_)
                        state.position = 0;
                }
                state.peak = detected > state.peak
                    ? detected : state.peak + (detected - state.peak) * peakRelease_;
                const float target = state.peak < ceiling_ ? 1.f : ceiling_ / state.peak;
                const float change = target - state.gain;
                state.gain += (change > 0.f ? release : attack_) * change;
                output[i] = (state.gain * outputGain) * sample;
                outputGain += outputStep;
            }
            if (std::abs(state.autoFirst) < 1.e-8f)
                state.autoFirst = 0.f;
            if (std::abs(state.autoSecond) < 1.e-8f)
                state.autoSecond = 0.f;
        }

        if (settings_.softClip) {
            const float normalization = 0.49f / clipAmount_;
            for (int i = 0; i < blockSize; ++i)
                output[i] = softClip(output[i], clipAmount_, normalization);
        }
    }

    static float amplitude(int rawKnob) noexcept {
        return std::exp(static_cast<float>(std::clamp(rawKnob, 0, 127))
            * 0.021674999967217445f - 1.3871999979019165f);
    }

private:
    struct ChannelState {
        std::array<float, 1024> delay{};
        int position = 0;
        float peak = 0.f;
        float gain = 1.f;
        float autoFirst = 0.f;
        float autoSecond = 0.f;
    };

    struct SmoothedGain {
        float value = 1.0e-8f;
        float target = 1.0e-8f;
        float retention = 1.0e-8f;
    };

    static void configureGain(SmoothedGain& gain, float target) noexcept {
        if (gain.target == target)
            return;
        gain.target = target;
        const float change = std::abs(gain.value - target) * 0.4f / 2.f;
        gain.retention = std::clamp(1.f - change, 0.75f, 0.9999f);
    }

    static float advanceGain(SmoothedGain& gain) noexcept {
        const float old = gain.value;
        if (old != gain.target) {
            gain.value = gain.target * (1.f - gain.retention) + old * gain.retention;
            if (std::abs(gain.value - gain.target) < 2.f * 1.e-5f)
                gain.value = gain.target;
        }
        return old;
    }

    GainRamp advanceGains() noexcept {
        const float oldInput = advanceGain(inputGain_);
        const float oldOutput = advanceGain(outputGain_);
        return {oldInput, inputGain_.value, oldOutput, outputGain_.value};
    }

    static float softClip(float x, float amount, float normalization) noexcept {
        const float a = x + amount;
        const float b = x - amount;
        const float first = a > 1.f ? a + 1.5f : a < -1.f ? 1.5f - a : (a * a) * 0.5f + 2.f;
        const float second = b > 1.f ? -1.5f - b : b < -1.f ? b - 1.5f : -2.f - (b * b) * 0.5f;
        return (first + second) * normalization;
    }

    Settings settings_{};
    std::array<ChannelState, 2> channels_{};
    SmoothedGain inputGain_{};
    SmoothedGain outputGain_{};
    float sampleRate_ = 48000.f;
    float attack_ = 0.f;
    float releaseSeconds_ = 0.f;
    float peakRelease_ = 0.f;
    float autoFactor_ = 0.f;
    float autoScale_ = 0.f;
    float ceiling_ = 0.8f;
    float clipAmount_ = 0.f;
    int lookahead_ = 0;
};

} // namespace relay
