#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <span>

namespace rhythm {

class RackCompressor {
public:
    struct Controls {
        int mode = 0;
        double thresholdDb = -18.0;
        double ratio = 4.0;
        double attackMs = 10.0;
        double releaseMs = 100.0;
        double gainDb = 0.0;
        double lowHz = 120.0;
        double belowRatio = 0.0;
        double highHz = 2500.0;
        std::array<double, 3> bandGainDb{};
        double mix = 1.0;
    };

    void prepare(double sampleRate) {
        sampleRate_ = bounded(sampleRate, 1000.0, 768000.0, 48000.0);
        reset();
    }

    void reset() {
        single_ = {};
        dynamics_ = {};
        crossovers_ = {};
        previousLow_ = 0.0;
        previousHigh_ = 0.0;
        previousMode_ = -1;
    }

    void process(std::span<float> left, std::span<float> right, const Controls& controls) {
        const auto count = std::min(left.size(), right.size());
        if (count == 0) return;

        const auto multiband = controls.mode == 1;
        const auto mode = multiband ? 1 : 0;
        if (mode != previousMode_) {
            // Start a newly selected mode with its own detector and filter history.
            reset();
            previousMode_ = mode;
        }

        const auto settings = settingsFor(controls);
        if (!multiband) {
            for (std::size_t i = 0; i < count; ++i) {
                const auto l = finiteSample(left[i]);
                const auto r = finiteSample(right[i]);
                const auto wetGain = single_.process(l, r, settings, 0.0, 0.0) * settings.makeup;
                const auto gain = 1.0 + settings.mix * (wetGain - 1.0);
                left[i] = outputSample(l * gain);
                right[i] = outputSample(r * gain);
            }
            return;
        }

        const auto low = bounded(controls.lowHz, 10.0, sampleRate_ * 0.44, 120.0);
        const auto high = bounded(controls.highHz, low, sampleRate_ * 0.45,
                                  std::max(low, std::min(2500.0, sampleRate_ * 0.45)));
        if (low != previousLow_ || high != previousHigh_) {
            for (auto& channel : crossovers_) {
                channel.low.configure(low, sampleRate_);
                channel.high.configure(high, sampleRate_);
            }
            previousLow_ = low;
            previousHigh_ = high;
        }

        const auto below = bounded(controls.belowRatio, 0.0, 1.0, 0.0);
        // Approximate the separation of the upward and downward curves measured in each band.
        constexpr std::array<double, 3> upwardOffsetsDb{6.5, 9.5, 4.0};
        std::array<double, 3> makeup{};
        for (std::size_t band = 0; band < makeup.size(); ++band)
            makeup[band] = settings.makeup * fromDb(bounded(controls.bandGainDb[band], -24.0, 24.0, 0.0));

        for (std::size_t i = 0; i < count; ++i) {
            const auto l = crossovers_[0].split(finiteSample(left[i]));
            const auto r = crossovers_[1].split(finiteSample(right[i]));
            double outLeft = 0.0;
            double outRight = 0.0;
            for (std::size_t band = 0; band < makeup.size(); ++band) {
                const auto dynamicsGain = dynamics_[band].process(l[band], r[band], settings, below,
                                                                  upwardOffsetsDb[band]);
                // Blend each band with its own uncompressed signal to preserve crossover phase.
                const auto gain = 1.0 + settings.mix * (dynamicsGain * makeup[band] - 1.0);
                outLeft += l[band] * gain;
                outRight += r[band] * gain;
            }
            left[i] = outputSample(outLeft);
            right[i] = outputSample(outRight);
        }
    }

private:
    struct Settings {
        double threshold;
        double downSlope;
        double peakDecay;
        double attack;
        double release;
        double makeup;
        double mix;
    };

    struct Dynamics {
        double peak = 0.0;
        double attenuation = 0.0;
        double upwardGain = 0.0;

        double process(double left, double right, const Settings& settings, double below, double upwardOffsetDb) {
            if (settings.downSlope == 0.0 && below == 0.0) {
                *this = {};
                return 1.0;
            }

            peak = std::max({std::abs(left), std::abs(right), peak * settings.peakDecay});
            if (peak < 1.0e-12) peak = 0.0;
            const auto levelDb = 20.0 * std::log10(std::max(peak, 1.0e-12));
            const auto difference = levelDb - settings.threshold;
            const auto down = std::max(difference, 0.0) * settings.downSlope;
            const auto up = std::min(std::max(-difference - upwardOffsetDb, 0.0) * below, 36.0);

            attenuation = approach(attenuation, down, down > attenuation ? settings.attack : settings.release);
            upwardGain = approach(upwardGain, up, up < upwardGain ? settings.attack : settings.release);
            return fromDb(upwardGain - attenuation);
        }

        static double approach(double current, double target, double coefficient) {
            const auto next = current + coefficient * (target - current);
            return std::abs(next) < 1.0e-12 ? 0.0 : next;
        }
    };

    struct Biquad {
        double z1 = 0.0;
        double z2 = 0.0;

        double run(double input, double scale, double middle, double a1, double a2) {
            const auto result = input * scale + z1;
            z1 = input * middle - a1 * result + z2;
            z2 = input * scale - a2 * result;
            if (std::abs(z1) < 1.0e-24) z1 = 0.0;
            if (std::abs(z2) < 1.0e-24) z2 = 0.0;
            return result;
        }
    };

    struct Crossover {
        double a1 = 0.0;
        double a2 = 0.0;
        double lowScale = 0.0;
        double highScale = 0.0;
        std::array<Biquad, 2> low{};
        std::array<Biquad, 2> high{};

        void configure(double hz, double sampleRate) {
            const auto k = std::tan(std::numbers::pi * hz / sampleRate);
            const auto square = k * k;
            const auto slope = std::numbers::sqrt2 * k;
            const auto normalization = 1.0 / (1.0 + slope + square);
            a1 = 2.0 * (square - 1.0) * normalization;
            a2 = (1.0 - slope + square) * normalization;
            lowScale = square * normalization;
            highScale = normalization;
        }

        std::array<double, 2> split(double input) {
            auto lows = input;
            auto highs = input;
            for (auto& stage : low)
                lows = stage.run(lows, lowScale, 2.0 * lowScale, a1, a2);
            for (auto& stage : high)
                highs = stage.run(highs, highScale, -2.0 * highScale, a1, a2);
            return {lows, highs};
        }
    };

    struct ThreeBands {
        Crossover low;
        Crossover high;

        std::array<double, 3> split(double input) {
            const auto [lows, upper] = low.split(input);
            const auto [mids, highs] = high.split(upper);
            return {lows, mids, highs};
        }
    };

    static double bounded(double value, double minimum, double maximum, double fallback) {
        return std::isfinite(value) ? std::clamp(value, minimum, maximum) : fallback;
    }

    static double finiteSample(float sample) {
        return std::isfinite(sample) ? sample : 0.0;
    }

    static float outputSample(double sample) {
        constexpr auto maximum = static_cast<double>(std::numeric_limits<float>::max());
        return static_cast<float>(std::clamp(sample, -maximum, maximum));
    }

    static double fromDb(double db) { return std::pow(10.0, db / 20.0); }

    double smoothing(double milliseconds) const {
        return -std::expm1(-1000.0 / (sampleRate_ * milliseconds));
    }

    Settings settingsFor(const Controls& controls) const {
        return {
            bounded(controls.thresholdDb, -120.0, 24.0, -18.0),
            1.0 - 1.0 / bounded(controls.ratio, 1.0, 1000000.0, 4.0),
            1.0 - smoothing(5.0),
            smoothing(bounded(controls.attackMs, 0.01, 2000.0, 10.0)),
            smoothing(bounded(controls.releaseMs, 0.01, 5000.0, 100.0)),
            fromDb(bounded(controls.gainDb, -36.0, 36.0, 0.0)),
            bounded(controls.mix, 0.0, 1.0, 1.0)
        };
    }

    double sampleRate_ = 48000.0;
    double previousLow_ = 0.0;
    double previousHigh_ = 0.0;
    int previousMode_ = -1;
    Dynamics single_;
    std::array<Dynamics, 3> dynamics_{};
    std::array<ThreeBands, 2> crossovers_{};
};

} // namespace rhythm
