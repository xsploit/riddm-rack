#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

namespace rv7000_reference {

class Plate {
public:
    struct Controls {
        float decay = 0.0f;
        float highDamp = 0.0f;
        int highEq = 0;
        int lowDamp = 0;
        int predelay = 0;
    };

    void prepare(unsigned sampleRate, const Controls& controls, std::uint32_t seed = 0)
    {
        rate = static_cast<float>(sampleRate);
        std::array<int, 12> lengths{};
        for (const auto& plan : bufferPlans) {
            for (int i = 0; i < 6; ++i)
                lengths[i] = std::max(lengths[i], 21 - int(plan[i] * -0.9287981987f * rate));
            for (int i = 6; i < 10; ++i)
                lengths[i] = std::max(lengths[i], int(plan[i] * 0.3715192676f * rate));
            for (int side = 0; side < 2; ++side) {
                const int base = 10 + side * 6;
                const int delay = int(float(int((plan[base + 3] + plan[base]) * 0.9287981987f * rate))
                                      + rate * 0.25f);
                const float scale = plan[base + 4] * 0.0007058866322f;
                lengths[10 + side] = std::max({lengths[10 + side], int(rate * 0.2875f),
                    delay - int((scale - 0.0007430385449f) * rate),
                    delay + int(((scale - 0.0007058866322f) + 0.0007430385449f) * rate)});
            }
        }
        for (int i = 0; i < 6; ++i)
            lines[i].delay.samples.resize(static_cast<std::size_t>(lengths[i] + 4));
        for (int i = 0; i < 3; ++i)
            diffusers[i].samples.resize(static_cast<std::size_t>(lengths[i + 7] + 4));
        handoff.samples.resize(static_cast<std::size_t>(lengths[6] + 4));
        for (int i = 0; i < 2; ++i)
            pre[i].samples.resize(static_cast<std::size_t>(lengths[10 + i] + 4));
        reset(controls, seed);
    }

    // The delay memories must already have been sized by prepare.
    void reset(const Controls& controls, std::uint32_t seed = 0, float fill = epsilon) noexcept
    {
        for (int i = 0; i < 6; ++i)
            lines[i].clear(seed + 12345U * static_cast<unsigned>(i), fill);
        for (auto& diffuser : diffusers)
            diffuser.clear(fill);
        handoff.clear(fill);
        for (auto& delay : pre)
            delay.clear(fill);
        wetPole.fill(0.0f);
        decay = {};
        highDamp = {};
        highEq = {};
        auto initial = controls;
        initial.decay = initial.highDamp = 0.0f;
        configure(initial);
    }

    void configure(const Controls& controls) noexcept
    {
        const float rateRatio = 44100.0f * (1.0f / rate);
        decay.set(controls.decay * 0.4f + 0.6f);
        highDamp.set(std::min(1.0f, std::exp((-1.0f / (controls.highDamp * 2.0f + 0.2f)) * rateRatio)));
        highEq.set(static_cast<float>(controls.highEq) * -0.007874015718698502f);
        highEqPole = std::min(1.0f, std::exp(rateRatio * -0.14f));
        lowDamp = std::exp((std::exp(static_cast<float>(controls.lowDamp) * 0.030803149566054344f)
            * -125.66371154785156f) * (1.0f / rate));
        for (int i = 0; i < 6; ++i) {
            auto& line = lines[i];
            line.seed = line.seed * 0x0bb38435U + 0x3619636bU;
            line.target = static_cast<float>(std::bit_cast<std::int32_t>(line.seed)) * 7.450580596923828e-09f
                + line.target * 0.9f;
            line.length = 512 * int((2.5f * tapTimes[i]) * rate);
        }
        for (int i = 0; i < 3; ++i)
            diffusers[i].last = int(diffuserTimes[i] * rate);
        handoff.last = int(0.0059443083591759205f * rate);
        const auto predelay = static_cast<float>(std::clamp(controls.predelay, 0, 127));
        for (auto& delayLine : pre)
            delayLine.last = std::max(1, int((predelay * 0.0019685039296746254f + 0.001f) * rate)) - 1;
    }

    void snapControls() noexcept
    {
        decay.value = decay.target;
        highDamp.value = highDamp.target;
        highEq.value = highEq.target;
    }

    void resetAudioHistory() noexcept
    {
        // The rack snaps the filter history and preserves the delay writes.
        for (auto& line : lines)
            line.high = line.low = 0.0f;
    }

    void processBlock(const float* inputL, const float* inputR, float* outputL, float* outputR) noexcept
    {
        for (auto& line : lines)
            line.begin();
        const float damping = highDamp.advance();
        const float repeat = decay.advance();
        const float cross = (1.0f - damping) * repeat;
        const float send = repeat * -0.6666659712791443f;
        const float eq = highEq.advance();
        const float wetDirect = (1.0f - eq) * 0.2f;
        const float wetLow = ((1.0f - highEqPole) * eq) * 0.2f;
        for (int i = 0; i < 64; i += 4) {
            std::array<std::array<float, 4>, 6> taps{};
            for (int line = 0; line < 6; ++line) {
                for (float& tap : taps[line])
                    tap = lines[line].read(damping, lowDamp);
            }
            const auto preL = pre[0].readFour();
            const auto preR = pre[1].readFour();
            for (int k = 0; k < 4; ++k) {
                const float left = ((taps[1][k] + taps[0][k]) + taps[2][k]) * cross;
                const float right = ((taps[4][k] + taps[3][k]) + taps[5][k]) * cross;
                wetPole[0] = wetPole[0] * highEqPole + left * wetLow;
                wetPole[1] = wetPole[1] * highEqPole + right * wetLow;
                outputL[i + k] = left * wetDirect + wetPole[0];
                outputR[i + k] = right * wetDirect + wetPole[1];

                pre[0].exchange(inputL[i + k]);
                pre[1].exchange(inputR[i + k]);
                float input = preL[k] + preR[k];
                for (auto& diffuser : diffusers) {
                    const float delayed = diffuser.samples[diffuser.position];
                    const float write = input - delayed * -0.65f;
                    diffuser.exchange(write);
                    input = write * -0.65f + delayed;
                }
                const float leftDrive = right * send + input;
                const float rightDrive = left * send + handoff.exchange(input);
                for (int line = 0; line < 3; ++line) {
                    lines[line].delay.write(taps[line + 3][k] * cross + leftDrive);
                    lines[line + 3].delay.write(taps[line][k] * cross + rightDrive);
                }
            }
        }
    }

private:
    static constexpr float epsilon = 1.0e-8f;
    static constexpr std::array<float, 6> tapTimes{
        0.01913732849061489f, 0.029599683359265327f, 0.036131735891103745f,
        0.01564987748861313f, 0.02522652968764305f, 0.029599683359265327f};
    static constexpr std::array<float, 3> diffuserTimes{
        0.007404378615319729f, 0.004684858024120331f, 0.013456427492201328f};

    // The delay storage is sized for the largest tap layout in the shared bank.
    static constexpr float bufferPlans[4][21] = {
        {0.051511f, .079672f, .097254f, .042124f, .067901f, .079672f, .016f,
         .01993f, .01261f, .03622f, .018957f, .764f, 1.f, .026851f, 1.f, .468953f,
         .026052f, .402f, .889124f, .044139f, 0.f},
        {.073712f, .051511f, .085483f, .020966f, .050319f, .124223f, .016f,
         .01615f, .02794f, .03718f, .015759f, .402f, .337156f, .02835f, 0.f, 1.f,
         .01426f, .362f, .958069f, .050435f, .85f},
        {.03974f, .067901f, .114836f, .010387f, .11126f, .091294f, .012861f,
         .04f, .03031f, .02206f, .041741f, .764f, 1.f, .020556f, .457f, .537292f,
         .01506f, .15f, .857483f, .05673f, .087f},
        {.030353f, .070285f, .098446f, .013963f, .049127f, .113644f, .002432f,
         .01873f, .02347f, .01684f, .021355f, .417f, .468953f, .040242f, 1.f, .687589f,
         .01506f, .654f, .404787f, .07092f, 0.f},
    };

    struct Slew {
        float value = epsilon;
        float target = epsilon;
        float smooth = epsilon;

        void set(float next) noexcept
        {
            if (next == target)
                return;
            target = next;
            smooth = std::clamp(1.0f - (std::abs(value - target) * 0.4f) / 2.0f, 0.75f, 0.9999f);
        }

        float advance() noexcept
        {
            if (value != target) {
                value = (1.0f - smooth) * target + smooth * value;
                if (std::abs(value - target) < 2.0e-5f)
                    value = target;
            }
            return value;
        }
    };

    struct Delay {
        std::vector<float> samples;
        int position = 0;
        int last = 0;

        void clear(float fill) noexcept
        {
            std::fill(samples.begin(), samples.end(), fill);
            position = 0;
        }

        float exchange(float value) noexcept
        {
            const float result = samples[position];
            samples[position] = value;
            if (++position > last)
                position = 0;
            return result;
        }

        std::array<float, 4> readFour() const noexcept
        {
            // A shorter automated span retains the old write cursor for the first read.
            const int length = last + 1;
            int read = position - length;
            if (read < 0)
                read += length;
            std::array<float, 4> result;
            for (float& sample : result) {
                sample = samples[read];
                if (++read > last)
                    read = 0;
            }
            return result;
        }

        void write(float value) noexcept
        {
            samples[position] = value;
            if (++position == static_cast<int>(samples.size())) {
                samples[0] = value;
                position = 1;
            }
        }
    };

    struct ModulatedDelay {
        Delay delay;
        std::uint32_t seed = 0;
        float target = 0.0f;
        float modulation = 0.0f;
        float low = 0.0f;
        float high = 0.0f;
        int length = 0;
        int readPosition = 0;
        int advance = 0;
        int wrapAt = 0;

        void clear(std::uint32_t initialSeed, float fill) noexcept
        {
            delay.clear(fill);
            seed = initialSeed;
            target = modulation = low = high = 0.0f;
            length = readPosition = advance = wrapAt = 0;
        }

        void begin() noexcept
        {
            const int oldTap = std::max(2048, int(modulation) * 64 + length);
            modulation = target * 0.1f + modulation * 0.9f;
            const int newTap = std::max(2048, int(modulation) * 64 + length);
            const int period = (static_cast<int>(delay.samples.size()) - 1) * 512;
            readPosition = 512 * delay.position - oldTap;
            if (readPosition < 0)
                readPosition += period;
            else if (readPosition >= period)
                readPosition -= period;
            advance = 512 + (oldTap - newTap) / 64;
            wrapAt = period - 1;
        }

        float read(float damping, float lowDamp) noexcept
        {
            const int index = readPosition >> 9;
            const float fraction = float(readPosition & 510) * (1.0f / 512.0f);
            const float tap = delay.samples[index + 1] * fraction + delay.samples[index] * (1.0f - fraction);
            readPosition += advance;
            if (readPosition > wrapAt)
                readPosition -= wrapAt;
            low = low * lowDamp + tap * (1.0f - lowDamp);
            high = high * damping + (tap - low);
            return high;
        }
    };

    float rate = 44100.0f;
    Slew decay;
    Slew highDamp;
    Slew highEq;
    float lowDamp = 0.0f;
    float highEqPole = 0.0f;
    std::array<float, 2> wetPole{};
    std::array<ModulatedDelay, 6> lines;
    std::array<Delay, 3> diffusers;
    Delay handoff;
    std::array<Delay, 2> pre;
};

} // namespace rv7000_reference
