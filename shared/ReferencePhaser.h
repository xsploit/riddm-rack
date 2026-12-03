#pragma once

#include "PhaserRackClock.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace relay {

struct PhaserControls {
    int frequency = 54;
    int width = 62;
    int split = 100;
    int rate = 82;
    int amount = 13;
    int feedback = 31;
    bool tempoSync = true;
    bool enabled = true;
};

// Reproduces the PH-90 audio path and panel mappings. All table storage is
// fixed-size. Call prepare outside the audio thread when the sample rate changes.
class ReferencePhaser {
public:
    static constexpr std::size_t blockSize = 64;

    void prepare(double sampleRate) noexcept {
        rate_ = std::isfinite(sampleRate) && sampleRate >= 8000. ? sampleRate : 44100.;
        const float sampleRateFloat = static_cast<float>(rate_);
        const float normalizedStart = static_cast<float>(
            static_cast<double>(17640.f / sampleRateFloat) * 0.0006196537876912596);
        for (std::size_t row = 0; row < coefficients_.size(); ++row) {
            const float upperQ = static_cast<float>(.5 * std::pow(1.4142, .5 * static_cast<double>(row)));
            for (std::size_t i = 0; i < frequencies; ++i) {
                const float f = std::min(.49f, static_cast<float>(
                    std::pow(1.007246412223704, static_cast<double>(i)) * normalizedStart));
                const float position = static_cast<float>(i) * (1.f / 1024.f);
                const float q = position * upperQ + (1.f - position) * .5f;
                const float inverseQ = 1.f / q;
                const float poleRadius = std::exp((-3.1415927410125732f * f) * inverseQ);
                const float poleRadiusSquared = std::exp((-6.2831854820251465f * f) * inverseQ);
                const double angle = static_cast<double>(6.2831854820251465f * f);
                coefficients_[row][i] = {
                    static_cast<float>((2. * std::cos(angle)) * poleRadius), poleRadiusSquared
                };
            }
        }

        const double rateBase = 319586043.92997164 / static_cast<double>(sampleRateFloat / 64.f);
        for (std::size_t i = 0; i < rateSteps_.size(); ++i) {
            const auto raw = static_cast<std::uint32_t>(
                std::pow(1.0594630943592953, static_cast<double>(i)) * rateBase);
            rateSteps_[i] = raw >> 2;
        }
        prepared_ = true;
        configure(controls_);
        reset();
    }

    void reset() noexcept {
        channels_ = {};
        center_ = 1.e-8f;
        feedback_ = 1.e-8f;
        spacing_ = 1.e-8f;
        triangle_ = 0.f;
        phase_ = 0;
        nextBeat_ = 0.;
        rackSyncTick_ = 0.;
    }

    void resetRack() noexcept {
        reset();
        controls_.tempoSync = false;
        targetCenter_ = targetFeedback_ = targetSpacing_ = 1.e-8f;
        depth_ = 0.f;
        phaseStep_ = 0;
    }

    void advanceWithoutAudio(double bpm, double startBeat, const PhaserTempoFrame* tempo = nullptr) noexcept {
        updateBlock(bpm,startBeat,tempo);
    }

    bool tailQuiet() const noexcept {
        constexpr double limit = .000039999998989515007;
        return std::ranges::all_of(channels_,[&](const auto& channel) {
            return std::abs(channel.previousWetAndDry) < limit &&
                std::ranges::all_of(channel.allpass,[&](const auto& section) {
                    return std::abs(section.first - section.second) < limit;
                });
        });
    }

    void restartAudioAtTarget() noexcept {
        channels_ = {};
        center_ = targetCenter_;
        spacing_ = targetSpacing_;
    }

    void configure(PhaserControls controls) noexcept {
        controls.frequency = std::clamp(controls.frequency, 0, 127);
        controls.width = std::clamp(controls.width, 0, 127);
        controls.split = std::clamp(controls.split, 0, 127);
        controls.rate = std::clamp(controls.rate, 0, 127);
        controls.amount = std::clamp(controls.amount, 0, 127);
        controls.feedback = std::clamp(controls.feedback, 0, 127);
        controls_ = controls;

        targetCenter_ = static_cast<float>(controls.frequency) * 8.0551176071167f;
        depth_ = static_cast<float>(controls.amount) * 4.02755880355835f;
        row_ = static_cast<int>(21.69999885559082f - static_cast<float>(controls.split) * 0.17086614668369293f);
        constexpr float normalize = 0.007874015718698502f;
        rateIndex_ = static_cast<int>((static_cast<float>(controls.rate) * normalize) * 127.f);
        phaseStep_ = rateSteps_[static_cast<std::size_t>(rateIndex_)];
        float spacing = static_cast<float>(controls.width) * normalize;
        float feedback = static_cast<float>(controls.feedback) * 0.007244094740599394f + 1.e-8f;
        if (rateIndex_ > 95) {
            const float retention = 1.f - static_cast<float>(rateIndex_ - 95) * .01f;
            if (feedback > .8f)
                feedback *= retention;
            if (spacing < .3f)
                spacing = .3f - (.3f - spacing) * retention;
        }
        targetFeedback_ = feedback;
        targetSpacing_ = spacing * 245.51998901367188f + .019999999552965164f;
    }

    void processBlock(std::span<const float, blockSize> left, std::span<const float, blockSize> right,
                      std::span<float, blockSize> outputLeft, std::span<float, blockSize> outputRight,
                      double bpm = 120., double startBeat = std::numeric_limits<double>::quiet_NaN(),
                      const PhaserTempoFrame* rackTempo = nullptr) noexcept {
        updateBlock(bpm, startBeat, rackTempo);
        if (!prepared_ || !controls_.enabled) {
            copyIfSeparate(left, outputLeft);
            copyIfSeparate(right, outputRight);
            return;
        }
        renderChannel(channels_[0], left, outputLeft, triangle_);
        renderChannel(channels_[1], right, outputRight, triangle_);
    }

    // With only the left rack input connected and two outputs, Reason uses
    // opposite LFO offsets on the two copies of the mono input.
    void processSplitMono(std::span<const float, blockSize> input, std::span<float, blockSize> outputLeft,
                          std::span<float, blockSize> outputRight, double bpm = 120.,
                          double startBeat = std::numeric_limits<double>::quiet_NaN(),
                          const PhaserTempoFrame* rackTempo = nullptr) noexcept {
        updateBlock(bpm, startBeat, rackTempo);
        if (!prepared_ || !controls_.enabled) {
            copyIfSeparate(input, outputRight);
            copyIfSeparate(input, outputLeft);
            return;
        }
        // Read the input for both channels even when an output aliases it.
        std::array<float, blockSize> dry {};
        std::copy(input.begin(), input.end(), dry.begin());
        renderChannel(channels_[0], dry, outputLeft, triangle_);
        renderChannel(channels_[1], dry, outputRight, -triangle_);
    }

private:
    static constexpr std::size_t frequencies = 1024;
    static constexpr std::size_t sections = 4;
    using Coefficients = std::array<float, 2>;

    struct Section {
        double first = 0.;
        double second = 0.;
        double coefficientA = 0.;
        double coefficientB = 0.;
    };

    struct Channel {
        double previousWetAndDry = 0.;
        std::array<Section, sections> allpass {};
    };

    static void copyIfSeparate(std::span<const float, blockSize> from,
                               std::span<float, blockSize> to) noexcept {
        if (from.data() != to.data())
            std::copy(from.begin(), from.end(), to.begin());
    }

    void updateBlock(double bpm, double startBeat, const PhaserTempoFrame* rackTempo = nullptr) noexcept {
        const double beat = std::isfinite(startBeat) ? startBeat : nextBeat_;
        const double tempo = std::isfinite(bpm) && bpm > 0. ? bpm : 120.;
        nextBeat_ = beat + (static_cast<double>(blockSize) / rate_) * tempo / 60.;
        if (controls_.tempoSync) {
            // The native tempo phase multiplies the integer 15,360 PPQ tick by
            // the chosen Q32 ratio, naturally wrapping at two to the power 32.
            constexpr std::array<std::uint32_t, 16> factors {
                17476, 23301, 34952, 39945, 46603, 55924, 69905, 93206,
                139810, 186413, 279620, 372827, 559240, 838860, 1118481, 2236962
            };
            constexpr double phaseRange = 4294967296.;
            double tick;
            if (rackTempo) {
                if (rackTempo->absoluteTick)
                    rackSyncTick_ = static_cast<double>(*rackTempo->absoluteTick);
                else
                    rackSyncTick_ += rackTempo->stationaryStep;
                tick = rackSyncTick_;
            } else {
                tick = std::fmod(beat, phaseRange) * 15360.;
            }
            const double ticks = std::fmod(std::trunc(tick), phaseRange);
            phase_ = static_cast<std::uint32_t>(static_cast<std::int64_t>(ticks))
                * factors[static_cast<std::size_t>(rateIndex_ / 8)];
        } else {
            phase_ += phaseStep_;
        }

        const auto phase = std::bit_cast<std::int32_t>(phase_);
        const std::int32_t triangle = phase > 0 ? 0x40000000 - phase : phase + 0x40000000;
        const float modulation = (static_cast<float>(triangle) * depth_) * 9.313225884932663e-11f;
        triangle_ = modulation + triangle_ * .8999999761581421f;
        center_ = targetCenter_ * .19999998807907104f + center_ * .800000011920929f;
        feedback_ = targetFeedback_ * .19999998807907104f + feedback_ * .800000011920929f;
        spacing_ = targetSpacing_ * .19999998807907104f + spacing_ * .800000011920929f;
    }

    void renderChannel(Channel& channel, std::span<const float, blockSize> input,
                       std::span<float, blockSize> output, float modulation) noexcept {
        int index = std::clamp(static_cast<int>(modulation + center_), 0, 1023);
        const int spacing = static_cast<int>(spacing_);
        const auto& row = coefficients_[static_cast<std::size_t>(row_)];
        std::array<std::array<double, 2>, sections> advance {};
        for (std::size_t s = 0; s < sections; ++s) {
            const auto& target = row[static_cast<std::size_t>(index)];
            auto& state = channel.allpass[s];
            advance[s] = {
                (static_cast<double>(target[0]) - state.coefficientA) * .03125,
                (static_cast<double>(target[1]) - state.coefficientB) * .03125,
            };
            index = std::min(index + spacing, 1023);
        }

        const double feedback = feedback_;
        for (std::size_t i = 0; i < blockSize; ++i) {
            const double dry = input[i];
            double wet = feedback * channel.previousWetAndDry + dry;
            for (std::size_t s = 0; s < sections; ++s) {
                auto& state = channel.allpass[s];
                const double fromFirst = state.coefficientA * state.first;
                const double fromSecond = state.coefficientB * state.second;
                // The native order for sections after the first adds the previous
                // section output to the first state product before subtracting.
                const double transfer = (fromFirst + wet) - fromSecond;
                wet = (state.second - fromFirst) + transfer * state.coefficientB;
                state.second = state.first;
                state.first = transfer;
            }
            channel.previousWetAndDry = wet + dry;
            output[i] = static_cast<float>(channel.previousWetAndDry * .5);
            if (i % 2 == 1) {
                for (std::size_t s = 0; s < sections; ++s) {
                    channel.allpass[s].coefficientA += advance[s][0];
                    channel.allpass[s].coefficientB += advance[s][1];
                }
            }
        }
    }

    std::array<std::array<Coefficients, frequencies>, 22> coefficients_ {};
    std::array<std::uint32_t, 128> rateSteps_ {};
    std::array<Channel, 2> channels_ {};
    PhaserControls controls_ {};
    float targetCenter_ = 0.f;
    float targetFeedback_ = 0.f;
    float targetSpacing_ = 0.f;
    float center_ = 0.f;
    float feedback_ = 0.f;
    float spacing_ = 0.f;
    float depth_ = 0.f;
    float triangle_ = 0.f;
    std::uint32_t phase_ = 0;
    std::uint32_t phaseStep_ = 0;
    int row_ = 0;
    int rateIndex_ = 0;
    double rate_ = 44100.;
    double nextBeat_ = 0.;
    double rackSyncTick_ = 0.;
    bool prepared_ = false;
};

} // namespace relay
