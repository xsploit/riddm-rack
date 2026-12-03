#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace rv7_reference {

struct Controls {
    int size = -56;
    int damping = -61;
    int decay = 40;
    int mix = 4;
    int algorithm = 0;

    bool operator==(const Controls& other) const
    {
        return size == other.size && damping == other.damping && decay == other.decay
            && mix == other.mix && algorithm == other.algorithm;
    }
};

class Hall {
public:
    void prepare(int sampleRate)
    {
        sampleRate_ = sampleRate;
        maxDelay_ = std::max(5, static_cast<int>(sampleRate * 0.14));
        for (auto& line : lines)
            line.samples.resize(static_cast<std::size_t>(maxDelay_));
        reset();
        coldStart_ = true;
    }

    void reset()
    {
        configured_ = false;
        coldStart_ = false;
        rackActivity_ = RackActivity::asleep;
        rackTailLine_ = 0;
    }

    void configure(const Controls& controls)
    {
        if (configured_ && controls_ == controls)
            return;
        if (!configured_ || controls.size != controls_.size || controls.algorithm != controls_.algorithm) {
            configuration = &configurations[static_cast<std::size_t>(std::clamp(controls.algorithm, 0, 9))];
            configureSize(controls.size);
        }
        controls_ = controls;
        configured_ = true;
        const float dampingBase = configuration->damping;
        const float dampingKnob = static_cast<float>(controls.damping) * 0.015748031437397003f;
        const float mappedDamping = dampingKnob > 0.0f
            ? (1.0f - dampingBase) * dampingKnob + dampingBase : dampingBase * (1.0f + dampingKnob);
        damping = mappedDamping + initialValue;
        feedback = -0.6f - damping * 0.4f;

        const float decayKnob = static_cast<float>(controls.decay);
        const bool useComb = configuration->topology < 2;
        const float feedbackSlope = useComb ? 0.0022047243546694517f : 0.003937007859349251f;
        const int feedbackIndex = static_cast<int>(
            1023.0f * (1.0f - decayKnob * feedbackSlope));
        const int inputIndex = static_cast<int>(
            1023.0f * (0.88f - decayKnob * 0.0015748031437397003f));
        feedbackPole = decayTable(sampleRate_, feedbackIndex);
        if (useComb)
            feedbackPole = 1.0f - feedbackPole;
        inputPole = decayTable(sampleRate_, inputIndex);
        inputGain = (1.0f - inputPole) * 0.3f;
        wetGain = static_cast<float>(std::clamp(controls.mix, 0, 127)) * 0.007874015718698502f;
        dryGain = 1.0f - wetGain;
    }

    std::pair<float, float> wet(float mono)
    {
        switch (configuration->topology) {
        case 1: return wetHall2(mono);
        case 2: return wetEcho(mono);
        case 3: return wetLargeHall(mono);
        case 4: return wetRoom(mono);
        case 5: return wetGated(mono);
        default: return wetHall(mono);
        }
    }

    std::pair<float, float> process(float left, float right)
    {
        const auto [wetLeft, wetRight] = wet(left + right);
        return {dryGain * left + wetGain * wetLeft, dryGain * right + wetGain * wetRight};
    }

    std::pair<float, float> processMono(float mono)
    {
        const auto [wetLeft, wetRight] = wet(mono);
        const float dry = dryGain * mono;
        return {dry + wetGain * wetLeft, dry + wetGain * wetRight};
    }

    bool updateRackActivity(bool inputActive, bool controlPoll)
    {
        if (controlPoll && rackActivity_ == RackActivity::rendering) {
            if (sparseRackTailQuiet()) rackActivity_ = RackActivity::checkingTail;
        } else if (controlPoll && rackActivity_ == RackActivity::checkingTail) {
            if (rackTailLine_ == lines.size()) rackActivity_ = RackActivity::asleep;
            else if (rackTailLineQuiet(rackTailLine_)) ++rackTailLine_;
            else {
                rackActivity_ = RackActivity::rendering;
                rackTailLine_ = 0;
            }
        }
        if (inputActive && rackActivity_ != RackActivity::rendering) {
            rackActivity_ = RackActivity::rendering;
            rackTailLine_ = 0;
        }
        return rackActivity_ != RackActivity::asleep;
    }

private:
    enum class RackActivity { asleep, rendering, checkingTail };

    // Scan eight fixed positions per ring before starting the full tail check.
    bool sparseRackTailQuiet() const
    {
        for (const auto& line : lines) {
            const auto lastIndex = line.length - 1;
            if (lastIndex <= 8) continue;
            const auto stride = lastIndex / 8;
            for (std::size_t tap = 0; tap < 8; ++tap)
                if (std::abs(line.samples[tap * stride]) > 2.5e-5f) return false;
        }
        return true;
    }

    // The native control poll scans one complete ring, excluding its last slot.
    bool rackTailLineQuiet(std::size_t index) const
    {
        const auto& line = lines[index];
        return std::none_of(line.samples.begin(),line.samples.begin()+line.length-1,
                            [](float sample) { return std::abs(sample) > 5.e-5f; });
    }

    void configureSize(int rawSize)
    {
        const float sizeBase = configuration->size;
        const float sizeKnob = static_cast<float>(rawSize) * 0.015590551309287548f;
        const float size = sizeKnob > 0.0f
            ? (1.0f - sizeBase) * sizeKnob + sizeBase : sizeBase * (1.0f + sizeKnob);
        for (std::size_t index = 0; index < lines.size(); ++index) {
            const float tap = (static_cast<float>(maxDelay_) * configuration->time[index]) * size;
            const int lastIndex = std::clamp(static_cast<int>(tap), 4, maxDelay_ - 1);
            auto& line = lines[index];
            line.length = static_cast<std::size_t>(lastIndex + 1);
            std::fill_n(line.samples.begin(), line.length, initialValue);
            line.position = 0;
            line.pole = 0.0f;
        }
        inputMemory = coldStart_ ? initialValue : 0.0f;
        coldStart_ = false;
        lateFeedback.fill(0.0f);
        phase = 0;
    }

    std::pair<float, float> wetHall(float mono)
    {
        inputMemory = inputGain * mono + inputPole * inputMemory;
        float diffused = inputMemory;
        for (std::size_t index = 0; index < 4; ++index)
            diffused = allpass(index, diffused, configuration->gain[0]);
        const auto left = comb(4, diffused) + comb(5, diffused);
        const auto right = comb(8, diffused) + comb(9, diffused);
        return {(left + comb(6, diffused)) + comb(7, diffused),
                (right + comb(10, diffused)) + comb(11, diffused)};
    }

    static constexpr float initialValue = 1.0e-8f;

    struct Configuration {
        int topology;
        float size;
        float damping;
        std::array<float, 12> time;
        std::array<float, 12> gain;
    };

    inline static constexpr std::array<Configuration, 10> configurations {{
        {0, 0.6f, 0.65f, {0.1819f, 0.2159f, 0.2992f, 0.3389f, 0.9999f, 0.9558f,
                          0.9136f, 0.838f, 0.9818f, 0.9699f, 0.8956f, 0.8493f}, {-0.7f}},
        {3, 0.8f, 0.7f, {0.0993f, 0.0591f, 0.3336f, 0.4027f, 0.5383f, 0.368f,
                         0.3014f, 0.6897f, 0.3829f}, {-0.6f, 0.6f, -0.6f, -0.4f,
                                                        -0.4f, -0.3f, -0.4f, -0.35f}},
        {1, 0.55f, 0.7f, {0.9818f, 0.9699f, 0.8956f, 0.8493f, 0.2489f, 0.1468f,
                           0.3999f, 0.1973f, 0.2219f, 0.1919f, 0.3159f}, {-0.7f}},
        {4, 0.75f, 0.45f, {0.0282f, 0.0401f, 0.1082f, 0.2852f, 0.1685f, 0.3039f,
                            0.2759f, 0.2238f, 0.4869f}, {0.7f, -0.7f, -0.4f, -0.3f,
                                                           -0.4f, 0.3f, -0.3f, -0.3f}},
        {0, 0.29f, 0.5f, {0.1619f, 0.2159f, 0.2992f, 0.3789f, 0.9999f, 0.9558f,
                          0.9136f, 0.838f, 0.9818f, 0.9699f, 0.8956f, 0.8493f}, {0.65f}},
        {0, 0.19f, 0.4f, {0.1919f, 0.2159f, 0.2992f, 0.3289f, 0.9999f, 0.9558f,
                          0.9136f, 0.838f, 0.9818f, 0.9699f, 0.8956f, 0.8493f}, {0.55f}},
        {5, 0.5f, 0.0f, {0.935f, 0.5439f, 0.285f, 0.1799f, 0.1711f, 0.1213f,
                         0.094f, 0.0422f, 0.0843f, 0.0444f, 0.1132f, 0.0344f},
                        {-0.2f, 0.3f, 0.35f, 0.4f, 0.5f, 0.55f, 0.6f, 0.0f, 0.65f, -0.65f, 0.65f, 0.65f}},
        {2, 0.99f, 0.65f, {0.6863f, 0.9999f, 0.4323f, 0.7149f}, {0.5f, 0.45f, 0.5f}},
        {2, 0.8f, 0.55f, {0.9999f, 0.01f, 0.9999f, 0.2967f}, {initialValue, initialValue, 0.1f}},
        {4, 0.75f, 0.6f, {0.0385f, 0.0221f, 0.0238f, 0.0724f, 0.0891f, 0.1574f,
                           0.1025f, 0.9999f, 0.9999f}, {0.4f, -0.4f, 0.4f, -0.3f,
                                                          -0.2f, 0.2f, -0.2f, -0.2f}},
    }};

    struct DelayLine {
        std::vector<float> samples;
        std::size_t position = 0;
        std::size_t length = 0;
        float pole = 0.0f;

        float current() const { return samples[position]; }
        void push(float value)
        {
            samples[position] = value;
            ++position;
            if (position == length)
                position = 0;
        }
    };

    static float decayTable(int rate, int index)
    {
        const float scale = static_cast<float>(
            static_cast<double>(17640.0f / static_cast<float>(rate)) * 0.0006196537876912596);
        const float value = static_cast<float>(
            std::pow(1.007246412223704, std::clamp(index, 0, 1023)) * static_cast<double>(scale));
        const float exponent = -6.2831854820251465f * value;
        return static_cast<float>(std::exp(static_cast<double>(exponent)));
    }

    float allpass(std::size_t index, float sample, float gain)
    {
        auto& line = lines[index];
        const float old = line.current();
        const float write = sample - old * gain;
        line.push(write);
        return write * gain + old;
    }

    float delay(std::size_t index, float sample)
    {
        auto& line = lines[index];
        const float old = line.current();
        line.push(sample);
        return old;
    }

    std::pair<float, float> wetLargeHall(float mono)
    {
        const auto& gain = configuration->gain;
        float signal = allpass(0, mono + lateFeedback[phase] * damping, gain[0]);
        inputMemory = (1.0f - feedbackPole) * signal + feedbackPole * inputMemory;
        signal = allpass(1, inputMemory, gain[1]);
        signal = allpass(2, signal, gain[2]);

        const float firstDelayed = allpass(3, lines[4].current(), gain[3]);
        const float firstWrite = signal - firstDelayed * gain[4];
        lines[4].push(firstWrite);
        const float firstOutput = firstWrite * gain[4] + firstDelayed;
        return wetRoomTail(firstOutput, 0.6f, 0.8f);
    }

    std::pair<float, float> wetRoom(float mono)
    {
        const auto& gain = configuration->gain;
        inputMemory = (lateFeedback[phase] * damping + mono) * (1.0f - feedbackPole)
            + inputMemory * feedbackPole;
        float early = lines[3].current();
        for (std::size_t index = 0; index < 3; ++index)
            early = allpass(index, early, gain[index]);
        const float write = inputMemory - early * gain[3];
        lines[3].push(write);
        lines[4].push(early - lines[4].current() * gain[4]);
        const float signal = write * gain[3] + early;
        return wetRoomTail(signal, 0.4f, 0.7f);
    }

    std::pair<float, float> wetRoomTail(float sample, float earlyGain, float lateGain)
    {
        const auto& gain = configuration->gain;
        const float secondDelayed = lines[7].current();
        const float left = allpass(6, allpass(5, secondDelayed, gain[5]), gain[6]);
        const float secondWrite = sample - left * gain[7];
        lines[7].push(secondWrite);
        const float late = delay(8, secondWrite * gain[7] + left);
        lateFeedback[phase] = late;
        phase = (phase + 1) % lateFeedback.size();
        return {left, late * lateGain + secondDelayed * earlyGain};
    }

    std::pair<float, float> wetEcho(float mono)
    {
        const auto& gain = configuration->gain;
        inputMemory = (lateFeedback[phase] * damping + mono) * (1.0f - feedbackPole)
            + inputMemory * feedbackPole;
        const float early = allpass(0, inputMemory, gain[0]);
        const float left = allpass(1, early, gain[1]);
        const float right = allpass(2, early, gain[2]);
        lateFeedback[phase] = delay(3, right);
        phase = (phase + 1) % lateFeedback.size();
        return {left, right};
    }

    std::pair<float, float> wetHall2(float mono)
    {
        const float input = mono * 0.3f;
        float early = ((comb(0, input) + comb(1, input)) + comb(2, input)) + comb(3, input);
        const float gain = configuration->gain[0];
        early = allpass(5, allpass(4, early + input, gain), gain);
        const float delayed = delay(6, early);
        return {allpass(8, allpass(7, delayed, gain), gain),
                allpass(10, allpass(9, early, gain), gain)};
    }

    std::pair<float, float> wetGated(float mono)
    {
        const auto& gain = configuration->gain;
        inputMemory = (1.0f - inputPole) * mono + inputPole * inputMemory;
        float early = inputMemory;
        for (std::size_t index = 0; index < 7; ++index)
            early = allpass(index, early, gain[index]);
        const float delayed = delay(7, early);
        return {allpass(9, allpass(8, delayed, gain[8]), gain[9]),
                allpass(11, allpass(10, delayed, gain[10]), gain[11])};
    }

    float comb(std::size_t index, float sample)
    {
        auto& line = lines[index];
        const float output = line.pole * feedbackPole;
        const float old = line.current();
        line.pole = (line.pole + old) - output;
        line.push(output * feedback + sample);
        return output;
    }

    std::array<DelayLine, 12> lines;
    Controls controls_ {};
    bool configured_ = false;
    bool coldStart_ = false;
    RackActivity rackActivity_ = RackActivity::asleep;
    std::size_t rackTailLine_ = 0;
    int sampleRate_ = 44100;
    int maxDelay_ = 0;
    std::array<float, 4> lateFeedback {};
    std::size_t phase = 0;
    const Configuration* configuration = &configurations[0];
    float inputMemory = initialValue;
    float inputPole = 0.0f;
    float inputGain = 0.0f;
    float damping = 0.0f;
    float feedback = 0.0f;
    float feedbackPole = 0.0f;
    float wetGain = 0.0f;
    float dryGain = 1.0f;
};

}
