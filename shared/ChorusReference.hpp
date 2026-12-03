#pragma once

#include "PhaserRackClock.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>

namespace relay {

// Two-channel short delay with a six-tap fractional read and fixed 64-frame blocks.
class ChorusReference {
public:
    static constexpr int blockSize = 64;
    static constexpr int ticksPerQuarter = 15360;

    struct Parameters {
        int delay = 78;
        int feedback = -42;
        int rate = 82;
        int modulation = 2;
        bool send = true;
        bool sync = true;
    };

    void prepare(float sampleRate) noexcept {
        sampleRate_ = sampleRate;
        resetAudio();
        phase_ = 0;
        lfo_ = 0.0f;
        delay_ = {1e-8f, 1e-8f, 1e-8f};
        feedback_ = delay_;
        (void)coefficients();
        configure(parameters_);
    }

    // Delay CV is normalized to the delay knob. Rate CV is normalized to the LFO rate knob.
    void configure(Parameters parameters, float delayCv = 0.f, float rateCv = 0.f) noexcept {
        parameters.delay = std::clamp(parameters.delay, 0, 127);
        parameters.feedback = std::clamp(parameters.feedback, -64, 63);
        parameters.rate = std::clamp(parameters.rate, 0, 127);
        parameters.modulation = std::clamp(parameters.modulation, 0, 127);
        parameters_ = parameters;
        const float delayPosition = static_cast<float>(parameters.delay) * 0.007874015718698502f + delayCv;
        const float targetDelay = (delayPosition * 5.12000036239624f + 0.025600001215934753f) * sampleRate_;
        adjustSlew(delay_, targetDelay, 131072.f);
        adjustSlew(feedback_, static_cast<float>(parameters.feedback) * 0.014960629865527153f, 2.f);
        depth_ = static_cast<float>(parameters.modulation) * 0.020157480612397194f * sampleRate_;
        const float ratePosition = static_cast<float>(parameters.rate) * 0.007874015718698502f + rateCv;
        const auto rateIndex = std::clamp(static_cast<int>(ratePosition * 127.f), 0, 127);
        division_ = rateIndex / 8;
        if (!parameters.sync) {
            const double scale = 319586043.92997164 / static_cast<double>(sampleRate_ * 0.015625f);
            freeIncrement_ = static_cast<std::uint32_t>(std::pow(1.0594630943592953, rateIndex) * scale) >> 2;
        }
    }

    void settleControls() noexcept {
        delay_.value = delay_.target;
        feedback_.value = feedback_.target;
    }

    // Pass a null right input for a mono source. A connected right output then
    // reads the input's delay ring with the complementary modulation polarity.
    // A synced transport supplies an absolute tick position at 15360 ticks per quarter note.
    void processBlock(const float* inputLeft, const float* inputRight,
                      float* outputLeft, float* outputRight, std::int64_t transportTick) noexcept {
        advanceMotion(transportTick);
        processAudio(inputLeft,inputRight,outputLeft,outputRight);
    }

private:
    friend class ChorusRackEffect;

    void clearRings() noexcept {
        for (auto& delay : rings_)
            delay.fill(1e-8f);
    }

    void resetAudio() noexcept {
        clearRings();
        delayPosition_.fill(0);
        writePosition_ = 0;
    }

    void advanceMotion(std::int64_t transportTick) noexcept {
        static constexpr std::array<std::uint32_t, 16> divisions {
            17476, 23301, 34952, 39945, 46603, 55924, 69905, 93206,
            139810, 186413, 279620, 372827, 559240, 838860, 1118481, 2236962
        };
        if (parameters_.sync)
            phase_ = static_cast<std::uint32_t>(transportTick) * divisions[division_];
        else
            phase_ += freeIncrement_;
        const auto signedPhase = std::bit_cast<std::int32_t>(phase_);
        const int triangle = signedPhase > 0 ? (0x40000000 - signedPhase) : (0x40000000 + signedPhase);
        lfo_ = (static_cast<float>(triangle) * depth_) * 9.313225884932663e-11f + lfo_ * 0.9f;
    }

    void advanceControls() noexcept {
        stepSlew(delay_, 131072.f);
        stepSlew(feedback_, 2.f);
    }

    void processAudio(const float* inputLeft, const float* inputRight,
                      float* outputLeft, float* outputRight) noexcept {
        advanceControls();

        const bool monoToStereo = inputRight == nullptr && outputRight != nullptr;
        const int targetA = quantize(delay_.value + lfo_);
        const int targetB = monoToStereo ? quantize(delay_.value - lfo_) : targetA;
        const int incrementA = (targetA - delayPosition_[0]) / (blockSize / 2);
        const int incrementB = (targetB - delayPosition_[1]) / (blockSize / 2);
        const bool dry = !parameters_.send;

        for (int i = 0; i < blockSize; i += 2) {
            const int write = writePosition_ + i;
            const int readA = write - (delayPosition_[0] >> 8);
            const int readB = write - (delayPosition_[1] >> 8);
            const auto& coeffA = coefficients()[delayPosition_[0] & 0xff];
            const auto& coeffB = coefficients()[delayPosition_[1] & 0xff];
            const float xL[] { inputLeft[i], inputLeft[i + 1] };
            for (int j = 0; j < 2; ++j) {
                const float yL = readDelay(rings_[0], readA + j, coeffA, j != 0, false);
                rings_[0][write + j] = yL * feedback_.value + xL[j];
                outputLeft[i + j] = dry ? xL[j] + -yL : -yL;
            }

            if (outputRight) {
                for (int j = 0; j < 2; ++j) {
                    const float xR = inputRight ? inputRight[i + j] : xL[j];
                    const auto& ring = monoToStereo ? rings_[0] : rings_[1];
                    const float yR = readDelay(ring, readB + j, coeffB, j != 0, monoToStereo);
                    if (!monoToStereo)
                        rings_[1][write + j] = yR * feedback_.value + xR;
                    outputRight[i + j] = dry ? xR + -yR : -yR;
                }
            }
            delayPosition_[0] += incrementA;
            delayPosition_[1] += incrementB;
        }
        writePosition_ = (writePosition_ + blockSize) & ringMask;
    }

    static constexpr int ringSize = 4096;
    static constexpr int ringMask = ringSize - 1;
    using Ring = std::array<float, ringSize>;
    using Coefficients = std::array<float, 6>;

    struct Slew {
        float value;
        float target;
        float retention;
    };

    static void adjustSlew(Slew& slew, float target, float scale) noexcept {
        if (slew.target == target)
            return;
        slew.target = target;
        const float distance = std::abs(slew.value - target);
        slew.retention = std::clamp(1.f - (distance * 0.4f) / scale, 0.75f, 0.9999f);
    }

    static void stepSlew(Slew& slew, float scale) noexcept {
        if (slew.value == slew.target)
            return;
        const float next = (1.f - slew.retention) * slew.target + slew.retention * slew.value;
        const float limit = scale * 1e-5f;
        slew.value = std::abs(next - slew.target) < limit ? slew.target : next;
    }

    static int quantize(float delay) noexcept {
        return std::clamp(static_cast<int>(delay), 0x800, 0x100000);
    }

    static float readDelay(const Ring& ring, int base, const Coefficients& c,
                           bool odd, bool rightMono) noexcept {
        const float p0 = ring[base & ringMask] * c[5];
        const float p1 = ring[(base + 1) & ringMask] * c[4];
        const float p2 = ring[(base + 2) & ringMask] * c[3];
        const float p3 = ring[(base + 3) & ringMask] * c[2];
        const float p4 = ring[(base + 4) & ringMask] * c[1];
        const float p5 = ring[(base + 5) & ringMask] * c[0];
        if (odd)
            return ((p5 + p4) + p3) + ((p2 + p0) + p1);
        if (rightMono)
            return ((p2 + p1) + p0) + ((p4 + p5) + p3);
        return ((p0 + p2) + p1) + ((p5 + p4) + p3);
    }

    static const std::array<Coefficients, 256>& coefficients() noexcept {
        static const auto table = [] {
            constexpr double pi = static_cast<double>(3.14159265358979323846f);
            constexpr double windowStep = pi / 768.0;
            constexpr double sincStep = pi / 256.0;
            std::array<float, 1536> waveform{};
            waveform[768] = 1.f;
            double windowAngle = pi + windowStep;
            double sincAngle = sincStep;
            for (int index = 769; index < 1536; ++index) {
                const float v = static_cast<float>((0.54 - 0.46 * std::cos(windowAngle)) *
                                                   (std::sin(sincAngle) / sincAngle));
                waveform[index] = v;
                waveform[1536 - index] = v;
                windowAngle += windowStep;
                sincAngle += sincStep;
            }
            std::array<Coefficients, 256> rows{};
            for (int phase = 0; phase < 256; ++phase) {
                double sum = 0.;
                for (int tap = 0; tap < 6; ++tap) {
                    const float v = waveform[phase + (5 - tap) * 256];
                    rows[phase][tap] = v;
                    sum += static_cast<double>(v);
                }
                const float correction = static_cast<float>((1.0 - sum) * (1.0 / 6.0));
                for (float& value : rows[phase])
                    value += correction;
            }
            return rows;
        }();
        return table;
    }

    std::array<Ring, 2> rings_{};
    std::array<int, 2> delayPosition_{};
    int writePosition_ = 0;
    int division_ = 0;
    float sampleRate_ = 48000.f;
    float lfo_ = 0.f;
    float depth_ = 0.f;
    Slew delay_{1e-8f, 1e-8f, 1e-8f};
    Slew feedback_{1e-8f, 1e-8f, 1e-8f};
    std::uint32_t phase_ = 0;
    std::uint32_t freeIncrement_ = 0;
    Parameters parameters_;
};

class ChorusRackEffect {
public:
    using Block = std::array<float, ChorusReference::blockSize>;
    using StereoBlock = std::array<Block, 2>;

    void reset(float sampleRate) noexcept {
        sampleRate_ = sampleRate;
        // Reason's constructor uses 44.1 kHz until the first rack control poll.
        effect_.prepare(44100.f);
        effect_.configure({40,0,40,64,false,false});
        syncTick_ = 0.;
        slice_ = 0;
        started_ = false;
        active_ = false;
        asleep_ = true;
    }

    bool bypassedForSlice(bool enabled) const noexcept {
        return !(started_ ? active_ : enabled);
    }

    bool process(StereoBlock& block, const ChorusReference::Parameters& desired, bool enabled,
                 bool voiceActive, const PhaserTempoFrame& tempo,
                 std::optional<bool> upstreamActivity = {}) noexcept {
        if (!started_) {
            active_ = enabled;
            started_ = true;
        }
        if (effect_.parameters_.sync)
            syncTick_ = tempo.absoluteTick ? static_cast<double>(*tempo.absoluteTick) : syncTick_ + tempo.stationaryStep;
        effect_.advanceMotion(static_cast<std::int64_t>(syncTick_));

        bool inputActive = upstreamActivity.value_or(voiceActive);
        if (!upstreamActivity && !inputActive && (asleep_ || slice_ == 4)) {
            const auto hasSignal = [](const Block& channel) {
                return std::ranges::any_of(channel,[](float sample) { return std::abs(sample) > 1.e-8f; });
            };
            inputActive = hasSignal(block[0]) || hasSignal(block[1]);
        }
        if (inputActive) asleep_ = false;

        const bool outputActive = active_ ? !asleep_ : inputActive;
        if (active_ && !asleep_) {
            // The rack supplies the silence buffer when a connected port is idle.
            if (upstreamActivity && !inputActive)
                for (auto& channel : block) channel.fill(1.e-8f);
            effect_.processAudio(block[0].data(),block[1].data(),block[0].data(),block[1].data());
        } else if (active_) {
            block = {};
        }

        if (slice_ == 4) {
            const auto quiet = [](const Block::value_type sample) { return std::abs(sample) <= 5.e-5f; };
            if (active_ && !asleep_ && !inputActive && std::ranges::all_of(effect_.rings_[0],quiet)
                && std::ranges::all_of(effect_.rings_[1],quiet))
                asleep_ = true;
            if (asleep_)
                effect_.advanceControls();
            effect_.sampleRate_ = sampleRate_;
            effect_.configure(desired);
            // Going On clears the ring samples while retaining the read positions and clock.
            if (enabled && !active_)
                effect_.clearRings();
            active_ = enabled;
        }
        slice_ = (slice_ + 1) % 8;
        return outputActive;
    }

private:
    ChorusReference effect_;
    float sampleRate_ = 44100.f;
    double syncTick_ = 0.;
    int slice_ = 0;
    bool started_ = false;
    bool active_ = false;
    bool asleep_ = true;
};

} // namespace relay
