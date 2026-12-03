#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <span>
#include <vector>

namespace rhythm {

// Stereo single-sideband frequency shifter. The two all-pass cascades create
// quadrature signals; mixing the sidebands specifies direction and width.
class BodeFrequencyShifter {
public:
    struct Controls {
        bool monoInput = false, sync = false;
        double shift = 0., rangeHz = 1000., direction = 0., width = 1.;
        double delayMs = 100., delayBeats = .5, feedback = 0., balance = 0.;
        double blur = 0., mix = 1., levelDb = 0.;
    };

    void prepare(double sampleRate) {
        rate_ = bounded(sampleRate, 8000., 384000., 48000.);
        const auto length = static_cast<std::size_t>(std::ceil(rate_ * maxDelaySeconds)) + 2;
        for (auto& lane : delay_) lane.resize(length);
        // Interleaved real poles, uniformly spaced on the bilinear transform's
        // warped frequency axis. Each branch covers both ends of the audio band.
        for (std::size_t stage = 0; stage < sections; ++stage) {
            const double low = std::ldexp(1., static_cast<int>(2 * stage) - 20);
            coefficients_[0][stage] = (low - 1.) / (low + 1.);
            coefficients_[1][stage] = (2. * low - 1.) / (2. * low + 1.);
        }
        smooth_ = 1. - std::exp(-1. / (.005 * rate_));
        reset();
    }

    void reset() noexcept {
        histories_ = {};
        // Delay reads check validity, so reset is constant-time at every rate.
        write_ = valid_ = 0;
        phase_ = wow_ = flutter_ = 0.;
        initialized_ = false;
    }

    // MIDI note-on or an explicitly chosen retrigger restarts the modulation.
    void retrigger() noexcept { phase_ = wow_ = flutter_ = 0.; }

    void processBlock(std::span<float> left, std::span<float> right, const Controls& c, double bpm) noexcept {
        if (delay_[0].empty()) return;
        const double hz = bounded(c.shift, -1., 1.) * bounded(c.rangeHz, 0., .45 * rate_);
        const double direction = bounded(c.direction, -1., 1.);
        const double width = bounded(c.width, 0., 1.);
        const double spread = width * (1. - std::abs(direction));
        const std::array<double, 2> sideband {direction - spread, direction + spread};
        const double delayBeats = bounded(c.delayBeats, 0., 32.);
        const double seconds = c.sync ? delayBeats * 60. / bounded(bpm, 1., 999., 120.)
                                      : bounded(c.delayMs, 0., 1000. * maxDelaySeconds) * .001;
        const double delaySamples = std::clamp(seconds * rate_, 1., maxDelaySeconds * rate_);
        const double feedback = bounded(c.feedback, 0., 1.) * .97;
        const double balance = bounded(c.balance, -1., 1.);
        const double blur = bounded(c.blur, 0., 1.);
        const double wet = bounded(c.mix, 0., 1.);
        const double gain = std::pow(10., bounded(c.levelDb, -96., 24.) / 20.);
        if (!initialized_) {
            currentDelay_ = delaySamples;
            currentHz_ = hz;
            initialized_ = true;
        }
        for (std::size_t i = 0; i < std::min(left.size(), right.size()); ++i) {
            const std::array<double, 2> dry {finite(left[i]), finite(right[i])};
            const double mono = .5 * (dry[0] + dry[1]);
            currentDelay_ += smooth_ * (delaySamples - currentDelay_);
            currentHz_ += smooth_ * (hz - currentHz_);
            const double cosine = std::cos(phase_), sine = std::sin(phase_);
            for (std::size_t lane = 0; lane < 2; ++lane) {
                const double source = c.monoInput ? mono : dry[lane];
                const double input = std::clamp(source, -32., 32.) + feedback * readDelay(lane);
                const double inPhase = allPass(input, histories_[lane][1], coefficients_[1]);
                const double quadrature = allPass(input, histories_[lane][0], coefficients_[0]);
                const double common = inPhase * cosine, difference = quadrature * sine;
                const double shifted = common - sideband[lane] * difference;
                const double loop = common - balance * difference;
                delay_[lane][write_] = static_cast<float>(std::clamp(loop, -2., 2.));
                const double output = gain * std::lerp(dry[lane], shifted, wet);
                (lane == 0 ? left : right)[i] = static_cast<float>(std::clamp(output, -1.e30, 1.e30));
            }
            if (++write_ == delay_[0].size()) write_ = 0;
            valid_ = std::min(valid_ + 1, delay_[0].size());
            double instantaneousHz = currentHz_;
            if (blur > 0.) {
                const double variation = .018 * std::sin(wow_) + .008 * std::sin(flutter_);
                instantaneousHz += blur * (std::abs(currentHz_) + 20.) * variation;
            }
            advance(phase_, instantaneousHz);
            advance(wow_, .73);
            advance(flutter_, 4.17);
        }
    }

private:
    static constexpr std::size_t sections = 18;
    static constexpr double maxDelaySeconds = 4., turn = 2. * std::numbers::pi;
    using Stages = std::array<double, sections>;

    static double finite(double v) noexcept { return std::isfinite(v) ? v : 0.; }
    static double bounded(double v, double lo, double hi, double fallback = 0.) noexcept {
        return std::clamp(std::isfinite(v) ? v : fallback, lo, hi);
    }
    static double allPass(double input, Stages& memory, const Stages& a) noexcept {
        for (std::size_t i = 0; i < sections; ++i) {
            const double output = a[i] * input + memory[i];
            const double state = input - a[i] * output;
            memory[i] = std::abs(state) < 1.e-28 ? 0. : state;
            input = output;
        }
        return input;
    }
    double readDelay(std::size_t lane) const noexcept {
        const auto whole = static_cast<std::size_t>(currentDelay_);
        if (whole > valid_) return 0.;
        const auto size = delay_[lane].size();
        const auto index = write_ >= whole ? write_ - whole : size + write_ - whole;
        const double older = whole < valid_ ? delay_[lane][index == 0 ? size - 1 : index - 1] : 0.;
        return std::lerp(static_cast<double>(delay_[lane][index]), older, currentDelay_ - whole);
    }
    void advance(double& phase, double hz) const noexcept {
        phase += turn * hz / rate_;
        if (phase >= turn) phase -= turn;
        if (phase < 0.) phase += turn;
    }

    std::array<Stages, 2> coefficients_ {};
    std::array<std::array<Stages, 2>, 2> histories_ {};
    std::array<std::vector<float>, 2> delay_;
    std::size_t valid_ = 0, write_ = 0;
    double rate_ = 48000., smooth_ = 1., currentHz_ = 0., currentDelay_ = 1.;
    double phase_ = 0., wow_ = 0., flutter_ = 0.;
    bool initialized_ = false;
};

} // namespace rhythm
