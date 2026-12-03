#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>

namespace grainrelay {

// Audiomatic signal paths used by the Monsters racks. Filter histories are
// per-channel. Tape's two gain followers each see the maximum of both channels.
class AudiomaticReference {
public:
    enum class Mode { tape, hiFi };
    enum class Power { bypass, on, off };
    static constexpr int sliceSize = 64;
    using StereoSlice = std::array<std::array<float, sliceSize>, 2>;

    struct Controls {
        Mode mode = Mode::tape;
        float transform = .5f;
        float input = .5f;
        float output = .5f;
        float mix = 1.f;
    };

    void prepare(float rate) {
        sampleRate_ = rate;
        gainStep_ = (4.f * 2.f * std::numbers::pi_v<float>) / sampleRate_;
        reset();
    }

    void reset() {
        resetSignal();
        const auto coldPolls = static_cast<int>(sampleRate_ * .3 / startupPollFrames);
        holdSlices_ = coldPolls * (startupPollFrames / sliceSize) + startupMutedWetSlices;
        currentGain_ = 0.f;
        gainVelocity_ = 0.f;
        previousGainTarget_ = 0.f;
        unchangedGainSlices_ = 2;
        interrupted_ = false;
        activity_ = {};
        wetSlice_ = 0;
        renderedWet_ = false;
        powerInitialized_ = false;
        powerDelay_ = powerFadeFrame_ = 0;
    }

    std::optional<bool> resolveIdleOutput(StereoSlice& audio, float idle) const {
        if (currentPower_ != Power::on || nextPower_ != currentPower_) return std::nullopt;
        for (std::size_t channel = 0; channel < audio.size(); ++channel)
            if (!activity_[channel].awake) audio[channel].fill(idle);
        return activity_[0].awake || activity_[1].awake;
    }

    // True while the rack's output is logically active during the muted startup.
    bool render(StereoSlice& audio, const Controls& controls, Power power) {
        const auto slice = wetSlice_++;
        const bool holding = holdSlices_ > 0;
        const bool wetReady = holdSlices_ <= startupMutedWetSlices;
        if (holding) --holdSlices_;
        if (!powerInitialized_) {
            currentPower_ = nextPower_ = power;
            powerInitialized_ = true;
        }
        if (currentPower_ == nextPower_ && power != currentPower_) {
            nextPower_ = power;
            powerDelay_ = 24;
        }
        if (currentPower_ == nextPower_) {
            if (currentPower_ == Power::on) return renderWet(audio,controls,holding,wetReady,slice);
            if (!interrupted_) {
                resetSignal();
                activity_ = {};
                renderedWet_ = false;
            }
            interrupted_ = true;
            if (currentPower_ == Power::off) audio = {};
            return false;
        }

        StereoSlice wet{};
        bool wetActivity = false;
        if (currentPower_ == Power::on || nextPower_ == Power::on) {
            wet = audio;
            wetActivity = renderWet(wet,controls,holding,wetReady,slice);
        }
        if (powerDelay_ > 0) {
            --powerDelay_;
            if (currentPower_ == Power::on) audio = wet;
            if (currentPower_ == Power::off) audio = {};
            return currentPower_ == Power::on && wetActivity;
        }

        constexpr int fadeFrames = 8 * sliceSize;
        const auto sample = [&](Power source, std::size_t channel, int frame) {
            if (source == Power::on) return wet[channel][frame];
            if (source == Power::bypass) return audio[channel][frame];
            return 0.f;
        };
        for (int frame = 0; frame < sliceSize; ++frame, ++powerFadeFrame_) {
            const float fade = static_cast<float>(powerFadeFrame_) / fadeFrames;
            for (std::size_t channel = 0; channel < audio.size(); ++channel)
                audio[channel][frame] = (1.f - fade) * sample(currentPower_,channel,frame) +
                    fade * sample(nextPower_,channel,frame);
        }
        if (powerFadeFrame_ == fadeFrames) {
            currentPower_ = nextPower_;
            powerFadeFrame_ = 0;
        }
        return wetActivity;
    }

private:
    static constexpr int startupPollFrames = 512;
    static constexpr int startupMutedWetSlices = 4 * (startupPollFrames / sliceSize);

    struct LaneActivity {
        int quietSlices = 0;
        bool awake = false;
    };

    static bool audible(float sample) { return std::abs(sample) > 2.e-6f; }

    bool renderWet(StereoSlice& audio, const Controls& controls, bool holding, bool wetReady, std::uint64_t slice) {
        const bool inputActive = std::ranges::any_of(audio, [](const auto& lane) {
            return std::ranges::any_of(lane, audible);
        });
        if (inputActive)
            for (auto& lane : activity_) lane.awake = true;
        const bool render = activity_[0].awake || activity_[1].awake;
        if (!render) {
            audio = {};
            renderedWet_ = false;
            return false;
        }
        const bool waking = !renderedWet_;
        if (waking && controls.mode == Mode::tape) {
            for (auto& channel : channels_) {
                channel.bandwidth = {};
                channel.low = {};
                channel.high = {};
                channel.previousHigh = 0.f;
                channel.previousHighOutput = 0.f;
            }
            first_ = true;
        }
        renderedWet_ = true;
        const bool holdingOutput = renderWetSignal(audio, controls, holding, wetReady, waking);
        for (std::size_t channel = 0; channel < audio.size(); ++channel) {
            auto& lane = activity_[channel];
            if (!lane.awake) {
                audio[channel].fill(0.f);
            } else if (lane.quietSlices > 0) {
                if (inputActive || std::ranges::any_of(audio[channel], audible)) {
                    lane.quietSlices = 0;
                } else if (--lane.quietSlices == 0) {
                    lane.awake = false;
                }
            } else if ((slice & 31) == 0 && std::ranges::none_of(audio[channel], audible)) {
                lane.quietSlices = static_cast<int>(sampleRate_ / sliceSize) + 1;
            }
        }
        return holdingOutput;
    }

    bool renderWetSignal(StereoSlice& audio, const Controls& controls, bool holding, bool wetReady, bool waking) {
        const float target = holding ? 0.f : square(2.f * controls.output);
        if (waking) {
            currentGain_ = previousGainTarget_ = target;
            gainVelocity_ = 0.f;
            unchangedGainSlices_ = 2;
            interrupted_ = false;
        }
        // The wet filters begin processing during the final four polls of the output mute.
        if (!wetReady) {
            audio = {};
            return true;
        }
        set(controls);
        const float startGain = currentGain_;
        if (target != previousGainTarget_) unchangedGainSlices_ = 0;
        const bool ramp = unchangedGainSlices_ < 2;
        for (int frame = 0; frame < sliceSize; ++frame) {
            if (ramp) {
                currentGain_ += gainVelocity_ * gainStep_;
                gainVelocity_ += ((-2.f * gainVelocity_) + (target - currentGain_)) * gainStep_;
            }
            const auto [left, right] = process(audio[0][frame], audio[1][frame], currentGain_);
            audio[0][frame] = left;
            audio[1][frame] = right;
        }
        if (ramp) {
            unchangedGainSlices_ = currentGain_ == startGain ? unchangedGainSlices_ + 1 : 0;
            if (unchangedGainSlices_ >= 2) {
                currentGain_ = target;
                gainVelocity_ = 0.f;
                unchangedGainSlices_ = 2;
            }
        }
        previousGainTarget_ = target;
        return holding;
    }

    void resetSignal() {
        channels_ = {};
        lowEnvelope_ = 0.f;
        highEnvelope_ = 0.f;
        first_ = true;
        configured_ = false;
    }

    void set(const Controls& controls) {
        if (configured_ && controls.mode != mode_) resetSignal();
        mode_ = controls.mode;
        inputGain_ = square(2.f * controls.input);
        mix_ = controls.mix;
        if (configured_ && transform_ == controls.transform) return;
        transform_ = controls.transform;
        configured_ = true;
        const auto t = transform_;
        if (mode_ == Mode::hiFi) {
            firstGain_ = exponential(.713248134f, 2.77027655f, t);
            secondGain_ = exponential(.720729589f, 2.82847404f, t);
            firstPeak_ = peak(.005859375f, std::min(1.f, firstGain_));
            secondPeak_ = peak(3.f, std::min(1.f, secondGain_));
            hiFiGain_ = linear(1.00999606f, .580003977f, t);
            return;
        }
        firstGain_ = .402706325f;
        secondGain_ = exponential(2.82840323f, 1.48452961f, t);
        firstPeak_ = peak(exponential(.0118211685f, .0210503712f, t), 4.86115789f);
        secondPeak_ = peak(exponential(.005859375f, .0121010458f, t), 12.2439747f);
        // Tape's center Transform value controls bandwidth cutoff and saturation drive.
        // The saved value rounds differently from the endpoint fits.
        const bool centerTransform = t == .5f;
        const float bandwidthCutoff = centerTransform ? .712000668f : linear(.574001193f, .850000083f, t);
        tapeBandwidth_ = bandwidth(bandwidthCutoff,linear(.353999317f, .245505035f, t));
        tapeCrossover_ = bandwidth(linear(.195999995f, .191504493f, t), .31f);
        tapeHighpass_ = bandwidth(linear(.195999995f, .191504493f, t), .31f, true);
        saturation_ = centerTransform ? 2.30241442f : exponential(3.74843931f, 1.41421843f, t);
        saturationOutput_ = 1.f / saturation_ + .04f;
        tapeLowOutput_ = linear(.799996018f, 1.20000601f, t);
        tapeHighOutput_ = linear(.799996018f, 1.20000196f, t);
        lowAttack_ = followerCoefficient(.000232231338f);
        lowRelease_ = followerCoefficient(.0202292018f);
        highAttack_ = followerCoefficient(.000396425894f);
        highRelease_ = followerCoefficient(.04f);
    }

    std::array<float, 2> process(float left, float right, float gain) {
        const std::array<float, 2> dry{left, right};
        std::array<float, 2> wet{};
        std::array<float, 2> low{};
        std::array<float, 2> high{};
        for (int channel = 0; channel < 2; ++channel) {
            auto& state = channels_[channel];
            auto signal = dry[channel] * inputGain_;
            signal += state.firstPeak.bandpass(signal * (firstGain_ - 1.f), firstPeak_);
            signal += state.secondPeak.bandpass(signal * (secondGain_ - 1.f), secondPeak_);
            if (mode_ == Mode::hiFi) {
                wet[channel] = signal * hiFiGain_;
                continue;
            }
            signal = state.bandwidth.next(signal, tapeBandwidth_);
            const auto bass = state.low[0].next(signal, tapeCrossover_);
            const auto saturated = state.low[1].next(bass, tapeCrossover_) * saturation_;
            low[channel] = softClip(saturated) * saturationOutput_ * tapeLowOutput_;
            const auto treble = state.high[0].next(signal, tapeHighpass_);
            const auto trebleInput = treble - 2.f * state.high[0].olderSample + state.previousHigh;
            state.previousHigh = state.high[0].olderSample;
            const auto output = state.high[1].next(trebleInput, tapeHighpass_);
            high[channel] = (output - 2.f * state.high[1].olderSample + state.previousHighOutput)
                            * tapeHighOutput_;
            state.previousHighOutput = state.high[1].olderSample;
        }
        if (mode_ == Mode::tape) {
            const auto lowGain = follow(low, lowEnvelope_, lowAttack_, lowRelease_);
            const auto highGain = follow(high, highEnvelope_, highAttack_, highRelease_);
            for (int channel = 0; channel < 2; ++channel)
                wet[channel] = low[channel] * lowGain + high[channel] * highGain;
        }
        first_ = first_ && left == 0.f && right == 0.f;
        for (int channel = 0; channel < 2; ++channel)
            wet[channel] = (dry[channel] * (1.f - mix_) + wet[channel] * mix_) * gain;
        return wet;
    }

    struct Coefficients {
        float feed = 0.f;
        float previous = 0.f;
        float older = 0.f;
    };
    struct History {
        float previous = 0.f;
        float olderSample = 0.f;

        float next(float input, const Coefficients& coefficient) {
            const auto value = (previous * coefficient.previous - olderSample * coefficient.older)
                             + input * coefficient.feed;
            olderSample = previous;
            previous = value;
            return value;
        }

        float bandpass(float input, const Coefficients& coefficient) {
            const auto oldest = olderSample;
            return next(input, coefficient) - oldest;
        }
    };
    struct Channel {
        History firstPeak;
        History secondPeak;
        History bandwidth;
        std::array<History, 2> low;
        std::array<History, 2> high;
        float previousHigh = 0.f;
        float previousHighOutput = 0.f;
    };

    static float linear(float a, float b, float t) { return a + (b - a) * t; }
    static float exponential(float a, float b, float t) { return a * std::pow(b / a, t); }
    static float square(float n) { return n * n; }

    Coefficients peak(float frequency, float damping) const {
        const auto phase = std::min(2.7f, frequency * (44100.f / sampleRate_));
        const auto a2 = (damping - phase) / (damping + phase);
        return {(1.f - a2) * .5f, (a2 + 1.f) * std::cos(phase), a2};
    }

    Coefficients bandwidth(float frequency, float q, bool highpass = false) const {
        const auto phase = static_cast<float>(1653.75 * std::pow(2.f, frequency * 7.f) / sampleRate_);
        const auto damping = 100.f * square(square(q)) + .5f;
        const auto a2 = (damping - phase) / (damping + phase);
        const auto cosine = std::cos(phase);
        const auto a1 = (a2 + 1.f) * cosine;
        const auto feed = highpass ? .5f * cosine + .5f : (1.f - a1) + a2;
        return {feed, a1, a2};
    }

    float followerCoefficient(float speed) const {
        const auto rate = std::max(0.f, 1.f + speed * (44100.f / sampleRate_) * -.27f);
        return 1.f - rate * rate * rate;
    }

    static float softClip(float input) {
        const auto magnitude = std::abs(input);
        const auto limited = magnitude > 1.f ? .5f : magnitude - .5f * magnitude * magnitude;
        return std::copysign(limited, input);
    }

    float follow(const std::array<float, 2>& signal, float& state, float attack, float release) {
        constexpr float amount = .114434808f;
        const auto peak = std::max(std::abs(signal[0]), std::abs(signal[1]));
        const auto target = 1.f / (square(1.f - amount) + peak * amount);
        if (first_) state = target;
        const auto difference = target - state;
        state += difference * (difference > 0.f ? attack : release);
        return state;
    }

    std::array<Channel, 2> channels_{};
    std::array<LaneActivity, 2> activity_{};
    std::uint64_t wetSlice_ = 0;
    bool renderedWet_ = false;
    float sampleRate_ = 48000.f;
    float transform_ = 0.f;
    float inputGain_ = 1.f, mix_ = 1.f;
    float firstGain_ = 1.f, secondGain_ = 1.f, hiFiGain_ = 1.f;
    Coefficients firstPeak_{}, secondPeak_{}, tapeBandwidth_{}, tapeCrossover_{}, tapeHighpass_{};
    float saturation_ = 1.f, saturationOutput_ = 1.f, tapeLowOutput_ = 1.f, tapeHighOutput_ = 1.f;
    float lowEnvelope_ = 0.f, highEnvelope_ = 0.f;
    float lowAttack_ = 0.f, lowRelease_ = 0.f, highAttack_ = 0.f, highRelease_ = 0.f;
    float gainStep_ = 0.f, currentGain_ = 0.f, gainVelocity_ = 0.f, previousGainTarget_ = 0.f;
    int holdSlices_ = 0, unchangedGainSlices_ = 2;
    int powerDelay_ = 0, powerFadeFrame_ = 0;
    Mode mode_ = Mode::tape;
    Power currentPower_ = Power::on, nextPower_ = Power::on;
    bool powerInitialized_ = false;
    bool configured_ = false;
    bool first_ = true;
    bool interrupted_ = false;
};

} // namespace grainrelay
