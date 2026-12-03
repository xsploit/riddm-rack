#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <vector>

namespace grainrelay {

class SynchronousDelayReference {
public:
    struct Controls {
        bool delayOn = true;
        float amount = 0.9370079040527344f;
        float feedback = 0.10940003395080566f;
        float pan = 0.5f;
        float dryWet = 1.0f;
        float masterLevel = 0.5936999320983887f;
        float tempo = 140.0f;
        int division = 6;
    };

    void prepare(int sampleRate) {
        const int validRate = std::clamp(sampleRate, 8000, 384000);
        rate_ = static_cast<float>(validRate);
        const auto capacity = std::bit_ceil(static_cast<unsigned>(2 * validRate));
        for (auto& lane : ring_)
            lane.resize(capacity);
        mask_ = capacity - 1;
        delayCoefficient_ = 17.f / rate_;
        maximumDelay_ = std::min(rate_ * 2.7f, static_cast<float>(mask_));
        amount_.coefficient = (35.f * twoPi) / rate_;
        mix_.coefficient = (40.f * twoPi) / rate_;
        reset();
    }

    void reset() {
        writeIndex_ = 0;
        validFrames_ = 0;
        delay_ = 0.f;
        currentDelay_ = 0.f;
        delayVelocity_ = 0.f;
        delayMoving_ = false;
        amount_.reset();
        mix_.reset();
        initialized_ = false;
    }

    void configure(const Controls& controls) {
        pending_ = controls;
    }

    void process(float& left, float& right) {
        if (ring_[0].empty())
            return;
        if ((writeIndex_ & 63u) == 0u)
            beginBlock();
        const float position = static_cast<float>(ring_[0].size() + writeIndex_);
        const float send = amount_.next();
        const float mix = mix_.next();
        if (delayOn_) {
            if (delayMoving_) {
                currentDelay_ += delayVelocity_ * delayCoefficient_;
                delayVelocity_ += ((delay_ - currentDelay_) + -1.2f * delayVelocity_) * delayCoefficient_;
            }
            const auto delayed = readTap(position - std::clamp(currentDelay_, 64.f, maximumDelay_));
            const float delayedLeft = delayed[0];
            const float delayedRight = delayed[1];
            // Unity feedback can accumulate coherent input indefinitely.
            constexpr float loopHeadroom = 4.f;
            ring_[0][writeIndex_] = std::clamp(left * (send * panLeft_) + delayedLeft * feedback_,
                                              -loopHeadroom, loopHeadroom);
            ring_[1][writeIndex_] = std::clamp(right * (send * panRight_) + delayedRight * feedback_,
                                              -loopHeadroom, loopHeadroom);
            left = blend(left, delayedLeft, mix) * masterGain_;
            right = blend(right, delayedRight, mix) * masterGain_;
        } else {
            ring_[0][writeIndex_] = 0.f;
            ring_[1][writeIndex_] = 0.f;
            left *= masterGain_;
            right *= masterGain_;
        }
        writeIndex_ = (writeIndex_ + 1) & mask_;
        if (validFrames_ <= mask_) ++validFrames_;
        if ((writeIndex_ & 63u) == 0u) {
            amount_.endBlock();
            mix_.endBlock();
        }
    }

private:
    static constexpr float twoPi = 6.2831854820251465f;
    static constexpr std::array<float, 16> quarterNotes = {
        1.f / 32.f, 1.f / 16.f, 1.f / 8.f, 1.f / 6.f,
        1.f / 4.f, 1.f / 3.f, 3.f / 8.f, 1.f / 2.f,
        2.f / 3.f, 3.f / 4.f, 1.f, 5.f / 4.f,
        4.f / 3.f, 3.f / 2.f, 7.f / 4.f, 2.f,
    };

    struct SmoothedValue {
        float coefficient = 0.f;
        float current = 0.f;
        float target = 0.f;
        float velocity = 0.f;
        float start = 0.f;
        int remaining = 0;

        void reset() {
            current = target = velocity = start = 0.f;
            remaining = 0;
        }

        void beginBlock(float value, bool first) {
            if (first) {
                current = target = value;
                velocity = 0.f;
                remaining = 0;
            } else if (remaining == 0 && value != target) {
                remaining = 128;
            }
            target = value;
            start = current;
        }

        float next() {
            if (remaining <= 0)
                return target;
            current += velocity * coefficient;
            velocity += ((target - current) + -2.f * velocity) * coefficient;
            return current;
        }

        void endBlock() {
            if (remaining <= 0)
                return;
            if (start != current) {
                remaining = 128;
            } else {
                remaining -= 64;
                if (remaining == 0) {
                    current = target;
                    velocity = 0.f;
                }
            }
        }
    };

    void beginBlock() {
        const auto division = std::clamp(pending_.division, 0, static_cast<int>(quarterNotes.size()) - 1);
        const float tempo = std::isfinite(pending_.tempo) ? std::max(1.f, pending_.tempo) : 120.f;
        delay_ = ((quarterNotes[division] * 60.f) / tempo) * rate_;
        delayMoving_ = initialized_ && std::abs(delay_ - currentDelay_) >= .1f;
        if (!delayMoving_) {
            currentDelay_ = delay_;
            delayVelocity_ = 0.f;
        }
        delayOn_ = pending_.delayOn;
        amount_.beginBlock(unit(pending_.amount), !initialized_);
        mix_.beginBlock(unit(pending_.dryWet), !initialized_);
        panRight_ = unit(pending_.pan);
        panLeft_ = 1.f - panRight_;
        const float level = unit(pending_.masterLevel) * 2.f;
        masterGain_ = level * level;
        feedback_ = std::min(unit(pending_.feedback) * 1.2f, 1.f);
        initialized_ = true;
    }

    static float unit(float value) {
        return std::isfinite(value) ? std::clamp(value, 0.f, 1.f) : 0.f;
    }

    std::array<float, 2> readTap(float position) const {
        const auto offset = static_cast<unsigned>(position);
        const float fraction = position - static_cast<float>(offset);
        const float weight = 1.f - fraction;
        const auto head = offset & mask_;
        const auto next = (offset + 1) & mask_;
        const auto sample = [&](unsigned channel, unsigned index) {
            return index < validFrames_ ? ring_[channel][index] : 0.f;
        };
        return {sample(0,head) * weight + sample(0,next) * fraction,
                sample(1,head) * weight + sample(1,next) * fraction};
    }

    static float blend(float dry, float wet, float mix) {
        return dry + wet * mix;
    }

    std::array<std::vector<float>, 2> ring_{};
    Controls pending_{};
    SmoothedValue amount_{};
    SmoothedValue mix_{};
    float rate_ = 48000.f;
    float delay_ = 0.f;
    float delayCoefficient_ = 0.f;
    float maximumDelay_ = 0.f;
    float currentDelay_ = 0.f;
    float delayVelocity_ = 0.f;
    float panLeft_ = 0.5f;
    float panRight_ = 0.5f;
    float masterGain_ = 1.f;
    float feedback_ = 0.f;
    unsigned mask_ = 0;
    unsigned writeIndex_ = 0;
    unsigned validFrames_ = 0;
    bool initialized_ = false;
    bool delayOn_ = true;
    bool delayMoving_ = false;
};

} // namespace grainrelay
