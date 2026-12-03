#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace grainrelay {

inline std::array<float,128> bv512EnvelopeTimings(int sampleRate) noexcept {
    // The rack table uses a single Newton refinement of each SSE reciprocal.
    const auto reciprocal = [](float value) {
#if defined(__SSE__) || defined(_M_X64)
        const float estimate = _mm_cvtss_f32(_mm_rcp_ss(_mm_set_ss(value)));
        return (estimate + estimate) - ((estimate * estimate) * value);
#else
        return 1.f / value;
#endif
    };
    const float inverseRate = reciprocal(64000.f / static_cast<float>(sampleRate));
    std::array<float,128> timings {};
    timings[0] = 1.1f;
    for (int i = 1; i < static_cast<int>(timings.size()); ++i) {
        const float exponent = static_cast<float>(i) * .78125f;
        const float duration = static_cast<float>(4.0 * std::pow(1.1, static_cast<double>(exponent)));
        timings[i] = reciprocal(duration * inverseRate);
    }
    return timings;
}

// Time-domain mono carrier and modulator configuration used by MM01. The
// caller supplies an entire native rack block so the modulator can be
// analyzed before the carrier for that same block.
class Bv512VocoderReference {
public:
    static constexpr int blockSize = 64;
    using Block = std::array<float, blockSize>;

    struct Controls {
        int emphasis = 64;
        int shift = 0;
        int attack = 0;
        int decay = 30;
        bool freeze = false;
        int mix = 127;
        std::array<int, 32> levels {
            127, 127, 127, 127, 127, 127, 127, 127,
            127, 127, 127, 127, 127, 127, 127, 127,
            127, 127, 127, 127, 127, 127, 127, 127,
            127, 127, 127, 127, 127, 127, 127, 127,
        };
        int bands = 0;
    };

    struct BandCvInput {
        std::array<float, 16> values {};
        unsigned connected = 0;
    };

    void prepare(int sampleRate) {
        sampleRate_ = std::clamp(sampleRate, 8000, 384000);
        const double base = std::pow(16.0, 1.0 / 128.0);
        level_[0] = 1e-8f;
        for (int raw = 1; raw < int(level_.size()); ++raw) {
            const float normalized = float(raw) * (1.0f / 127.0f);
            level_[raw] = float(double(normalized) * std::pow(base, raw) * 0.06386857479810715);
        }
        time_ = bv512EnvelopeTimings(sampleRate_);
        reset();
    }

    void reset() noexcept {
        carrier_ = {};
        modulator_ = {};
        envelope_.fill(1e-8f);
        cvOutputs_ = {};
        activeShift_ = 128;
        bandCount_ = 0;
    }

    void configure(Controls controls) noexcept { controls_ = controls; }

    const std::array<float, 16>& bandCvOutputs() const noexcept { return cvOutputs_; }

    bool analysisHasEnergy(float threshold) const noexcept {
        return std::ranges::any_of(envelope_, [threshold](float value) { return value > threshold; });
    }

    void processBlock(Block& carrier, const Block& modulator) noexcept {
        processBlock(carrier, modulator, {});
    }

    void processBlock(Block& carrier, const Block& modulator,
                      const BandCvInput& bandCv) noexcept {
        analyzeBlock(modulator);
        renderBlock(carrier,modulator,bandCv);
    }

    void analyzeBlock(const Block& modulator) noexcept {
        const int bands = std::clamp(controls_.bands, 0, 3);
        const int count = 4 << bands;
        if (count != bandCount_) {
            reset();
            bandCount_ = count;
        }
        const int shift = std::clamp(controls_.shift, -64, 63);
        if (shift != activeShift_) {
            updateCoefficients(bands, shift);
            activeShift_ = shift;
        }

        if (!controls_.freeze)
            analyze(modulator);

        const int bandsPerPort = bandCount_ == 32 ? 2 : 1;
        const int portCount = bandCount_ / bandsPerPort;
        cvOutputs_.fill(0.0f);
        for (int port = 0; port < portCount; ++port) {
            const int first = port * bandsPerPort;
            const float output = bandsPerPort == 2
                ? (envelope_[first] + envelope_[first + 1]) * 0.5f : envelope_[first];
            cvOutputs_[port] = std::min(output, 10.0f);
        }
    }

    void renderBlock(Block& carrier, const Block& modulator, const BandCvInput& bandCv) noexcept {
        const int bandsPerPort = bandCount_ == 32 ? 2 : 1;
        const int portCount = bandCount_ / bandsPerPort;
        for (int port = 0; port < portCount; ++port) {
            if (bandCv.connected & (1u << port)) {
                const int first = port * bandsPerPort;
                const float value = std::max(bandCv.values[port], 0.0f);
                envelope_[first] = value;
                if (bandsPerPort == 2)
                    envelope_[first + 1] = value;
            }
        }
        const float emphasis = level_[raw(controls_.emphasis)] * 0.03f;
        const int mix = raw(controls_.mix);
        const float wet = float(mix) * (1.0f / 127.0f);
        std::array<float, 32> steps {};
        for (int i = 0; i < bandCount_; ++i) {
            const float tilt = std::max(frequencyHz_[i] - 100.0f, 0.0f) * emphasis;
            const float gain = (tilt + 2.5f) * level_[raw(controls_.levels[i])] + 1e-8f;
            const float target = (carrierCoefficients_[i].scale * gain) * envelope_[i];
            steps[i] = (target - carrier_.bands[i].gain) * (1.0f / 64.0f);
        }

        for (int i = 0; i < blockSize; ++i) {
            const float input = differentiate(carrier_, carrier[i]);
            std::array<float, 4> lanes {};
            for (int band = 0; band < bandCount_; ++band) {
                auto& state = carrier_.bands[band];
                const float filtered = filter(state, carrierCoefficients_[band], input);
                state.gain += steps[band];
                lanes[band & 3] += filtered * state.gain;
            }
            const float synthesized = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
            carrier[i] = mix == 127 ? synthesized : synthesized * wet + modulator[i] * (1.0f - wet);
        }
    }

private:
    struct Coefficients {
        float a, b, c, d, scale;
    };

    struct Band {
        float a1 = 0, a2 = 0, b1 = 0, b2 = 0;
        float gain = 0;
    };

    struct Channel {
        float x1 = 0, x2 = 0, x3 = 0;
        std::array<Band, 32> bands {};
    };

    static int raw(int control) noexcept { return std::clamp(control, 0, 127); }

    static float differentiate(Channel& state, float input) noexcept {
        const float result = (((input - state.x1) - state.x2) + state.x3) + 1e-10f;
        state.x3 = state.x2;
        state.x2 = state.x1;
        state.x1 = input;
        return result;
    }

    static float filter(Band& state, const Coefficients& coeff, float input) noexcept {
        const float first = (input + state.a1 * coeff.a) - state.a2 * coeff.b;
        const float second = (state.b1 * coeff.c + first) - state.b2 * coeff.d;
        state.a2 = state.a1;
        state.a1 = first;
        state.b2 = state.b1;
        state.b1 = second;
        return second;
    }

    static Coefficients coefficients(float upper, float gain, float separation) noexcept {
        const float width = 1.0f - separation;
        const float invDamping = 1.0f / (1.6f / width);
        constexpr float pi = 3.1415927410125732f;
        constexpr float tau = 6.2831854820251465f;
        const float lower = upper * separation;
        const float cosUpper = std::cos(upper * tau);
        const float cosLower = std::cos(lower * tau);
        const float a = std::exp((upper * -pi) * invDamping) * (cosUpper + cosUpper);
        const float b = std::exp((upper * -tau) * invDamping);
        const float c = std::exp((lower * -pi) * invDamping) * (cosLower + cosLower);
        const float d = std::exp((lower * -tau) * invDamping);
        return {a, b, c, d, ((1.0f - a) + b) * gain};
    }

    void updateCoefficients(int bands, int shift) noexcept {
        constexpr std::array<float, 4> separations {0.4f, 0.66f, 0.825f, 0.91f};
        const float separation = separations[bands];
        const float width = 1.0f - separation;
        const float spacing = width * 0.15f + separation;
        const float skew = spacing * spacing;
        const float ratio = std::pow(2.0f, -1.0f - float(shift) * 0.015748031437397003f) * 2.0f;
        const float offset = 1.0f / ratio;
        float normalized = (1.0f / float(sampleRate_)) * 11000.0f;
        float hz = normalized * float(sampleRate_);
        float modulatorGain = 0.016f / float(bandCount_);
        for (int i = bandCount_ - 1; i >= 0; --i) {
            carrierCoefficients_[i] = coefficients(offset * normalized, width * width, separation);
            modulatorCoefficients_[i] = coefficients(normalized, modulatorGain, separation);
            frequencyHz_[i] = hz;
            normalized *= skew;
            hz *= skew;
            modulatorGain *= 1.0f / spacing;
        }
    }

    void analyze(const Block& modulator) noexcept {
        std::array<float, 32> absoluteSum {};
        for (float sample : modulator) {
            const float input = differentiate(modulator_, sample);
            for (int band = 0; band < bandCount_; ++band) {
                const auto& coeff = modulatorCoefficients_[band];
                const float filtered = filter(modulator_.bands[band], coeff, input * coeff.scale);
                absoluteSum[band] += std::abs(filtered);
            }
        }
        const float attack = std::min(time_[raw(controls_.attack) / 4 + 2] * 0.5f, 1.0f);
        const float decay = std::min(time_[raw(controls_.decay) / 2 + 2] * 0.5f, 1.0f);
        for (int band = 0; band < bandCount_; ++band) {
            const float previous = envelope_[band];
            const float smoothing = absoluteSum[band] > previous ? attack : decay;
            envelope_[band] = smoothing * (absoluteSum[band] - previous) + previous;
        }
    }

    int sampleRate_ = 44100;
    int activeShift_ = 128;
    int bandCount_ = 0;
    Controls controls_ {};
    Channel carrier_ {}, modulator_ {};
    std::array<float, 32> envelope_ {}, frequencyHz_ {};
    std::array<float, 16> cvOutputs_ {};
    std::array<float, 128> level_ {}, time_ {};
    std::array<Coefficients, 32> carrierCoefficients_ {}, modulatorCoefficients_ {};
};

} // namespace grainrelay
