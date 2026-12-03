#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace relay {

class MClassEqReference {
public:
    static constexpr int blockSize = 64;

    struct Band {
        bool enabled = false;
        int frequency = 500;
        int gain = 0;
        int q = 20;

        bool operator==(const Band&) const = default;
    };

    struct Settings {
        bool lowCut = false;
        Band lowShelf{};
        Band parametric1{false, 500, 0, 64};
        Band parametric2{false, 500, 0, 64};
        Band highShelf{};

        bool operator==(const Settings&) const = default;
    };

    void prepare(unsigned sampleRate) noexcept {
        sampleRate_ = static_cast<float>(sampleRate);
        recalculate();
        reset();
    }

    void prepareRack(unsigned sampleRate) noexcept {
        // Reason constructs the EQ with its default settings at 44.1 kHz.
        settings_ = {};
        prepare(44100);
        rackInitial_ = current_;
        sampleRate_ = static_cast<float>(sampleRate);
        recalculate();
    }

    void resetRack() noexcept {
        state_ = {};
        current_ = rackInitial_;
        active_ = {};
    }

    void configure(Settings settings) noexcept {
        if (settings_ == settings)
            return;
        settings_ = settings;
        recalculate();
    }

    void reset() noexcept {
        state_ = {};
        current_ = target_;
        for (unsigned i = 0; i < active_.size(); ++i)
            active_[i] = bandEnabled(i);
    }

    // Both channels share the coefficient ramps. Each keeps its own filter history.
    void processBlock(float* left, float* right) noexcept {
        processCut(left, right);
        for (unsigned i = 0; i < active_.size(); ++i) {
            const bool active = bandEnabled(i) || std::abs(current_[i].gain) >= 1.0e-4f;
            if (!active && active_[i]) {
                state_[0].bands[i] = {};
                state_[1].bands[i] = {};
            }
            active_[i] = active;
            if (active)
                processBand(i, left, right);
        }
        if (!settings_.lowCut) {
            for (auto& channel : state_)
                channel.lowCut = {};
        }
    }

    void advanceWithoutAudio() noexcept {
        // Bypass skips the audio kernels while the installed rack keeps smoothing.
        for (unsigned i = 0; i < active_.size(); ++i)
            if (bandEnabled(i) || std::abs(current_[i].gain) >= 1.0e-4f)
                processBand(i, nullptr, nullptr);
    }

    bool tailQuiet(std::size_t channel) const noexcept {
        const auto quiet = [](const auto& state) {
            return std::abs(state.z0) < 1.e-4f && std::abs(state.z1) < 1.e-4f;
        };
        const auto& state = state_[channel];
        return quiet(state.lowCut) && std::ranges::all_of(state.bands,quiet);
    }

private:
    struct Coefficients {
        float gain = 0.f;
        float damping = 0.f;
        float frequency = 0.f;
    };

    struct FilterState {
        float z0 = 0.f;
        float z1 = 0.f;
    };

    struct ChannelState {
        std::array<FilterState, 4> bands{};
        FilterState lowCut{};
    };

    static float amplitude(int gain) noexcept {
        return std::pow(10.f, static_cast<float>(gain) * 0.01437142863869667f);
    }

    Coefficients lowShelf(const Band& band) const noexcept {
        const auto g = amplitude(band.gain);
        const float freq = std::exp(static_cast<float>(band.frequency) * 0.0029957001097500324f);
        const float q = std::exp(static_cast<float>(band.q) * 0.01091570034623146f);
        const float f = std::min((4.f / (g * .18f + 1.f)) * ((188.4955596923828f / sampleRate_) * freq), 1.3f);
        const float d = std::min((.6f / q) * g + 2.f / q, 1.f / f);
        return {band.enabled ? g - 1.f : 0.f, d, f};
    }

    Coefficients highShelf(const Band& band) const noexcept {
        const auto g = amplitude(band.gain);
        const float freq = std::exp(static_cast<float>(band.frequency) * 0.0013862999621778727f);
        const float q = std::exp(static_cast<float>(band.q) * 0.01091570034623146f);
        const float rawFrequency = std::min((18849.556640625f / sampleRate_) * freq, 1.7f);
        const float gain = (1.14f - rawFrequency * .285f) * (g - 1.f);
        const float inverseQ = 2.f / q;
        const float f = std::min((rawFrequency / (inverseQ + inverseQ + 1.f)) * (g * .04f + 1.f), 1.3f);
        const float d = std::min((g * .12f + 1.f) * inverseQ, 1.f / f);
        return {band.enabled ? gain : 0.f, d, f};
    }

    Coefficients parametric(const Band& band, bool second) const noexcept {
        const auto g = amplitude(band.gain);
        const float freq = std::exp(static_cast<float>(band.frequency) * 0.006238324102014303f);
        float q = std::exp(static_cast<float>(band.q) * 0.027289260178804398f);
        if (g < 1.f)
            q = g * q;
        constexpr float angular = 245.4369354248047f;
        const float w = std::min(second ? (angular / sampleRate_) * freq : (freq * angular) / sampleRate_, 3.f);
        const float a = (q - w * .5f) / (q + q + w);
        const float cos = std::cos(w);
        return {band.enabled ? (g - 1.f) * (.5f - a) : 0.f,
                a + a, (cos + cos) * (a + .5f)};
    }

    void recalculate() noexcept {
        highpassFrequency_ = 157.0796356201172f / sampleRate_;
        target_ = {lowShelf(settings_.lowShelf), parametric(settings_.parametric1, false),
                   parametric(settings_.parametric2, true), highShelf(settings_.highShelf)};
    }

    bool bandEnabled(unsigned index) const noexcept {
        switch (index) {
            case 0: return settings_.lowShelf.enabled;
            case 1: return settings_.parametric1.enabled;
            case 2: return settings_.parametric2.enabled;
            default: return settings_.highShelf.enabled;
        }
    }

    static Coefficients difference(Coefficients end, Coefficients start, float ratio) noexcept {
        return {(end.gain - start.gain) * ratio, (end.damping - start.damping) * ratio,
                (end.frequency - start.frequency) * ratio};
    }

    static void accumulate(Coefficients& value, Coefficients step) noexcept {
        value.gain += step.gain;
        value.damping += step.damping;
        value.frequency += step.frequency;
    }

    static float shelfState(float sample, FilterState& state, Coefficients c) noexcept {
        state.z0 += state.z1 * c.frequency;
        const float high = (sample - state.z0) - state.z1 * c.damping;
        state.z1 += high * c.frequency;
        return high;
    }

    static float parametricSample(float sample, FilterState& state, Coefficients c) noexcept {
        const float next = (state.z0 * c.frequency + sample * c.gain) - state.z1 * c.damping;
        const float output = sample + (next - state.z1);
        state.z1 = state.z0;
        state.z0 = next;
        return output;
    }

    void processBand(unsigned band, float* left, float* right) noexcept {
        auto& current = current_[band];
        const Coefficients step = difference(target_[band], current, 1.f / 16.f);
        accumulate(current, step);
        const Coefficients sampleStep = difference(target_[band], current, 1.f / 1024.f);
        const std::array audio{left, right};
        for (unsigned channel = 0; channel < audio.size(); ++channel) {
            if (!audio[channel])
                continue;
            Coefficients coefficient = current;
            auto& state = state_[channel].bands[band];
            for (int i = 0; i < blockSize; ++i) {
                auto& sample = audio[channel][i];
                if (band == 0) {
                    shelfState(sample, state, coefficient);
                    sample += state.z0 * coefficient.gain;
                } else if (band == 3) {
                    sample += shelfState(sample, state, coefficient) * coefficient.gain;
                } else {
                    sample = parametricSample(sample, state, coefficient);
                }
                accumulate(coefficient, sampleStep);
            }
        }
    }

    void processCut(float* left, float* right) noexcept {
        if (!settings_.lowCut)
            return;
        const std::array audio{left, right};
        for (unsigned channel = 0; channel < audio.size(); ++channel) {
            if (!audio[channel])
                continue;
            auto& state = state_[channel].lowCut;
            const Coefficients cut{0.f, 1.21f, highpassFrequency_};
            for (int i = 0; i < blockSize; ++i)
                audio[channel][i] = shelfState(audio[channel][i], state, cut);
        }
    }

    std::array<Coefficients, 4> target_{};
    std::array<Coefficients, 4> current_{};
    std::array<Coefficients, 4> rackInitial_{};
    std::array<bool, 4> active_{};
    std::array<ChannelState, 2> state_{};
    float sampleRate_ = 48000.f;
    float highpassFrequency_ = 0.f;
    Settings settings_{};
};

} // namespace relay
