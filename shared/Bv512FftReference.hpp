#pragma once

#include "Bv512VocoderReference.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>

namespace grainrelay {

class Bv512FftReference {
public:
    using Block = Bv512VocoderReference::Block;
    using Controls = Bv512VocoderReference::Controls;
    using BandCvInput = Bv512VocoderReference::BandCvInput;
    static constexpr int fftSize = 1024;
    static constexpr int blockSize = Bv512VocoderReference::blockSize;
    static constexpr int hopSize = fftSize / 2;
    static constexpr int wetLatency = fftSize - blockSize;
    static constexpr float idleThreshold = 4.0e-5f;

    void prepare(int sampleRate) noexcept {
        sampleRate_ = std::clamp(sampleRate, 8000, 384000);
        for (int i = 0; i < fftSize; ++i) {
            constexpr double tau = 6.2831853071795864769;
            const double phase = tau * i / fftSize;
            const double cosine = std::cos(phase);
            hamming_[i] = float(0.54 - 0.46 * cosine);
            synthesis_[i] = float((0.5 - 0.5 * cosine) / hamming_[i]);
            if (i < hopSize)
                twiddle_[i] = {cosine, -std::sin(phase)};
            std::uint16_t reversed = 0;
            for (int mask = fftSize >> 1, value = i; mask; mask >>= 1, value >>= 1) {
                if (value & 1)
                    reversed |= std::uint16_t(mask);
            }
            reverse_[i] = reversed;
        }

        const double levelBase = std::pow(16.0, 1.0 / 128.0);
        levels_[0] = 1e-8f;
        for (int i = 1; i < int(levels_.size()); ++i) {
            const float normalized = float(i) * (1.0f / 127.0f);
            levels_[i] = float(double(normalized) * std::pow(levelBase, i) * 0.06386857479810715);
        }
        time_ = bv512EnvelopeTimings(sampleRate_);
        reset();
    }

    void reset() noexcept {
        carrier_ = {};
        modulator_ = {};
        ready_ = {};
        carrierAwake_ = false;
        modulatorAwake_ = false;
        clearBandEnvelope();
    }

    void clearBandEnvelope() noexcept {
        envelope_ = {};
        cvOutputs_ = {};
    }

    void configure(const Controls& controls, bool eq = false) noexcept {
        controls_ = controls;
        eq_ = eq;
        const int shift = std::clamp(controls_.shift, -64, 63);
        shiftRatio_ = std::pow(2.0f, -1.0f - float(shift) * (1.0f / 63.5f)) * 2.0f;
    }

    const std::array<float, 16>& bandCvOutputs() const noexcept { return cvOutputs_; }
    const std::array<float, hopSize>& envelope() const noexcept { return envelope_; }

    void processBlock(Block& carrier, const Block& modulator, const BandCvInput& cv) noexcept {
        analyzeBlock(modulator);
        renderBlock(carrier, modulator, cv);
    }

    // Analyze and publish CV before the caller resolves current-block connections.
    void analyzeBlock(const Block& modulator, bool inputActive = true,
                      bool timeDomainEnvelopeActive = false) noexcept {
        if (eq_) {
            cvOutputs_.fill(0.0f);
            return;
        }
        modulatorAwake_ = inputActive || (modulatorAwake_ && (timeDomainEnvelopeActive ||
            std::ranges::any_of(envelope_, [](float value) { return value > idleThreshold; })));
        if (modulatorAwake_ && !controls_.freeze && push(modulator_, modulator)) {
            loadWindow(modulator_);
            transform(false);
            const float attack = std::min(1.0f, time_[raw(controls_.attack) / 4 + 2] * 4.0f);
            const float decay = std::min(1.0f, time_[raw(controls_.decay) / 2 + 2] * 4.0f);
            for (int i = 0; i < hopSize; ++i) {
                const float magnitude = i ? float(std::abs(transform_[i]))
                    : float(std::hypot(transform_[0].real(), transform_[hopSize].real()));
                const float target = 0.08f * magnitude;
                auto& prior = envelope_[i];
                prior += (target > prior ? attack : decay) * (target - prior);
            }
        }
        forBins(16, 0.7273531556129456f, [&](int port, int last, int boundary) {
            float sum = 0.0f;
            for (int i = last; i > boundary; --i)
                sum += envelope_[i];
            cvOutputs_[port] = last > boundary
                ? std::min(10.0f, sum / float(last - boundary)) : 0.0f;
        });
    }

    bool renderBlock(Block& carrier, const Block& modulator, const BandCvInput& cv,
                     bool inputActive = true) noexcept {
        if (!eq_ && cv.connected) {
            forBins(16, 0.7273531556129456f, [&](int port, int last, int boundary) {
                const bool connected = (cv.connected & (1u << port)) != 0;
                // The output samples the envelope before this block's input pass.
                if (!connected && modulatorAwake_)
                    return;
                const float value = connected ? std::max(cv.values[port], 0.0f) : 0.0f;
                for (int i = last; i > boundary; --i)
                    envelope_[i] = value;
            });
        }

        // A sleeping carrier keeps its overlap ring and cursor for the next active block.
        carrierAwake_ = inputActive || (carrierAwake_ && std::ranges::any_of(ready_, [](float sample) {
            return std::abs(sample) >= idleThreshold;
        }));
        if (!carrierAwake_) {
            const bool dryActive = !eq_ && controls_.mix != 127 && modulatorAwake_;
            const float dry = 1.0f - float(raw(controls_.mix)) * (1.0f / 127.0f);
            for (int i = 0; i < blockSize; ++i)
                carrier[i] = dryActive ? modulator[i] * dry : 0.0f;
            return dryActive;
        }

        if (push(carrier_, carrier)) {
            loadWindow(carrier_);
            transform(false);
            applySpectrum();
            transform(true);
            for (int i = 0; i < fftSize; ++i) {
                const float sample = float(transform_[i].real() * (1.0 / fftSize)) * synthesis_[i];
                float& ready = ready_[(i + carrier_.cursor) & (fftSize - 1)];
                ready = i < hopSize ? sample + ready : sample;
            }
        }

        const float wet = float(raw(controls_.mix)) * (1.0f / 127.0f);
        for (int i = 0; i < blockSize; ++i) {
            const float filtered = ready_[carrier_.cursor + i];
            carrier[i] = eq_ || controls_.mix == 127
                ? filtered : filtered * wet + modulator[i] * (1.0f - wet);
        }
        return true;
    }

private:
    struct Ring {
        std::array<float, fftSize> samples {};
        int cursor = 0;
    };

    static int raw(int value) noexcept { return std::clamp(value, 0, 127); }

    static bool push(Ring& ring, const Block& samples) noexcept {
        std::copy(samples.begin(), samples.end(), ring.samples.begin() + ring.cursor);
        ring.cursor = (ring.cursor + blockSize) & (fftSize - 1);
        return (ring.cursor & (hopSize - 1)) == 0;
    }

    void loadWindow(const Ring& ring) noexcept {
        for (int i = 0; i < fftSize; ++i) {
            const float sample = ring.samples[(i + ring.cursor) & (fftSize - 1)];
            transform_[i] = {sample * hamming_[i], 0.0};
        }
    }

    void transform(bool inverse) noexcept {
        for (int i = 0; i < fftSize; ++i) {
            const int other = reverse_[i];
            if (other > i)
                std::swap(transform_[i], transform_[other]);
        }
        for (int half = 1; half < fftSize; half *= 2) {
            const int stride = fftSize / (2 * half);
            for (int i = 0; i < fftSize; i += 2 * half) {
                for (int j = 0; j < half; ++j) {
                    const auto w = inverse ? std::conj(twiddle_[j * stride]) : twiddle_[j * stride];
                    const auto even = transform_[i + j];
                    const auto odd = transform_[i + j + half] * w;
                    transform_[i + j] = even + odd;
                    transform_[i + j + half] = even - odd;
                }
            }
        }
    }

    template<class Process>
    void forBins(int count, float interval, Process process) noexcept {
        float boundary = 9994240.0f / (float(sampleRate_) * shiftRatio_);
        int last = hopSize - 1;
        for (int port = count - 1; port >= 0; --port) {
            const int cutoff = port ? int(boundary) : -1;
            process(port, last, cutoff);
            last = std::min(last, cutoff);
            boundary *= interval;
        }
    }

    void applySpectrum() noexcept {
        float frequency = ((1.0f / float(sampleRate_)) * 11000.0f) * float(sampleRate_);
        constexpr float separation = 0.91f;
        constexpr float spacing = (1.0f - separation) * 0.15f + separation;
        constexpr float frequencyStep = spacing * spacing;
        const float emphasis = eq_ ? 0.0f : levels_[raw(controls_.emphasis)] * 0.03f;
        forBins(32, 0.8528500199317932f, [&](int band, int last, int cutoff) {
            const float tilt = std::max(0.0f, frequency - 100.0f) * emphasis;
            const float level = ((tilt + 2.5f) * levels_[raw(controls_.levels[band])] + 1e-8f) * 1.2f;
            for (int i = last; i > cutoff; --i) {
                const int source = std::min(hopSize - 1, int(float(i) * shiftRatio_));
                const float gain = eq_ ? level : level * envelope_[source];
                transform_[i] *= gain;
                transform_[i ? fftSize - i : hopSize] *= gain;
            }
            frequency *= frequencyStep;
        });
    }

    int sampleRate_ = 44100;
    Controls controls_ {};
    bool eq_ = false;
    float shiftRatio_ = 1.0f;
    Ring carrier_ {}, modulator_ {};
    bool carrierAwake_ = false, modulatorAwake_ = false;
    std::array<float, fftSize> hamming_ {}, synthesis_ {}, ready_ {};
    std::array<std::uint16_t, fftSize> reverse_ {};
    std::array<std::complex<double>, fftSize> transform_ {};
    std::array<std::complex<double>, hopSize> twiddle_ {};
    std::array<float, hopSize> envelope_ {};
    std::array<float, 16> cvOutputs_ {};
    std::array<float, 128> time_ {}, levels_ {};
};

} // namespace grainrelay
