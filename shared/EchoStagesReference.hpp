#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

namespace grainrelay {

using EchoBlock = std::array<float, 64>;

class EchoControlReference {
public:
    void prepare(float rate) noexcept {
        const float angle = (44100.f / rate) * .005f;
        olderWeight_ = (1.f - angle) / (1.f + angle);
        previousWeight_ = (1.f + olderWeight_) * std::cos(angle);
        targetWeight_ = (1.f - previousWeight_) + olderWeight_;
        reset();
    }

    void reset() noexcept {
        initialized_ = false;
        active_ = false;
        scaleTarget_ = 0.f;
    }

    const EchoBlock& process(float target) noexcept {
        if (!initialized_) {
            initialized_ = true;
            settle(target);
        }
        if (!active_ && target == output_.front())
            return output_;
        active_ = true;
        const float input = targetWeight_ * target;
        for (float& value : output_)
            value = advance(input);
        if (std::abs(target - previous_) < 1e-5f)
            settle(target);
        return output_;
    }

    const EchoBlock& scale(const EchoBlock& source, float target, bool continuous) noexcept {
        // The audio multiplier keeps the old target across gaps. It settles the
        // recurrence after the current block without replacing that block's audio.
        if (!continuous) {
            older_ = previous_ = target;
            active_ = false;
        }
        active_ = active_ || target != scaleTarget_;
        scaleTarget_ = target;
        if (active_) {
            const float input = targetWeight_ * target;
            for (std::size_t n = 0; n < source.size(); ++n)
                output_[n] = advance(input) * source[n];
            if (std::abs(target - previous_) < 1e-5f) {
                older_ = previous_ = target;
                active_ = false;
            }
        } else {
            for (std::size_t n = 0; n < source.size(); ++n)
                output_[n] = target * source[n];
        }
        return output_;
    }

private:
    float advance(float input) noexcept {
        const float next = (previousWeight_ * previous_ - olderWeight_ * older_) + input;
        older_ = previous_;
        return previous_ = next;
    }

    void settle(float value) noexcept {
        older_ = previous_ = value;
        output_.fill(value);
        active_ = false;
    }

    EchoBlock output_{};
    float previous_{};
    float older_{};
    float scaleTarget_{};
    float previousWeight_{};
    float olderWeight_{};
    float targetWeight_{};
    bool active_{};
    bool initialized_{};
};

class EchoRackTempo {
public:
    void advance(double bpm) noexcept {
        const double target = std::round(std::clamp(std::isfinite(bpm) ? bpm : 120.,1.,999.999) * 1000.);
        constexpr double retention = .9;
        primary_ = target * (1. - retention) + primary_ * retention;
        if (std::abs(static_cast<int>(primary_) - static_cast<int>(filtered_)) > 1000)
            weight_ = 1.;
        else if (weight_ > .001)
            weight_ *= .986;
        filtered_ = (1. - weight_) * filtered_ + weight_ * primary_;
    }

    double bpm() const noexcept {
        // The rack publishes whole milli-BPM. The delay then applies its own conversion.
        return static_cast<int>(filtered_) * .001;
    }

private:
    double primary_ = 120000.;
    double filtered_ = 120000.;
    double weight_ = .4f;
};

class EchoDelayReference {
public:
    static float seconds(float time, float offset, bool sync, double tempo) noexcept {
        if (!sync)
            return time + offset;

        constexpr std::array divisions {
            1.f/32, 1.f/16, 1.f/8, 1.f/6, 1.f/4, 1.f/3, 3.f/8, 1.f/2,
            2.f/3, 3.f/4, 1.f, 1.25f, 4.f/3, 1.5f, 1.75f, 2.f
        };
        const auto division = [](float value) {
            return static_cast<std::size_t>(std::clamp(value * 15.9f, 0.f, 15.f));
        };
        const auto offsetDivision = division(offset);
        const float beats = divisions[division(time)] + (offsetDivision == 0 ? 0.f : divisions[offsetDivision]);
        const float millibpm = static_cast<float>(std::floor(tempo * 1000.));
        return beats * 60000.f / millibpm;
    }

    void prepare(float rate) {
        rate_ = rate;
        ring_.assign(std::bit_ceil(static_cast<unsigned>(rate + rate)), 0.f);
        mask_ = static_cast<unsigned>(ring_.size() - 1);
        reset();
    }

    void reset() noexcept {
        position_ = 0;
        valid_ = 0;
        current_ = velocity_ = previousTarget_ = fadeTarget_ = fade_ = 0.f;
    }

    void resume(float seconds) noexcept {
        position_ = 0;
        valid_ = 0;
        current_ = seconds * rate_;
        velocity_ = fade_ = 0.f;
    }

    void read(EchoBlock& output, float seconds, bool keepPitch = false,
              const EchoBlock& modulationSeconds = {}) noexcept {
        if (ring_.empty()) {
            output = {};
            return;
        }
        const float target = seconds * rate_;
        const bool glide = !keepPitch && fade_ == 0.f;
        const bool slew = glide && std::abs(target - current_) >= .1f;
        if (glide) {
            if (!slew) {
                current_ = target;
                velocity_ = 0.f;
            }
            previousTarget_ = fadeTarget_ = target;
        } else if (fade_ == 0.f) {
            current_ = fadeTarget_ = target;
            velocity_ = 0.f;
            if (target != previousTarget_)
                fade_ = 1.f;
        }
        // At some host rates the native 2.7 s limit exceeds its delay buffer.
        const float maximum = std::min(rate_ * 2.7f, static_cast<float>(ring_.size()));
        const float glideRate = 17.f / rate_;
        float index = static_cast<float>(position_ + mask_ + 1);
        for (unsigned i = 0; i < output.size(); ++i) {
            if (slew) {
                current_ += velocity_ * glideRate;
                velocity_ += ((target - current_) - 1.2f * velocity_) * glideRate;
            }
            const float modulation = modulationSeconds[i] * rate_;
            output[i] = readTap(index, modulation + (glide ? current_ : fadeTarget_), maximum);
            if (fade_ > 0.f) {
                const float previous = readTap(index, modulation + previousTarget_, maximum);
                output[i] = (1.f - fade_) * output[i] + fade_ * previous;
                fade_ -= 1.f / 1024.f;
            }
            index += 1.f;
        }
        if (fade_ == 0.f)
            previousTarget_ = fadeTarget_;
    }

    void write(const EchoBlock& input) noexcept {
        if (ring_.empty())
            return;
        for (const float sample : input) {
            ring_[position_] = sample;
            position_ = (position_ + 1) & mask_;
        }
        valid_ = std::min(valid_ + static_cast<unsigned>(input.size()), mask_ + 1);
    }

private:
    float readTap(float index, float delay, float maximum) const noexcept {
        const float address = index - std::clamp(delay, 64.f, maximum);
        const auto previous = static_cast<unsigned>(address);
        const float fraction = address - static_cast<float>(previous);
        return (1.f - fraction) * sampleAt(previous) + fraction * sampleAt(previous + 1);
    }

    float sampleAt(unsigned address) const noexcept {
        const unsigned age = ((position_ - address - 1) & mask_) + 1;
        return age <= valid_ ? ring_[address & mask_] : 0.f;
    }

    std::vector<float> ring_;
    float rate_{48000.f};
    unsigned mask_{};
    unsigned position_{};
    unsigned valid_{};
    float current_{}, velocity_{}, previousTarget_{}, fadeTarget_{}, fade_{};
};

inline float echoCutoffExponential(float x) noexcept {
    // Match the rounded float operation order measured at the Echo cutoff node.
    const float magnitude = std::abs(x);
    if (magnitude > 32.f)
        return std::exp(x);
    if (magnitude < 0x1p-28f)
        return 1.f + x;
    int scale = 0;
    if (magnitude >= std::bit_cast<float>(0x3eb17219u)) {
        scale = magnitude <= std::bit_cast<float>(0x3f851591u) ? (x < 0.f ? -1 : 1)
            : static_cast<int>(1.442695022f * x + std::copysign(.5f, x));
    }
    const float whole = x - .6931381226f * scale;
    const float fraction = .000009058000614f * scale;
    const float reduced = whole - fraction;
    const float squared = reduced * reduced;
    const float correction = ((((4.138136944e-8f * squared - 1.6533902e-6f) * squared
        + 6.613755977e-5f) * squared - .002777777845f) * squared + .1666666716f) * squared;
    const float numerator = reduced * (reduced - correction);
    if (!scale)
        return 1.f - (numerator / (reduced - correction - 2.f) - reduced);
    const float result = 1.f - ((fraction - numerator / (2.f - (reduced - correction))) - whole);
    return result * std::bit_cast<float>(static_cast<std::uint32_t>(scale + 127) << 23);
}

class EchoBandpassReference {
public:
    void reset() noexcept {
        previous_ = 0.f;
        older_ = 0.f;
    }

    void process(EchoBlock& output, float frequencyAt44100, float resonance, float rate) noexcept {
        const float frequency = std::min(2.7f, frequencyAt44100 * (44100.f / rate));
        const float beta = (resonance - frequency) / (resonance + frequency);
        const float gamma = (beta + 1.f) * std::cos(frequency);
        const float alpha = (1.f - beta) * .5f;
        for (float& sample : output) {
            const float older = older_;
            older_ = previous_;
            previous_ = (previous_ * gamma - older * beta) + sample * alpha;
            sample = previous_ - older;
        }
    }

private:
    float previous_{};
    float older_{};
};

class EchoDiffusionReference {
public:
    void prepare() {
        ring_.resize(16384);
        reset();
    }

    void reset() noexcept {
        position_ = 0;
        clearHistory();
    }

    void clearHistory() noexcept { valid_ = 0; }

    void process(EchoBlock& output, float seconds, float amount, float rate) noexcept {
        if (ring_.empty())
            return;
        constexpr unsigned mask = 16383;
        const unsigned delay = static_cast<unsigned>((rate * .3714965879917145f) * seconds);
        for (float& sample : output) {
            const float tap = delay <= valid_ ? ring_[(position_ - delay) & mask] : 0.f;
            const float memory = sample - tap * amount;
            ring_[position_] = memory;
            sample = memory * amount + tap;
            position_ = (position_ + 1) & mask;
            valid_ = std::min(valid_ + 1, mask + 1);
        }
    }

private:
    std::vector<float> ring_;
    unsigned position_{};
    unsigned valid_{};
};

class EchoEnvelopeReference {
public:
    void reset() noexcept { initialized_ = false; }

    void process(EchoBlock& output, float attack, float release, float rate) noexcept {
        const float speed = 44100.f / rate;
        const float rise = coefficient(attack, speed);
        const float fall = coefficient(release, speed);
        if (!initialized_) {
            initialized_ = true;
            value_ = output.front();
        }
        for (float& sample : output) {
            const float difference = sample - value_;
            value_ += difference * (difference > 0.f ? rise : fall);
            sample = value_;
        }
    }

    static float coefficient(float speed, float ratio) noexcept {
        const float p = (speed * ratio) * -.27f + 1.f;
        return p < 0.f ? 1.f : 1.f - (p * p) * p;
    }

private:
    float value_{};
    bool initialized_{};
};

class EchoModulationReference {
public:
    struct Controls {
        int envelope, wobble, lfoRate, lfoAmount;
    };

    void prepare(float rate) noexcept {
        rate_ = rate;
        const float ratio = 44100.f / rate;
        wobbleStep_ = .0002f * ratio;
        envelopeCoefficient_ = EchoEnvelopeReference::coefficient(.004f, ratio);
        envelopeGain_.prepare(rate);
        lfoGain_.prepare(rate);
        reset();
    }

    void reset() noexcept {
        resume();
        lfoPhase_ = wobblePhase_ = held_ = envelopeSmooth_ = 0.f;
        seed_ = 0x534u;
    }

    void resume() noexcept {
        envelopeGain_.reset();
        lfoGain_.reset();
        follower_.reset();
        wobbleCurrent_ = wobbleVelocity_ = 0.f;
    }

    std::array<EchoBlock, 2> process(const EchoBlock& left, const EchoBlock& right, Controls controls) noexcept {
        const float envelopeTarget = (static_cast<float>(controls.envelope + 64) / 127.f) * (.098413f + .1f) - .1f;
        constexpr float amountScale = std::bit_cast<float>(0x3988f214u);
        const float lfoAmount = static_cast<float>(controls.lfoAmount) / 127.f;
        const float lfoTarget = amountScale * echoCutoffExponential(lfoAmount * 4.f) - amountScale;
        const auto& envelopeGain = envelopeGain_.process(envelopeTarget);
        const auto& lfoGain = lfoGain_.process(lfoTarget);
        const float lfoRate = static_cast<float>(controls.lfoRate) / 127.f;
        const float lfoStep = std::min(.5f, std::exp(lfoRate * 8.f - 2.6f) / rate_);
        const float wobbleAmount = (static_cast<float>(controls.wobble) / 127.f) * .02f;

        EchoBlock envelope{};
        for (std::size_t n = 0; n < envelope.size(); ++n)
            envelope[n] = std::abs(left[n] + right[n]);
        follower_.process(envelope, .05f, .0001f, rate_);

        std::array<EchoBlock, 2> result{};
        for (std::size_t n = 0; n < envelope.size(); ++n) {
            lfoPhase_ += lfoStep;
            if (lfoPhase_ > .5f)
                lfoPhase_ -= 1.f;
            const float square = lfoPhase_ * lfoPhase_;
            const float lfo = (((-61.0011101f * square + 61.5717545f) * square - 19.5893593f)
                * square) + 1.00109994f;

            wobblePhase_ += 8.f * wobbleStep_;
            if (wobblePhase_ > 1.f) {
                seed_ = 0x0bb38435u * seed_ + 0x3619636bu;
                held_ = static_cast<float>(seed_) * 0x1p-31f - 1.f;
                wobblePhase_ -= 1.f;
            }
            const float target = held_ * wobbleAmount;
            wobbleCurrent_ += wobbleVelocity_ * wobbleStep_;
            wobbleVelocity_ += ((-1.4f * wobbleVelocity_) + (target - wobbleCurrent_)) * wobbleStep_;

            envelopeSmooth_ = envelopeSmooth_ * (1.f - envelopeCoefficient_) + envelope[n] * envelopeCoefficient_;
            const float common = envelopeGain[n] * envelopeSmooth_ + wobbleCurrent_;
            const float lfoSeconds = lfoGain[n] * lfo;
            result[0][n] = lfoSeconds + common;
            result[1][n] = -lfoSeconds + common;
        }
        return result;
    }

private:
    EchoControlReference envelopeGain_, lfoGain_;
    EchoEnvelopeReference follower_;
    float rate_{48000.f}, wobbleStep_{}, envelopeCoefficient_{};
    float lfoPhase_{}, wobblePhase_{}, wobbleCurrent_{}, wobbleVelocity_{}, held_{}, envelopeSmooth_{};
    std::uint32_t seed_{0x534u};
};

} // namespace grainrelay
