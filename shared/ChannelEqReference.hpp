#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace relay {

class ChannelEqReference {
    using Coefficients = std::array<float, 3>;

public:
    static constexpr int blockSize = 64;

    void reset(float sampleRate) {
        *this = {};
        sampleRate_ = sampleRate;
    }

    void configure(bool highpass, float highpassFrequency, bool highShelf,
                   float highShelfFrequency, float highShelfGain) {
        const bool updatePass = !passOn_ || highpassFrequency != passFrequency_;
        if (highpass && updatePass) {
            const float frequency = 20.f * std::pow(200.f, highpassFrequency);
            const float w = std::min((frequency * (1.f / sampleRate_)) * 6.2831854820251465f,
                                     1.99f);
            const float second = (2.f - w) / (2.f + w);
            const Coefficients target {
                static_cast<float>(static_cast<double>(second + 1.f) * std::cos(double(w))),
                second, 1.f - w
            };
            pass_.set(target, !passOn_);
            passFrequency_ = highpassFrequency;
        }
        passOn_ = highpass;

        const bool updateShelf = !shelfOn_ || highShelfFrequency != shelfFrequency_ || highShelfGain != shelfGain_;
        if (highShelf && updateShelf) {
            const float frequency = 1500.f * std::pow(14.666666984558105f, highShelfFrequency);
            const float db = 20.f * (2.f * highShelfGain - 1.f);
            const float base = std::exp((frequency * (1.f / sampleRate_)) * -6.f);
            const float offset = ((db * .9f) / 20.f) * (1.f - base);
            const float feed = base + std::max(offset, 0.f);
            const float pole = base - std::min(offset, 0.f);
            shelf_.set({feed, pole, (1.f - pole) / (1.f - feed)}, !shelfOn_);
            shelfFrequency_ = highShelfFrequency;
            shelfGain_ = highShelfGain;
        }
        shelfOn_ = highShelf;
    }

    void processBlock(float* left, float* right) {
        if (passOn_) {
            auto ramp = pass_.start();
            for (int i = 0; i < blockSize; ++i) {
                left[i] = left_.highpass(left[i], ramp.current);
                right[i] = right_.highpass(right[i], ramp.current);
                ramp.step();
            }
        }
        if (shelfOn_) {
            auto ramp = shelf_.start();
            for (int i = 0; i < blockSize; ++i) {
                left[i] = left_.shelf(left[i], ramp.current);
                right[i] = right_.shelf(right[i], ramp.current);
                ramp.step();
            }
        }
    }

private:
    struct Channel {
        float x = 0.f;
        float s1 = 0.f;
        float s2 = 0.f;
        float t = 0.f;
        float scaled = 0.f;
        float y = 0.f;

        float highpass(float input, const Coefficients& c) {
            const float nextS = (s1 * c[0] + (input - x)) - s2 * c[1];
            const float nextT = t * c[2] + (nextS - s1);
            const float output = nextT - t;
            x = input;
            s2 = s1;
            s1 = nextS;
            t = nextT;
            return output;
        }

        float shelf(float input, const Coefficients& c) {
            const float currentScaled = input * c[2];
            y = y * c[1] + (currentScaled - scaled * c[0]);
            scaled = currentScaled;
            return y;
        }
    };

    struct Ramp {
        Coefficients current {};
        Coefficients stepSize {};

        void step() {
            for (unsigned i = 0; i < current.size(); ++i)
                current[i] += stepSize[i];
        }
    };

    struct Smoothing {
        Coefficients current {};
        Coefficients target {};

        void set(Coefficients next, bool initialize) {
            target = next;
            for (unsigned i = 0; i < current.size(); ++i) {
                if (initialize || std::abs(current[i] - target[i]) < .000002f)
                    current[i] = target[i];
            }
        }

        Ramp start() {
            Ramp ramp {current};
            for (unsigned i = 0; i < current.size(); ++i) {
                ramp.stepSize[i] = (target[i] - current[i]) * .00390625f;
                current[i] = current[i] + 64.f * ramp.stepSize[i];
            }
            return ramp;
        }
    };

    float sampleRate_ = 48000.f;
    float passFrequency_ = 0.f;
    float shelfFrequency_ = .5f;
    float shelfGain_ = .5f;
    bool passOn_ = false;
    bool shelfOn_ = false;
    Channel left_, right_;
    Smoothing pass_, shelf_;
};

} // namespace relay
