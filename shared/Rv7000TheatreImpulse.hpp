#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace rv7000_reference {

struct Sample {
    float left{};
    float right{};
};

struct Geometry {
    int effectiveRate;
    int predelayFrames;
    int availableFrames;
    int decayStart;
};

struct Controls {
    int decay;
    int hiEq;
    int hfDamp;
    int lfDamp;
    bool rackEq;
};

struct WetEq {
    float highPole;
    float lowPole;
    float bandGain;
    float priorBandGain;
    float lastBandGain;
    float bandInput;
};

inline WetEq mm07WetEq(float rate) noexcept {
    constexpr float knob = 0.007874015718698502f;
    constexpr float rawFrequency = 107.f;
    constexpr float rawGain = -13.f;
    constexpr float rawQ = 63.f;
    constexpr float rawLowGain = -21.f;

    const float center = std::pow(1.0507566928863525f, (rawFrequency * knob) * 127.f)
        * ((50265.484375f / rate) * (0.0018587674712762237f * 2.f));
    const float q = static_cast<float>(static_cast<double>(rawQ * knob)
        * std::pow(16., static_cast<double>(rawQ) / 128.) * 0.06386857479810715);
    float bandwidth = q * 16.f + .25f;
    const float gain = rawGain * .28346455097198486f;
    bandwidth *= -2.4f / gain;
    const float a = (bandwidth - center * .5f) / ((bandwidth + bandwidth) + center);
    const float b = std::cos(center) * (.5f + a);
    const float lowPole = std::exp((std::exp((127.f * knob) * 3.f) * -314.1592712402344f) / rate);
    const float lowGain = rawLowGain * -.015748031437397003f;
    const float adjust = ((1.f - lowPole) * lowGain) * .9f;
    return {lowPole + adjust, lowPole, std::pow(10.f, rawGain * .014173227362334728f) - 1.f,
            a + a, b + b, .5f - a};
}

struct Shelf {
    float prior{};
    float last{};

    float filter(float x, float a, float b, float c) noexcept {
        const float state = (last * b - prior * a) + c * x;
        const float out = x + (state - prior);
        prior = last;
        last = state;
        return out;
    }
};

struct Damping {
    std::array<float, 4> hf{};
    std::array<float, 4> lf{};

    float filter(float sample, const std::array<float, 4>& high,
                 const std::array<float, 4>& low, bool highEnabled, bool lowEnabled) noexcept {
        if (highEnabled) {
            for (int pole = 0; pole < 4; ++pole) {
                hf[pole] = (1.f - high[pole]) * hf[pole] + high[pole] * sample;
                sample = hf[pole];
            }
        }
        if (lowEnabled) {
            for (int pole = 0; pole < 4; ++pole) {
                const float state = low[pole] * lf[pole] + sample;
                sample = state - lf[pole];
                lf[pole] = state;
            }
        }
        return sample;
    }
};

struct EqHistory {
    float lastParam{};
    float lastOutput{};
    float lastBand{};
    float priorBand{};

    float filter(float x, WetEq eq) noexcept {
        const float band = (x * eq.bandInput + lastBand * eq.lastBandGain) - priorBand * eq.priorBandGain;
        const float param = x + (band - priorBand) * eq.bandGain;
        const float out = (param - lastParam * eq.highPole) + lastOutput * eq.lowPole;
        *this = {param, out, band, lastBand};
        return out;
    }
};

inline float dampingWeight(float x) noexcept {
    if (x > 3.7f)
        return 1.f;
    const float t = 1.f - x * .27f;
    return 1.f - (t * t) * t;
}

inline float hfInitialSpan(float rapid) noexcept {
    float power = rapid * rapid;
    power *= rapid; // 3
    power *= power; // 6
    power *= rapid; // 7
    power *= power; // 14
    power *= rapid; // 15
    power *= power; // 30
    power *= rapid; // 31
    power *= power; // 62
    power *= power; // 124
    power *= rapid; // 125
    power *= power; // 250
    power *= power; // 500
    power *= power; // 1000
    return power * 1.3f;
}

inline int decayFrames(const Geometry& geometry, float d) noexcept {
    const auto rate = static_cast<float>(geometry.effectiveRate);
    const float availableSeconds = static_cast<float>(geometry.availableFrames) * (1.f / rate);
    return static_cast<int>(((availableSeconds * d) * ((d * 1.5f) * d) + .1f) * rate);
}

// The neutral response includes the predelay and excludes host latency.
class TheatreImpulse {
public:
    TheatreImpulse(const Geometry& geometry, const Controls& controls) noexcept {
        constexpr float knob = .007874015718698502f;
        const float rate = static_cast<float>(geometry.effectiveRate);
        const float inverseRate = 1.f / rate;
        const float d = static_cast<float>(controls.decay) * knob;
        dSquared_ = d * d;
        const int duration = decayFrames(geometry, d);
        decrease_ = d <= .99f ? 1.f / static_cast<float>(duration) : 0.f;
        const int steady = static_cast<int>(rate * .03f);
        stop_ = geometry.predelayFrames + std::min(geometry.availableFrames, steady + duration);
        decayStart_ = geometry.decayStart;

        const float w = std::min(3.f, 80211.7109375f * inverseRate);
        const float g = std::pow(2.f, (static_cast<float>(controls.hiEq) * (2.f * knob)) * 3.f);
        const float v = 4.f * std::min(1.f, g);
        shelfA_ = (v - w) / (v + w);
        shelfB_ = std::cos(w) * (shelfA_ + 1.f);
        shelfC_ = (.5f * (1.f - shelfA_)) * (g - 1.f);

        const float hfDamp = static_cast<float>(controls.hfDamp) * knob;
        const float hSquared = hfDamp * hfDamp;
        hfSlow_ = 1.f - hSquared * .00001f;
        hfRapid_ = 1.f - hSquared * .00015f;
        hfSpan_ = hfInitialSpan(hfRapid_);
        const float lfDamp = static_cast<float>(controls.lfDamp) * knob;
        lfStep_ = (lfDamp * lfDamp) * (inverseRate * 4.f);
        lfRise_ = 200.f * inverseRate;
        highEnabled_ = hfDamp > .01f;
        lowEnabled_ = lfDamp > .01f;
        rackEq_ = controls.rackEq;
        rack_ = mm07WetEq(rate);
    }

    Sample process(Sample input) noexcept {
        Sample out{};
        if (frame_ < stop_) {
            std::array<float, 4> high{1.f, 1.f, 1.f, 1.f};
            std::array<float, 4> low{};
            if (highEnabled_) {
                float span = (hfSpan_ * hfSpan_) * hfSpan_;
                for (auto& weight : high) {
                    weight = dampingWeight((hfBase_ + span) + .02f);
                    span *= 4.f;
                }
            }
            if (lowEnabled_) {
                float rise = lfRise_;
                for (auto& feedback : low) {
                    feedback = 1.f - dampingWeight(rise);
                    rise *= .25f;
                }
            }
            out.left = damping_[0].filter(shelf_[0].filter(input.left, shelfA_, shelfB_, shelfC_),
                                           high, low, highEnabled_, lowEnabled_);
            out.right = damping_[1].filter(shelf_[1].filter(input.right, shelfA_, shelfB_, shelfC_),
                                            high, low, highEnabled_, lowEnabled_);
            const float multiplier = (decay_ * decay_) * (decay_ * (1.f - dSquared_)) + decay_ * dSquared_;
            out.left *= multiplier;
            out.right *= multiplier;
            if (frame_ >= decayStart_) {
                decay_ -= decrease_;
                hfBase_ *= hfSlow_;
                hfSpan_ *= hfRapid_;
                lfRise_ += lfStep_;
            }
        }
        if (rackEq_) {
            out.left = rackHistory_[0].filter(out.left, rack_);
            out.right = rackHistory_[1].filter(out.right, rack_);
        }
        ++frame_;
        return out;
    }

    int decayEnd() const noexcept { return stop_; }

private:
    std::array<Shelf,2> shelf_ {};
    std::array<Damping,2> damping_ {};
    std::array<EqHistory,2> rackHistory_ {};
    WetEq rack_ {};
    int frame_ = 0, stop_ = 0, decayStart_ = 0;
    float decay_ = 1.f, dSquared_ = 0.f, decrease_ = 0.f;
    float shelfA_ = 0.f, shelfB_ = 0.f, shelfC_ = 0.f;
    float hfBase_ = .2f, hfSpan_ = 0.f, hfSlow_ = 0.f, hfRapid_ = 0.f;
    float lfStep_ = 0.f, lfRise_ = 0.f;
    bool highEnabled_ = false, lowEnabled_ = false, rackEq_ = false;
};

} // namespace rv7000_reference
