#pragma once

#include "RackVoiceGate.hpp"
#include "SynchronousHighpassReference.hpp"
#include "SynchronousWaveguideReference.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace grainrelay {

class SynchronousFilterVerbReference {
public:
    struct Controls {
        float dryWet = 1.f;
        float amount = 0.f;
        float decay = 0.f;
        std::array<std::uint8_t, 32> resonanceCurve{};
    };

    void prepare(int sampleRate) {
        rate_ = static_cast<float>(sampleRate);
        reverb_.prepare(sampleRate);
        gate_.prepare(sampleRate,0,2.f);
        reset();
    }

    void reset() {
        gate_.restart();
        for (auto& filter : lane_)
            filter.prepare(rate_);
        reverb_.reset();
        cutoff_ = cutoffBand_ = 0.f;
        wetMix_.reset();
        dryMix_.reset();
        amount_.reset();
        initialized_ = false;
    }

    void processRackBlock(RackVoiceGate::Block& left, RackVoiceGate::Block& right,
                          const Controls& controls, std::int64_t ticks, float idle) {
        gate_.process(left,right,[&] {
            configure(controls,ticks);
            for (int i = 0; i < RackVoiceGate::blockSize; ++i) process(left[i],right[i]);
        });
        // The rack skips the output store on the slice that finishes the countdown.
        if (!gate_.laneActive(0)) left.fill(idle);
        if (!gate_.laneActive(1)) right.fill(idle);
    }

    void configure(const Controls& controls, std::int64_t ticks) {
        const float turn = static_cast<float>((static_cast<double>(ticks % (8 * 15360)) / 15360.) * 4.);
        const float step = wrapped(turn, 32.f);
        cutoffTarget_ = wrapped(step * .125f, 1.f) * 1.3f;
        const auto point = controls.resonanceCurve[static_cast<unsigned>(step)];
        constexpr std::array widths{64.f, 32.f, 24.f, 16.f, 12.f, 8.f, 4.f, 2.f};
        const float x = wrapped(step * (widths[(point >> 4) & 7u] * .0625f), 1.f);
        float resonance = 0.f;
        if (point & 0x80u) {
            switch (point & 15u) {
                case 0: resonance = 1.f; break;
                case 2: resonance = 1.f - x; break;
                case 3: resonance = x; break;
                case 7: resonance = (1.f - x) / (x * 12.f + 1.f); break;
                default: break;
            }
        }

        updateCutoff();
        for (auto& filter : lane_)
            filter.configure(cutoff_ - .5f, resonance);

        const float mixCoefficient = (40.f * twoPi) / rate_;
        wetMix_.begin(controls.dryWet, mixCoefficient, !initialized_);
        // Both gains have their own rounded smoother state in the native rack.
        dryMix_.begin(1.f - controls.dryWet, mixCoefficient, !initialized_);
        amount_.begin(controls.amount * controls.amount, (35.f * twoPi) / rate_, !initialized_);
        reverb_.configure(controls.decay);
        blockFrame_ = 0;
        initialized_ = true;
    }

    void process(float& left, float& right) {
        if (blockFrame_)
            updateCutoff();
        const float wetLeft = lane_[0].process(left);
        const float wetRight = lane_[1].process(right);
        const float send = amount_.advance();
        float verbLeft = wetLeft * send;
        float verbRight = wetRight * send;
        reverb_.process(verbLeft, verbRight);
        const float wet = wetMix_.advance();
        const float dry = dryMix_.advance();
        left = left * dry + (wetLeft + verbLeft) * wet;
        right = right * dry + (wetRight + verbRight) * wet;
        if (++blockFrame_ == 64) {
            wetMix_.end();
            dryMix_.end();
            amount_.end();
        }
    }

private:
    static constexpr float twoPi = 6.2831854820251465f;

    struct Smooth {
        void reset() { *this = {}; }

        void begin(float next, float alpha, bool first) {
            if (first) {
                current = next;
                velocity = 0.f;
            } else if (remaining == 0 && next != target) {
                remaining = 128;
            }
            target = next;
            start = current;
            coefficient = alpha;
        }

        float advance() {
            if (!remaining)
                return target;
            current += velocity * coefficient;
            velocity += ((target - current) + -2.f * velocity) * coefficient;
            return current;
        }

        void end() {
            if (!remaining)
                return;
            if (start != current)
                remaining = 128;
            else if ((remaining -= 64) == 0) {
                current = target;
                velocity = 0.f;
            }
        }

        float current = 0.f;
        float target = 0.f;
        float velocity = 0.f;
        float start = 0.f;
        float coefficient = 0.f;
        int remaining = 0;
    };

    static float wrapped(float value, float period) {
        const float x = std::fmod(value, period);
        return x < 0.f ? x + period : x;
    }

    void updateCutoff() {
        cutoff_ += cutoffBand_ * .1f;
        const float high = (cutoffTarget_ - cutoff_) - cutoffBand_ * 1.4f;
        cutoffBand_ += high * .1f;
    }

    std::array<SynchronousHighpassReference, 2> lane_{};
    SynchronousWaveguideReference reverb_;
    RackVoiceGate gate_;
    Smooth wetMix_;
    Smooth dryMix_;
    Smooth amount_;
    float rate_ = 48000.f;
    float cutoffTarget_ = 0.f;
    float cutoff_ = 0.f;
    float cutoffBand_ = 0.f;
    int blockFrame_ = 0;
    bool initialized_ = false;
};

} // namespace grainrelay
