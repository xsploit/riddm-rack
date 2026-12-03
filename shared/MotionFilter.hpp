#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>

namespace relay {

enum class FilterMode { bypass, lowPass, bandPass, combPositive, combNegative, amplitudeModulation };
enum class ShapeMode { bypass, sine, saturate, clip, quantize, noise };

class MotionFilter {
public:
    void prepare(double sampleRate) {
        sampleRate_ = std::max(1.0, sampleRate);
        mode_ = FilterMode::bypass;
        cutoffRow_ = -1;
        resonanceRow_ = -1;
        reset();
    }

    void reset() {
        delayLine_.fill(0.0f);
        writePosition_ = 0;
        previous_ = older_ = phase_ = 0.0f;
        blockPosition_ = 0;
        combStart_ = -1;
        combTail_ = 0.0f;
        combHasInput_ = false;
    }

    bool tailSilent() const {
        switch (mode_) {
        case FilterMode::lowPass:
        case FilterMode::bandPass:
            return std::abs(previous_) < 1.0e-5f && std::abs(older_) < 1.0e-5f;
        case FilterMode::combPositive:
        case FilterMode::combNegative:
            return combTail_ < 1.0e-4f;
        default:
            return true;
        }
    }

    static constexpr float cutoffOctaves(float normalizedCutoff) {
        return normalizedCutoff * (127.0f / 16.0f) - 3.0f;
    }

    // The factory voice graph uses the presence of a gain ramp to determine
    // whether a slice has input. The original engine uses the actual samples.
    bool beginNativeSlice(FilterMode mode, float octaves, float resonance, bool inputActive) {
        setMode(mode);
        if (!inputActive && tailSilent())
            return false;
        combHasInput_ = inputActive;
        // The native two-pole filters damp their free decay once the input descriptor is empty.
        if (!inputActive && isTwoPole())
            resonance = std::min(resonance, 0.25f);
        set(mode, octaves, resonance);
        return true;
    }

    void set(FilterMode mode, float octaves, float resonance) {
        setMode(mode);
        if (mode == FilterMode::bypass)
            return;

        const bool twoPole = mode == FilterMode::lowPass || mode == FilterMode::bandPass;
        const int resonanceRow = bucket(resonance, twoPole ? 31 : 255);
        const float position = (std::clamp(octaves, -3.0f, 7.0f) + 3.0f) * 24.0f;
        const int cutoffRow = static_cast<int>(position);
        const float fraction = position - static_cast<float>(cutoffRow);
        if (cutoffRow == cutoffRow_ && resonanceRow == resonanceRow_ && fraction == fraction_)
            return;

        if (cutoffRow != cutoffRow_ || resonanceRow != resonanceRow_) {
            if (twoPole) {
                if (cutoffRow_ >= 0 && cutoffRow != cutoffRow_)
                    movePoleHistory(cutoffRow_, cutoffRow);
                poleStart_ = makePoleRow(cutoffRow, resonanceRow);
                poleEnd_ = makePoleRow(std::min(cutoffRow + 1, 240), resonanceRow);
            } else {
                const auto next = std::min(cutoffRow + 1, 240);
                frequencyStart_ = static_cast<float>(limitedFrequency(cutoffRow));
                frequencyEnd_ = static_cast<float>(limitedFrequency(next));
                delayStart_ = delayRow(cutoffRow);
                delayEnd_ = delayRow(next);
                const double r = resonanceRow / 255.0;
                if (mode == FilterMode::amplitudeModulation) {
                    const double sine = std::sin(pi_ * 0.5 * r);
                    const double mix = std::max(0.000009999999747378752, sine * sine);
                    dryBias_ = static_cast<float>(1.0 / mix - 1.0);
                    outputGain_ = static_cast<float>(mix * std::sqrt(2.0 / (3.0 * mix * mix - 4.0 * mix + 2.0)));
                } else {
                    feedback_ = static_cast<float>(1.0 - std::exp(-4.0 * r));
                    outputGain_ = static_cast<float>(std::exp(-0.3453877641 - 0.6907755282 * r));
                    const double tailResonance = (resonanceRow / 8) / 31.0;
                    const double tailDecay = std::pow(
                        1.0 - std::exp(-4.0 * tailResonance), 64.0 * rawFrequency(cutoffRow));
                    combTailDecay_ = tailDecay < 1.0e-8 ? 0.0f : static_cast<float>(tailDecay);
                }
            }
        }

        cutoffRow_ = cutoffRow;
        resonanceRow_ = resonanceRow;
        fraction_ = fraction;
        if (twoPole) {
            a_ = interpolate(poleStart_.a, poleEnd_.a, fraction);
            b_ = interpolate(poleStart_.b, poleEnd_.b, fraction);
            inputGain_ = interpolate(poleStart_.gain, poleEnd_.gain, fraction);
        } else {
            frequency_ = interpolate(frequencyStart_, frequencyEnd_, fraction);
            delayQ15_ = static_cast<int>(interpolate(delayStart_, delayEnd_, fraction));
        }
    }

    bool isComb() const {
        return mode_ == FilterMode::combPositive || mode_ == FilterMode::combNegative;
    }

    bool isTwoPole() const { return mode_ == FilterMode::lowPass || mode_ == FilterMode::bandPass; }
    float inputTrim() const { return isTwoPole() ? inputGain_ : outputGain_; }

    float process(float input, bool detectCombInput = true, bool inputAlreadyScaled = false) {
        switch (mode_) {
        case FilterMode::lowPass:
        case FilterMode::bandPass: {
            const float scaledInput = inputAlreadyScaled ? input : inputGain_ * input;
            const float next = (a_ * previous_ + scaledInput) + b_ * older_;
            const float result = mode_ == FilterMode::lowPass ? next : next - previous_;
            older_ = previous_;
            previous_ = next;
            blockPosition_ = (blockPosition_ + 1) & 63;
            if (blockPosition_ == 0) {
                if (std::abs(previous_) < 1.0e-8f)
                    previous_ = 0.0f;
                if (std::abs(older_) < 1.0e-8f)
                    older_ = 0.0f;
            }
            return result;
        }
        case FilterMode::combPositive:
        case FilterMode::combNegative: {
            if (blockPosition_ == 0) {
                if (combStart_ < 0)
                    combStart_ = delayQ15_;
                combDelay_ = combStart_;
                combIncrement_ = (delayQ15_ - combStart_) / 16;
                combStart_ = delayQ15_;
            }
            const int readQ15 = ((writePosition_ << 15) - combDelay_) & ((4096 << 15) - 1);
            const int readPosition = readQ15 >> 15;
            const float fraction = static_cast<float>(readQ15 & 0x7fff) / 32768.0f;
            const float delayed = interpolate(delayLine_[readPosition], delayLine_[(readPosition + 1) & 4095], fraction);
            const float signedDelay = mode_ == FilterMode::combPositive ? delayed : -delayed;
            const float scaledInput = inputAlreadyScaled ? input : outputGain_ * input;
            if (detectCombInput)
                combHasInput_ |= std::abs(scaledInput) >= 1.0e-8f;
            delayLine_[writePosition_] = scaledInput + feedback_ * signedDelay;
            writePosition_ = (writePosition_ + 1) & 4095;
            blockPosition_ = (blockPosition_ + 1) & 63;
            if ((blockPosition_ & 3) == 0)
                combDelay_ += combIncrement_;
            if (blockPosition_ == 0) {
                combTail_ = combHasInput_ ? 1.0f : combTail_ * combTailDecay_;
                combHasInput_ = false;
            }
            return scaledInput + signedDelay;
        }
        case FilterMode::amplitudeModulation: {
            if (blockPosition_ == 0) {
                amCoefficient_ = amCoefficient(frequency_);
                const float nextPhase = phase_ + frequency_;
                previous_ = amWave(nextPhase < 0.5f ? nextPhase : nextPhase - 1.0f);
                older_ = amWave(phase_);
                phase_ += 64.0f * frequency_;
                while (phase_ >= 0.5f)
                    phase_ -= 1.0f;
            }
            const float carrier = previous_ * amCoefficient_ - older_;
            older_ = previous_;
            previous_ = carrier;
            blockPosition_ = (blockPosition_ + 1) & 63;
            return (input * (carrier + dryBias_)) * outputGain_;
        }
        case FilterMode::bypass:
            return input;
        }
        return input;
    }

    double responseMagnitude(double frequencyHz) const {
        const auto omega = 2.0 * pi_ * frequencyHz / sampleRate_;
        const auto z = std::polar(1.0,-omega);
        if (mode_ == FilterMode::lowPass || mode_ == FilterMode::bandPass) {
            const auto numerator = mode_ == FilterMode::lowPass ? std::complex{1.0,0.0} : 1.0-z;
            return std::abs(double(inputGain_)*numerator/(1.0-double(a_)*z-double(b_)*z*z));
        }
        if (mode_ == FilterMode::combPositive || mode_ == FilterMode::combNegative) {
            const double samples = delayQ15_/32768.0;
            const double whole = std::floor(samples), fraction = samples-whole;
            const double polarity = mode_ == FilterMode::combPositive ? 1.0 : -1.0;
            const auto delay = polarity * std::polar(1.0,-omega*whole) * ((1.0-fraction)+fraction*z);
            return std::abs(double(outputGain_)*(1.0+delay/(1.0-double(feedback_)*delay)));
        }
        return 1.0;
    }

private:
    void setMode(FilterMode mode) {
        if (mode == mode_)
            return;
        reset();
        cutoffRow_ = resonanceRow_ = -1;
        mode_ = mode;
    }

    static constexpr double pi_ = 3.1415927410125732;
    static constexpr double cutoffBaseHz_ = 261.6255653005986;
    struct PoleRow { float a = 0.0f; float b = 0.0f; float gain = 0.0f; };

    static int bucket(float normalized, int steps) {
        return static_cast<int>(std::clamp(normalized, 0.0f, 1.0f) * static_cast<float>(steps) + 0.49998998641967773f);
    }

    static float interpolate(float first, float second, float fraction) {
        return first + (second - first) * fraction;
    }

    static float amCoefficient(float frequency) {
        const float center = frequency - 0.25f;
        const float square = center * center;
        return ((((142.55165100097656f * square - 162.73692321777344f) * square +
                 82.67579650878906f) * square) - 12.566337585449219f) * center;
    }

    static float amWave(float phase) {
        const float square = phase * phase;
        return (((52.901573181152344f * square - 85.04795837402344f) * square +
                 64.88814544677734f) * square - 19.727195739746094f) * square + 0.9996777176856995f;
    }

    static double octave(int row) { return row / 24.0 - 3.0; }
    double rawFrequency(int row) const { return (cutoffBaseHz_ * std::exp2(octave(row))) / sampleRate_; }
    double limitedFrequency(int row) const { return std::min(rawFrequency(row), 0.4000000059604645); }

    float delayRow(int row) const {
        const double delay = std::clamp(std::floor(32768.0 / rawFrequency(row) + 0.5), 32768.0, 134217727.0);
        return static_cast<float>(delay);
    }

    PoleRow makePoleRow(int row, int resonanceRow) const {
        const double r = resonanceRow / 31.0;
        const double raw = rawFrequency(row);
        const double frequency = std::min(raw, 0.4000000059604645);
        const double quality = std::max(0.5, std::exp2((1.0 - std::exp(2.0 * (raw - 2.0 / 3.0))) * 12.0 * r - 1.0));
        const double angle = frequency * pi_;
        const double a = (std::cos(2.0 * angle) * 2.0) * std::exp(-angle / quality);
        const double b = -std::exp(-2.0 * angle / quality);
        const double scale = std::exp((14.0 - std::clamp(octave(row), -4.0, 6.0)) *
                                      (0.028782313675 - std::max(r, 0.25) * 0.1151292547));
        const double dcDifference = (1.0 - a) - b;
        const double gain = mode_ == FilterMode::lowPass
            ? dcDifference * scale
            : std::cos(angle) * std::sqrt(dcDifference) * (scale * 2.0);
        return {static_cast<float>(a), static_cast<float>(b), static_cast<float>(gain)};
    }

    void movePoleHistory(int oldRow, int newRow) {
        const double oldFrequency = limitedFrequency(oldRow);
        const double newFrequency = limitedFrequency(newRow);
        if (mode_ == FilterMode::lowPass) {
            const double oldAngle = (2.0 * pi_) * oldFrequency;
            const double newAngle = (2.0 * pi_) * newFrequency;
            const float oldCosine = static_cast<float>(std::cos(oldAngle));
            const float newCosine = static_cast<float>(std::cos(newAngle));
            const float newSine = static_cast<float>(std::sin(newAngle));
            const float inverseOldSine = static_cast<float>(1.0 / std::sin(oldAngle));
            older_ = ((older_ - previous_ * oldCosine) * newSine) * inverseOldSine + previous_ * newCosine;
        } else {
            const float oldTangent = static_cast<float>(std::tan(pi_ * oldFrequency));
            const float inverseNewTangent = static_cast<float>(1.0 / std::tan(pi_ * newFrequency));
            const float total = ((older_ + previous_) * oldTangent) * inverseNewTangent;
            previous_ = ((total + previous_) - older_) * 0.5f;
            older_ = total - previous_;
        }
    }

    double sampleRate_ = 48000.0;
    FilterMode mode_ = FilterMode::bypass;
    std::array<float, 4096> delayLine_ {};
    int cutoffRow_ = -1;
    int resonanceRow_ = -1;
    int writePosition_ = 0;
    int delayQ15_ = 32768;
    int blockPosition_ = 0;
    int combStart_ = -1;
    int combDelay_ = 32768;
    int combIncrement_ = 0;
    float fraction_ = 0.0f;
    float previous_ = 0.0f;
    float older_ = 0.0f;
    float phase_ = 0.0f;
    float amCoefficient_ = 0.0f;
    float a_ = 0.0f;
    float b_ = 0.0f;
    float inputGain_ = 1.0f;
    float outputGain_ = 1.0f;
    float frequency_ = 0.0f;
    float frequencyStart_ = 0.0f;
    float frequencyEnd_ = 0.0f;
    float delayStart_ = 32768.0f;
    float delayEnd_ = 32768.0f;
    float feedback_ = 0.0f;
    float combTailDecay_ = 0.0f;
    float combTail_ = 0.0f;
    bool combHasInput_ = false;
    float dryBias_ = 0.0f;
    PoleRow poleStart_ {};
    PoleRow poleEnd_ {};
};

class RhythmShaper {
public:
    void reset(std::uint32_t seed = 0x12481248u) {
        seed_ = seed;
        phase_ = 0;
        position_ = 0;
    }

    void set(ShapeMode mode, float amount) {
        const int index = static_cast<int>(std::clamp(amount, 0.0f, 1.0f) * 255.0f + 0.49998998641967773f);
        if (mode == mode_ && index == index_)
            return;
        mode_ = mode;
        index_ = index;
        const double i = index;
        switch (mode) {
        case ShapeMode::sine: {
            const double drive = std::exp(0.016309345424939888 * i - 2.772588722239781);
            const double argument = drive * 12.566370964050293;
            inputGain_ = static_cast<float>(drive);
            outputGain_ = static_cast<float>(std::sqrt(2.0 / (3.0 - 3.0 * std::sin(argument) / argument)));
            break;
        }
        case ShapeMode::saturate: {
            const double drive = std::exp((0.18823529411764706 * i - 12.0) * 0.1151292547);
            const double energy = ((13.5 * drive + 15.0) / ((drive + 1.0) * (drive + 2.0))) -
                                  ((24.0 * std::log(1.0 + drive * 0.5) + 3.0 * std::log(1.0 + drive)) / drive) + 7.5;
            inputGain_ = static_cast<float>(drive);
            outputGain_ = static_cast<float>(std::sqrt(1.0 / energy));
            break;
        }
        case ShapeMode::clip: {
            const double drive = std::exp(0.18823529411764706 * i * 0.1151292547);
            inputGain_ = static_cast<float>(drive);
            outputGain_ = static_cast<float>(std::sqrt(drive / (3.0 * drive - 2.0)));
            break;
        }
        case ShapeMode::quantize: {
            const double quantum = std::exp2(6.0 + 0.03529411764705882 * i);
            const double steps = 32768.0 / quantum;
            inputGain_ = static_cast<float>(steps);
            outputGain_ = static_cast<float>(std::sqrt((2.0 * steps * steps) /
                                                      ((2.0 * steps + 1.0) * (steps + 1.0))) * quantum / 32768.0);
            break;
        }
        case ShapeMode::noise: {
            const double mix = std::exp(0.01896246548 * i - 4.8354286974);
            noiseBias_ = static_cast<float>(std::max(1.0e-8, 1.0 / mix - 1.0));
            outputGain_ = static_cast<float>(mix * std::sqrt(3.0 / (4.0 * mix * mix - 6.0 * mix + 3.0)));
            break;
        }
        case ShapeMode::bypass:
            break;
        }
    }

    bool isBypassed() const { return mode_ == ShapeMode::bypass; }
    bool isClipOrSaturate() const { return mode_ == ShapeMode::clip || mode_ == ShapeMode::saturate; }
    float driveGain() const { return inputGain_; }
    float outputGain() const { return outputGain_; }

    float shapeDriven(float sample) const {
        if (mode_ == ShapeMode::clip)
            return std::clamp(sample, -1.0f, 1.0f);
        const float complement = 1.0f - sample;
        return sample < 0.0f ? sample / complement : (sample + sample) / (3.0f - complement);
    }

    float process(float sample) {
        switch (mode_) {
        case ShapeMode::sine: {
            float phase = std::abs(sample * inputGain_ - 0.25f);
            if (phase > 100.0f)
                phase = 0.0f;
            else if (phase > 0.5f)
                phase -= std::ceil(phase - 0.5f);
            const float square = phase * phase;
            const float wave = ((61.571754455566406f - 61.0011100769043f * square) * square -
                                19.58936882019043f) * square + 0.9989710450172424f;
            return outputGain_ * wave;
        }
        case ShapeMode::saturate:
        case ShapeMode::clip:
            return outputGain_ * shapeDriven(inputGain_ * sample);
        case ShapeMode::quantize: {
            const float value = inputGain_ * sample;
            const float wave = std::trunc(value + std::copysign(0.9990000128746033f, value)) + 1.0e-8f;
            return outputGain_ * wave;
        }
        case ShapeMode::noise: {
            const std::uint32_t withinGroup = position_ & 3u;
            if (withinGroup == 0)
                phase_ += seed_;
            const float noise = noiseTable_[(phase_ >> 22) + withinGroup];
            if (++position_ == 64) {
                seed_ = nextSeed(seed_);
                phase_ = 0;
                position_ = 0;
            }
            return outputGain_ * (sample * (noise + noiseBias_));
        }
        case ShapeMode::bypass:
            return sample;
        }
        return sample;
    }

private:
    static constexpr std::uint32_t nextSeed(std::uint32_t seed) {
        return std::rotl(seed * 0x569cf9f3u - 0x06dc3e2fu, 1);
    }

    static constexpr std::array<float, 1028> makeNoiseTable() {
        std::array<float, 1028> result {};
        std::uint32_t seed = 0x12481248u;
        for (float& sample : result) {
            for (int iteration = 0; iteration < 32; ++iteration)
                seed = nextSeed(seed);
            sample = static_cast<float>(seed) * 0x1p-31f - 1.0f;
            if (sample > -1.0e-8f && sample < 1.0e-8f)
                sample = 0.0f;
        }
        return result;
    }

    static const std::array<float, 1028> noiseTable_;
    ShapeMode mode_ = ShapeMode::bypass;
    int index_ = -1;
    float inputGain_ = 1.0f;
    float outputGain_ = 1.0f;
    float noiseBias_ = 0.0f;
    std::uint32_t seed_ = 0x12481248u;
    std::uint32_t phase_ = 0;
    std::uint32_t position_ = 0;
};

inline constexpr std::array<float, 1028> RhythmShaper::noiseTable_ = RhythmShaper::makeNoiseTable();

} // namespace relay
