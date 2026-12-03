#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>

namespace relay {

class ThreeBandDynamics {
public:
    struct BandControls {
        float threshold = .5f;
        float gain = .5f;
        bool up = true;
        bool down = true;
    };
    struct Controls {
        bool enabled;
        float depth, threshold, upward, time, gain, mix;
        float input = .5f;
        float downward = 1.f;
        std::array<BandControls,3> bands {};
        int crossover = 0;
    };
    struct BandMeter { float level = 0.f; float gain = 1.f; };
    using Meters = std::array<BandMeter,3>;

    static float timeMs(float value) { return .1f + 1000.f * value * value; }
    static float xferTimePercent(float value) {
        return value <= .5f ? 200.f*value : 100.f+1800.f*(value-.5f);
    }
    static float outputGain(float value) { return 4.f * value * value; }
    static float inputGain(float value) { return value <= .5f ? 2.f * value : 1.f + 16.f * (value-.5f); }
    static float gainByBand(float value) { return 2.f * value; }
    static constexpr std::array xferBandGain {4.9748843f,2.9297575f,4.9748847f};
    static float thresholdOffset(float value, bool xfer = false) { return (xfer ? 48.f : 72.f) * (value - .5f); }
    static std::array<float,3> thresholds(float global, bool xfer = false) {
        const float scale = global * global;
        if (xfer) {
            const float offset = scale - .25f;
            return {-37.66f-135.2f*offset,-33.86f-120.8f*offset,-39.15f-142.f*offset};
        }
        return {-135.2f * scale,-120.8f * scale,-142.f * scale};
    }

    Meters meters() const {
        Meters values;
        for (std::size_t b = 0; b < values.size(); ++b)
            values[b] = {bands_[b].level,bands_[b].gain};
        return values;
    }

    void prepare(double sampleRate) {
        sampleRate_ = sampleRate;
        const std::array frequencies {
            std::array{std::min(130.,.15 * sampleRate),std::min(2550.,.4 * sampleRate)},
            std::array{88.3,2500.},
            std::array{.002003073568 * sampleRate,.0567121600 * sampleRate}
        };
        for (std::size_t i = 0; i < filters_.size(); ++i) {
            filters_[i].low.configure(frequencies[i][0],sampleRate);
            filters_[i].high.configure(frequencies[i][1],sampleRate);
        }
        gainRetention_ = retention(.5);
        reset();
    }

    void reset() {
        channels_ = {};
        bands_ = {};
        active_ = false;
        applying_ = false;
        tick_ = 0;
    }

    void processBlock(std::span<float> left, std::span<float> right, const Controls& controls) {
        if (!controls.enabled) {
            if (active_) reset();
            return;
        }
        const auto crossover = std::clamp(controls.crossover,0,2);
        if (crossover != crossover_) {
            reset();
            crossover_ = crossover;
        }
        active_ = true;
        const bool xferCrossover = crossover_ != 0;
        const float gain = xferCrossover ? inputGain(controls.gain) : outputGain(controls.gain);
        const float input = inputGain(controls.input);
        const bool apply = controls.mix > 0.f && (crossover_ != 0 || controls.depth > 0.f || gain != 1.f || input != 1.f ||
            std::ranges::any_of(controls.bands,[](const auto& band) { return band.gain != .5f; }));
        if (apply && !applying_) {
            channels_ = {};
            bands_ = {};
            tick_ = 0;
        }
        applying_ = apply;
        const double releaseMs = std::max(10., 1.07 * timeMs(controls.time));
        const float release = retention(releaseMs);
        const float energyAttack = retention(10.);
        constexpr std::array xferReleaseMs {32.36f,32.36f,15.156f};
        const float xferTime = .01f*xferTimePercent(controls.time);
        auto threshold = thresholds(controls.threshold,xferCrossover);
        constexpr std::array upwardGap {7.f,11.6f,5.3f};
        constexpr std::array xferDownRatio {.999f,.99f,.99f};
        const float depth = controls.depth;
        const float wet = controls.mix * gain * (xferCrossover ? depth*(.65789474f+.34210526f*depth) : 1.f);
        const float dry = 1.f - controls.mix;
        const float crossoverDry = xferCrossover ? controls.mix*gain*input*(1.f-depth)*(1.f+.52f*depth) : 0.f;
        const float compressionDepth = xferCrossover ? 1.f : depth;
        std::array<float,3> bandGain, upSlope, downSlope, energyRelease;
        for (std::size_t b = 0; b < bands_.size(); ++b) {
            const auto& settings = controls.bands[b];
            threshold[b] += thresholdOffset(settings.threshold,xferCrossover);
            bandGain[b] = gainByBand(settings.gain) * input * (xferCrossover ? xferBandGain[b] : 1.f);
            upSlope[b] = settings.up ? (xferCrossover ? 1.5f : 1.f)*controls.upward : 0.f;
            downSlope[b] = settings.down ? (xferCrossover ? xferDownRatio[b]*std::min(1.f,2.f*controls.downward) :
                .75f*controls.downward) : 0.f;
            energyRelease[b] = retention(std::max(10.f,xferTime*xferReleaseMs[b]));
        }
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto lower = split(channels_[0],left[i]);
            const auto upper = split(channels_[1],right[i]);
            float outLeft = 0.f, outRight = 0.f;
            for (std::size_t b = 0; b < bands_.size(); ++b) {
                auto& band = bands_[b];
                bool rising = false;
                if (xferCrossover) {
                    const float leftInput = input*lower[b], rightInput = input*upper[b];
                    const float energy = leftInput*leftInput+rightInput*rightInput;
                    const float keep = energy > band.energy ? energyAttack : energyRelease[b];
                    band.energy = std::max(1.e-30f,energy+(band.energy-energy)*keep);
                    band.level = std::sqrt(band.energy);
                } else {
                    const float peak = input*std::max(std::abs(lower[b]),std::abs(upper[b]));
                    rising = peak > band.level;
                    band.level = std::max({peak,band.level*release,1.e-20f});
                }
                if (tick_ == 0 || rising) {
                    const float level = 20.f * std::log10(band.level);
                    const float reduction = downSlope[b] * std::max(0.f,level - threshold[b]);
                    const float boost = upSlope[b] * std::max(0.f,threshold[b] - upwardGap[b] - level);
                    const float db = std::clamp(compressionDepth * (boost - reduction),-40.f,36.f);
                    band.target = std::pow(10.f,.05f * db);
                }
                band.gain = band.target + gainRetention_ * std::min(0.f,band.gain - band.target);
                // The dry branch shares the crossover phase response with the wet branch.
                const float weight = (dry + crossoverDry) + wet * band.gain * bandGain[b];
                outLeft += lower[b] * weight;
                outRight += upper[b] * weight;
            }
            if (apply) {
                left[i] = outLeft;
                right[i] = outRight;
            }
            tick_ = (tick_ + 1) % 8;
        }
    }

private:
    struct Coefficients {
        double b0, b1, b2, a1, a2;
    };
    struct Biquad {
        double z1 = 0., z2 = 0.;
        double process(double input, const Coefficients& c) {
            const double out = c.b0 * input + z1;
            z1 = c.b1 * input - c.a1 * out + z2;
            z2 = c.b2 * input - c.a2 * out;
            return out;
        }
    };
    struct Crossover {
        Coefficients low {}, high {}, allpass {};
        void configure(double hz, double rate) {
            const double k = std::tan(std::numbers::pi * hz / rate);
            const double k2 = k * k;
            const double norm = 1. / (1. + std::numbers::sqrt2 * k + k2);
            const double a1 = 2. * (k2 - 1.) * norm;
            const double a2 = (1. - std::numbers::sqrt2 * k + k2) * norm;
            low = {k2 * norm,2. * k2 * norm,k2 * norm,a1,a2};
            high = {norm,-2. * norm,norm,a1,a2};
            allpass = {a2,a1,1.,a1,a2};
        }
    };
    struct Split {
        std::array<Biquad,2> low, high;
        std::array<double,2> process(double lowInput, double highInput, const Crossover& type) {
            return {low[1].process(low[0].process(lowInput,type.low),type.low),
                    high[1].process(high[0].process(highInput,type.high),type.high)};
        }
    };
    struct Channel {
        Split bottom, top;
        Biquad align;
    };
    struct Band {
        float level = 0.f;
        float energy = 0.f;
        float gain = 1.f;
        float target = 1.f;
    };

    std::array<float,3> split(Channel& channel, float input) const {
        const auto& filter = filters_[crossover_];
        auto [low,rest] = channel.bottom.process(input,input,filter.low);
        auto [mid,high] = channel.top.process(rest,crossover_ == 0 ? rest : input,filter.high);
        if (crossover_ == 0) low = channel.align.process(low,filter.high.allpass);
        else high = channel.align.process(high,filter.low.allpass);
        return {static_cast<float>(low),static_cast<float>(mid),static_cast<float>(high)};
    }

    float retention(double milliseconds) const {
        return static_cast<float>(std::exp(-1000. / (sampleRate_ * milliseconds)));
    }

    struct FilterPair { Crossover low, high; };
    std::array<FilterPair,3> filters_ {};
    std::array<Channel,2> channels_ {};
    std::array<Band,3> bands_ {};
    double sampleRate_ = 44100.;
    float gainRetention_ = 0.f;
    int tick_ = 0;
    int crossover_ = 0;
    bool active_ = false;
    bool applying_ = false;
};

} // namespace relay
