#pragma once

#include "EchoFilterResonance.hpp"
#include "EchoStagesReference.hpp"

#include <optional>

namespace grainrelay {

class EchoGentleReference {
public:
    enum class Drive { tube, distortion, overdrive, limiter };
    enum class InputMode { normal, triggered, roll };

    struct Controls {
        int enabled{1};
        int wet{13};
        int delayTime{};
        int rightTimeOffset{};
        bool sync{};
        bool keepPitch{};
        bool pingPong{};
        int pingPongPan{};
        double tempo{120.};
        int feedback{34};
        int rightFeedbackOffset{-52};
        bool diffuse{true};
        int diffuseSpread{};
        int diffuseAmount{12};
        int drive{46};
        Drive driveType{Drive::limiter};
        bool filter{true};
        int frequency{54};
        int resonance{21};
        int ducking{60};
        int envelope{};
        int wobble{};
        int lfoRate{29};
        int lfoAmount{};
        float filterCv{};
        int filterCvTrim{127};
        float timeCv{};
        int timeCvTrim{127};
        InputMode inputMode{InputMode::normal};
        bool trigger{};
        float triggerCv{};
        int roll{};
        float rollCv{};
    };

    void prepare(float rate, bool inRack = false) {
        rate_ = rate;
        // The rebuilt rack starts The Echo's counter one slice after the default 44.1 kHz graph.
        outputPollOffset_ = inRack && rate != 44100.f ? 0 : 1;
        for (auto& delay : delay_)
            delay.prepare(rate);
        for (auto& diffuser : diffuser_)
            diffuser.prepare();
        modulation_.prepare(rate);
        for (auto* control : {&frequency_, &resonance_, &wet_, &driveGain_, &feedback_})
            control->prepare(rate);
        for (auto& pan : pingPongPan_)
            pan.prepare(rate);
        trigger_.prepare(rate);
        rollControl_.prepare(rate);
        rollMixCoefficient_ = EchoEnvelopeReference::coefficient(.0006f, 44100.f / rate);
        reset();
    }

    void reset() noexcept {
        power_ = requestedPower_ = -1;
        powerFrame_ = 0;
        quietBlocks_ = 0;
        asleepOff_ = false;
        outputGate_ = {};
        block_ = offSinceBlock_ = lastWetOutputBlock_ = 0;
        lastWetBlock_ = lastLimiterBlock_ = {};
        resetSignal();
    }

    std::optional<bool> process(EchoBlock& left, EchoBlock& right, const Controls& controls,
                                bool trackBypassOutput = false) noexcept {
        const auto block = block_++;
        const bool inputActive = hasSignal(left) || hasSignal(right);
        const bool wake = inputActive && controls.enabled != off;
        const bool transparentBypass = controls.enabled == bypass && !trackBypassOutput;
        if (outputGate_[0].asleep && outputGate_[1].asleep) {
            if (!wake) {
                if (!transparentBypass) left = right = {};
                return trackBypassOutput && controls.enabled == bypass ? std::optional{false} : std::nullopt;
            }
            // After the output stops pulling, its power selector snaps on the next render.
            power_ = requestedPower_ = controls.enabled;
            powerFrame_ = 0;
            asleepOff_ = false;
            outputGate_ = {};
        }
        if (wake)
            for (auto& gate : outputGate_) gate.asleep = false;
        if (power_ < 0) {
            if (controls.enabled == off || !inputActive) {
                if (!transparentBypass) left = right = {};
                return trackBypassOutput && controls.enabled == bypass ? std::optional{false} : std::nullopt;
            }
        }
        if (power_ == requestedPower_ && requestedPower_ != controls.enabled) {
            requestedPower_ = controls.enabled;
            powerFrame_ = 0;
            if (power_ < 0 || asleepOff_) {
                power_ = requestedPower_;
                asleepOff_ = false;
            }
        }
        const bool active = power_ == on || requestedPower_ == on;
        if (active) {
            quietBlocks_ = 0;
            asleepOff_ = false;
        } else if (power_ == off && running_) {
            if (quietBlocks_ > 0) {
                if (renderWet(left, right, controls, false, block))
                    quietBlocks_ = 0;
                else if (--quietBlocks_ == 0)
                    asleepOff_ = true;
            } else if (!asleepOff_ && block >= offSinceBlock_ && (block + 1) % 32 == 0) {
                // The idle poll stops pulling the delay after a full quiet window.
                quietBlocks_ = static_cast<int>((2.5f * rate_) / 64.f + 1.f);
            }
        }

        if (power_ == requestedPower_) {
            if (active) {
                const bool tailActive = renderWet(left, right, controls, true, block,
                                                  {!outputGate_[0].asleep, !outputGate_[1].asleep});
                const bool poll = (block + outputPollOffset_) % 32 == 0;
                updateOutputGate(left, outputGate_[0], inputActive || tailActive, poll);
                updateOutputGate(right, outputGate_[1], inputActive || tailActive, poll);
            } else if (trackBypassOutput && power_ == bypass) {
                // The bypass selector's output detector polls on one-based stamps.
                const bool poll = (block + 1) % 32 == 0;
                updateOutputGate(left, outputGate_[0], false, poll);
                updateOutputGate(right, outputGate_[1], false, poll);
                return !outputGate_[0].asleep || !outputGate_[1].asleep;
            }
            if (power_ == off)
                left = right = {};
            return std::nullopt;
        }

        const std::array dry{left, right};
        if (active)
            renderWet(left, right, controls, true, block);
        EchoBlock* channels[] = {&left, &right};
        for (std::size_t channel = 0; channel < dry.size(); ++channel) {
            auto& audio = *channels[channel];
            for (std::size_t n = 0; n < audio.size(); ++n) {
                const float weight = std::clamp(static_cast<float>(powerFrame_ + static_cast<int>(n) - powerHold)
                    / static_cast<float>(powerFade), 0.f, 1.f);
                const float before = power_ == off ? 0.f : power_ == bypass ? dry[channel][n] : audio[n];
                const float after = requestedPower_ == off ? 0.f :
                    requestedPower_ == bypass ? dry[channel][n] : audio[n];
                audio[n] = (1.f - weight) * before + weight * after;
            }
        }
        powerFrame_ += static_cast<int>(left.size());
        if (powerFrame_ >= powerHold + powerFade) {
            power_ = requestedPower_;
            if (power_ == off)
                offSinceBlock_ = block + 1;
        }
        return std::nullopt;
    }

private:
    static constexpr int off = 0;
    static constexpr int on = 1;
    static constexpr int bypass = 2;
    static constexpr int powerHold = 1536;
    static constexpr int powerFade = 512;
    static constexpr float feedbackWriteLimit = 4.f;

    struct OutputGate {
        int tailLeft = 0;
        bool asleep = false;
    };

    static bool hasSignal(const EchoBlock& signal) noexcept {
        return std::any_of(signal.begin(), signal.end(), [](float sample) { return std::abs(sample) > 2.e-6f; });
    }

    void updateOutputGate(EchoBlock& output, OutputGate& gate, bool keepAwake, bool poll) const noexcept {
        if (gate.asleep) {
            output = {};
            return;
        }
        if (gate.tailLeft > 0) {
            if (keepAwake || hasSignal(output))
                gate.tailLeft = 0;
            else
                gate.asleep = --gate.tailLeft == 0;
        } else if (poll && !hasSignal(output)) {
            gate.tailLeft = static_cast<int>((2.5f * rate_) / 64.f + 1.f);
        }
    }

    void resetSignal() noexcept {
        for (int channel = 0; channel < 2; ++channel) {
            delay_[channel].reset();
            filter_[channel].reset();
            diffuser_[channel].reset();
        }
        modulation_.reset();
        for (auto& driver : driver_)
            driver.reset();
        wet_.reset();
        ducker_.reset();
        resetSharedWetControls();
        running_ = false;
        lastPingPongBlock_ = 0;
        lastTriggerBlock_ = 0;
        lastRollBlock_ = lastNormalFeedbackBlock_ = 0;
        rollControl_.reset();
        rollMixState_ = 0.f;
        trigger_.reset();
        for (auto& pan : pingPongPan_)
            pan.reset();
    }

    void resetSharedWetControls() noexcept {
        for (auto* control : {&frequency_, &resonance_, &driveGain_, &feedback_})
            control->reset();
    }

    bool renderWet(EchoBlock& left, EchoBlock& right, const Controls& controls,
                   bool mixOutput, std::uint64_t block, std::array<bool, 2> outputLanes = {true, true}) noexcept {
        const bool wasRunning = running_;
        if (!running_) {
            running_ = hasSignal(left) || hasSignal(right);
            if (!running_)
                return false;
        }
        if (wasRunning && block - std::max(lastWetBlock_[0], lastWetBlock_[1]) > 1) {
            resetSharedWetControls();
            modulation_.resume();
        }

        const float frequency = frequency_.process(echoCutoffExponential((normalized(controls.frequency) * 3.47f)
                              + (normalized(controls.filterCvTrim) * 3.47f) * controls.filterCv) * .025f).front();
        const float resonance = resonance_.process(echoFilterResonance[std::clamp(controls.resonance, 0, 127)]).front();
        const float driveSquared = (std::pow(64.f, normalized(controls.drive)) * 24.f) / 64.f;
        const auto& driveGain = driveGain_.process(driveSquared);
        EchoBlock driveCompensation{};
        for (std::size_t n = 0; n < driveGain.size(); ++n)
            driveCompensation[n] = std::sqrt(1.f / driveGain[n]);
        const float diffusionTime = normalized(controls.diffuseSpread) * (.04f - .004f) + .004f;
        const float diffusionAmount = normalized(controls.diffuseAmount) * .5f;
        const float feedbackTarget = normalized(controls.feedback) * 1.3947f;
        const EchoBlock* feedbackGain = nullptr;
        const EchoBlock* rollFast = nullptr;
        EchoBlock rollWet{};
        if (controls.inputMode == InputMode::roll) {
            if (block - lastRollBlock_ != 1)
                rollControl_.reset();
            lastRollBlock_ = block;
            rollFast = &rollControl_.process(std::clamp(normalized(controls.roll) + controls.rollCv, 0.f, 1.f));
            // Feedback follows the fast control. The slower control trades new input for the held repeats.
            for (std::size_t n = 0; n < rollWet.size(); ++n) {
                rollMixState_ = rollMixState_ * (1.f - rollMixCoefficient_) + (*rollFast)[n] * rollMixCoefficient_;
                rollWet[n] = std::max(0.f, 2.f * rollMixState_ - 1.f);
            }
        } else {
            if (block - lastNormalFeedbackBlock_ != 1)
                feedback_.reset();
            lastNormalFeedbackBlock_ = block;
            feedbackGain = &feedback_.process(feedbackTarget);
        }
        const float rightFeedbackOffset = (static_cast<float>(controls.rightFeedbackOffset + 64) / 127.f)
                                        * (.492064f - -.5f) + -.5f;
        const float time = normalized(controls.delayTime) + normalized(controls.timeCvTrim) * controls.timeCv;
        const float offset = normalized(controls.rightTimeOffset);
        const std::array delayTimes {
            EchoDelayReference::seconds(time, 0.f, controls.sync, controls.tempo),
            EchoDelayReference::seconds(time, offset, controls.sync, controls.tempo)
        };
        const auto modulation = modulation_.process(left, right,
            {controls.envelope, controls.wobble, controls.lfoRate, controls.lfoAmount});
        const EchoBlock* sends[2] {};
        if (controls.pingPong) {
            const bool continuous = wasRunning && block - lastPingPongBlock_ == 1;
            const float pan = normalized(controls.pingPongPan + 64);
            sends[0] = &pingPongPan_[0].scale(left, pan, continuous);
            sends[1] = &pingPongPan_[1].scale(right, 1.f - pan, continuous);
            lastPingPongBlock_ = block;
        }
        const EchoBlock* triggerGain = nullptr;
        if (controls.inputMode == InputMode::triggered) {
            if (block - lastTriggerBlock_ != 1)
                trigger_.reset();
            lastTriggerBlock_ = block;
            triggerGain = &trigger_.process(static_cast<float>(controls.trigger) + controls.triggerCv);
        }
        const EchoBlock* wetGain = nullptr;
        EchoBlock duck{};
        if (mixOutput) {
            if (wasRunning && block - lastWetOutputBlock_ > 1) {
                wet_.reset();
                ducker_.reset();
            }
            lastWetOutputBlock_ = block;
            wetGain = &wet_.process(normalized(controls.wet) * (rollFast ? rollWet.front() : 1.f));
            // Keep the native detent curve's coefficient and operation order.
            constexpr float duckingScale = std::bit_cast<float>(0x3f98d752u);
            const float duckingAmount = duckingScale * echoCutoffExponential(normalized(controls.ducking) * 4.f)
                                      - duckingScale;
            for (std::size_t n = 0; n < duck.size(); ++n)
                duck[n] = 1.f / (std::fabs(left[n] + right[n]) * duckingAmount + 1.f);
            ducker_.process(duck, .0003f, .0008f, rate_);
        }

        EchoBlock* channels[] = {&left, &right};
        std::array<EchoBlock, 2> repeats {};
        int channelCount = 2;
        bool audibleTail = false;
        for (int channel = 0; channel < channelCount; ++channel) {
            if (!outputLanes[channel] && !controls.pingPong)
                continue;
            auto& delayed = repeats[channel];
            if (wasRunning && block - lastWetBlock_[channel] > 1) {
                delay_[channel].resume(delayTimes[channel]);
                diffuser_[channel].clearHistory();
                driver_[channel].reset();
            }
            if (!wasRunning && !controls.keepPitch)
                delay_[channel].resume(delayTimes[channel]);
            lastWetBlock_[channel] = block;
            delay_[channel].read(delayed, delayTimes[channel], controls.keepPitch, modulation[channel]);
            if (controls.filter)
                filter_[channel].process(delayed, frequency, resonance, rate_);
            if (controls.diffuse)
                diffuser_[channel].process(delayed, diffusionTime, diffusionAmount, rate_);
            if (controls.driveType == Drive::limiter) {
                if (block - lastLimiterBlock_[channel] > 1)
                    driver_[channel].reset();
                lastLimiterBlock_[channel] = block;
                EchoBlock outputGain{};
                for (std::size_t n = 0; n < delayed.size(); ++n) {
                    delayed[n] *= driveGain[n];
                    outputGain[n] = 1.f / std::max(1.f, std::fabs(delayed[n]));
                }
                driver_[channel].process(outputGain, .00004f, .008f, rate_);
                for (std::size_t n = 0; n < delayed.size(); ++n)
                    delayed[n] = (delayed[n] * outputGain[n]) * driveCompensation[n];
            } else {
                for (std::size_t n = 0; n < delayed.size(); ++n) {
                    const float driveInput = driveGain[n] * delayed[n];
                    if (controls.driveType == Drive::distortion) {
                        const float inverse = 1.f / (1.f + std::abs(driveInput));
                        delayed[n] = (driveInput * inverse) * driveCompensation[n];
                    } else {
                        const float clipped = std::clamp(driveInput, -1.f, 1.f);
                        const float cube = (clipped * clipped) * clipped;
                        const float curved = clipped + -.360000998f * cube;
                        const float shaped = controls.driveType == Drive::tube
                            ? curved * (1.f - std::max(curved, 0.f)) : curved;
                        delayed[n] = shaped * driveCompensation[n];
                    }
                }
            }
            // Off only follows the right wet channel if the left is quiet or cross-feedback needs it.
            if (hasSignal(delayed)) {
                audibleTail = true;
                if (!mixOutput && channel == 0 && !controls.pingPong)
                    channelCount = 1;
            }
        }
        for (int channel = 0; channel < channelCount; ++channel) {
            if (!outputLanes[channel] && !controls.pingPong)
                continue;
            const auto& delayed = repeats[controls.pingPong ? 1 - channel : channel];
            const float feedbackOffset = channel == 0 ? 0.f : rightFeedbackOffset;
            auto& audio = *channels[channel];
            EchoBlock write{};
            for (std::size_t n = 0; n < audio.size(); ++n) {
                const float wet = delayed[n];
                const float selectedFeedback = rollFast ? std::max(1.f, feedbackTarget) * std::min(1.f, 4.f * (*rollFast)[n])
                    : (*feedbackGain)[n];
                const float feedback = selectedFeedback * driveCompensation[n] + feedbackOffset;
                float dry = sends[channel] ? (*sends[channel])[n] : audio[n];
                if (triggerGain)
                    dry = (*triggerGain)[n] * dry;
                if (rollFast)
                    dry *= 1.f - rollWet[n];
                write[n] = std::clamp(wet * feedback + dry, -feedbackWriteLimit, feedbackWriteLimit);
            }
            delay_[channel].write(write);
            if (wetGain && outputLanes[channel]) {
                for (std::size_t n = 0; n < audio.size(); ++n)
                    audio[n] = (duck[n] * delayed[n]) * (*wetGain)[n] + (1.f - (*wetGain)[n]) * audio[n];
            }
        }
        return audibleTail;
    }

    static float normalized(int raw) noexcept { return static_cast<float>(raw) / 127.f; }

    std::array<EchoDelayReference, 2> delay_;
    std::array<EchoBandpassReference, 2> filter_;
    std::array<EchoDiffusionReference, 2> diffuser_;
    std::array<EchoEnvelopeReference, 2> driver_;
    EchoEnvelopeReference ducker_;
    EchoModulationReference modulation_;
    EchoControlReference frequency_, resonance_, wet_, driveGain_, feedback_, trigger_, rollControl_;
    std::array<EchoControlReference, 2> pingPongPan_;
    std::array<OutputGate, 2> outputGate_;
    std::array<std::uint64_t, 2> lastWetBlock_{};
    std::array<std::uint64_t, 2> lastLimiterBlock_{};
    std::uint64_t outputPollOffset_ = 1;
    std::uint64_t block_{}, offSinceBlock_{}, lastWetOutputBlock_{}, lastPingPongBlock_{};
    std::uint64_t lastTriggerBlock_{}, lastRollBlock_{}, lastNormalFeedbackBlock_{};
    float rollMixState_{}, rollMixCoefficient_{};
    float rate_{48000.f};
    int power_{-1}, requestedPower_{-1}, powerFrame_{};
    int quietBlocks_{};
    bool running_{}, asleepOff_{};
};

} // namespace grainrelay
