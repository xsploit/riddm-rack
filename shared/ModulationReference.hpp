#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace modulation_reference {

constexpr double beatPeriods[] = {
    16.0, 12.0, 8.0, 7.0, 6.0, 5.0, 4.0, 3.0,
    2.0, 1.5, 1.0, 0.75, 0.5, 1.0 / 3.0, 0.25, 0.125
};
constexpr float envelopeFloor = 0.00001f;

struct Knot {
    float phase;
    float value;
};

struct Curve {
    const Knot* knots;
    std::size_t size;
    bool linear;
};

struct Lfo {
    float phase = 0.0f;
    std::size_t index = 0;

    void seek(Curve curve, float target, bool oneShot) noexcept {
        index = std::min(index,curve.size - 1);
        const float end = curve.knots[curve.size - 1].phase;
        if (target >= end) {
            if (oneShot) {
                target = end;
            } else {
                target = std::fmod(target, end);
                index = 0;
            }
        }
        phase = target;
        while (index > 0 && phase < curve.knots[index].phase) {
            --index;
        }
        while (index + 1 < curve.size && phase >= curve.knots[index + 1].phase) {
            ++index;
        }
    }

    void changeCurve(Curve curve, bool oneShot) noexcept {
        index = 0;
        seek(curve, phase, oneShot);
    }

    float value(Curve curve) const noexcept {
        const Knot left = curve.knots[index];
        if (!curve.linear || index + 1 == curve.size) {
            return left.value;
        }
        const Knot right = curve.knots[index + 1];
        return left.value + ((phase - left.phase) / (right.phase - left.phase)) *
            (right.value - left.value);
    }
};

inline float freeIncrement(int rate, double sampleRate) noexcept {
    const double hertz = std::pow(10.0, rate * (3.0 / 127.0)) * 0.05;
    return std::max(1.0e-8f, static_cast<float>(64.0 / (sampleRate / hertz)));
}

inline double syncIncrement(int rate, double bpm, double sampleRate) noexcept {
    return (64.0 * bpm / (60.0 * sampleRate)) / beatPeriods[(15 * rate) / 127];
}

inline void advanceFree(Lfo& lfo, Curve curve, int rate, float phaseIncrement,
    bool oneShot) noexcept {
    if (rate > 0) {
        lfo.seek(curve, lfo.phase + phaseIncrement, oneShot);
    }
}

inline void advanceSynced(Lfo& lfo, Curve curve, int rate, double bpm,
    double sampleRate, bool hasTransportPhase, int positionTicks, bool oneShot) noexcept {
    const float periodTicks = static_cast<float>(beatPeriods[(15 * rate) / 127] * 15360.0);
    const float phase = hasTransportPhase && !oneShot
        ? static_cast<float>(positionTicks) / periodTicks
        : static_cast<float>(static_cast<double>(lfo.phase) + syncIncrement(rate, bpm, sampleRate));
    lfo.seek(curve, phase, oneShot);
}

inline float portamentoCoefficient(int step, double sampleRate) noexcept {
    const double timeScale = 0.003 * std::pow(10.0, step * (3.0 / 127.0));
    return step == 0 ? 1.0f : std::max(1.0e-8f,
        static_cast<float>(1.0 - std::pow(2.0, -64.0 / (sampleRate * timeScale))));
}

inline float initialEnvelopeAmplitude(int step) noexcept {
    const double position = step / 128.0;
    return static_cast<float>(std::max(0.0, 1.0 - position * (127.0 / 11.0)));
}

inline int envelopeIndex(float value) noexcept {
    return static_cast<int>(std::clamp(value, 0.0f, 1.0f) * 127.0f + 0.49999f);
}

inline double tenthPower(double base) noexcept {
    double value = base * base;
    value *= value;
    value *= base;
    return value * value;
}

struct EnvelopeCoefficients {
    float attack;
    float decayRelease;
    float sustain;
};

inline EnvelopeCoefficients envelopeCoefficients(int step, double sampleRate) noexcept {
    constexpr double attackKnee = 11.0 / 127.0;
    constexpr double attackSlope = 0.656896551724138;
    const double position = step / 128.0;
    const double attackTime = position < attackKnee ? 0.0
        : 30.0 * tenthPower((position - attackKnee) * attackSlope + 0.4);
    const float attack = attackTime == 0.0 ? 1.0f : std::max(1.0e-8f,
        static_cast<float>(std::min(1.0, 64.0 / (sampleRate * attackTime))));
    const double decayTime = tenthPower(position * 0.6 + 0.4) * (sampleRate * 0.9375);
    float decayRelease = static_cast<float>(std::pow(251.1886437574003, -1.0 / decayTime));
    if (step == 127) {
        decayRelease = 1.0f;
    } else if (decayRelease < 1.0e-8f) {
        decayRelease = 0.0f;
    }
    const float sustain = step == 0 ? 0.0f : (step == 127 ? 1.0f :
        static_cast<float>(std::exp(position * 5.5262042256 - 5.5262042256)));
    return {attack, decayRelease, sustain};
}

enum class Stage { Off = 0, Attack, Decay, Sustain, Release, Finished };

struct Envelope {
    Stage stage = Stage::Off;
    float value = 0.0f;
    float coefficient = 0.0f;
    float sustain = 0.0f;

    void trigger(float attackControl, float attackCoefficient,
        float decayCoefficient, float sustainLevel) noexcept {
        stage = Stage::Attack;
        coefficient = attackCoefficient;
        sustain = sustainLevel;
        if (attackControl < envelopeFloor) {
            stage = Stage::Decay;
            value = 1.0f;
            coefficient = decayCoefficient;
        }
    }

    void release(float releaseCoefficient) noexcept {
        stage = Stage::Release;
        coefficient = releaseCoefficient;
    }

    void tick(float decayCoefficient) noexcept {
        switch (stage) {
        case Stage::Attack:
            value += coefficient;
            if (value >= 1.0f) {
                value = 1.0f;
                coefficient = decayCoefficient;
                stage = Stage::Decay;
            }
            break;
        case Stage::Decay: {
            const float distance = value - sustain;
            if (std::abs(distance) < envelopeFloor) {
                value = sustain;
                stage = Stage::Sustain;
            } else {
                value = distance * coefficient + sustain;
            }
            break;
        }
        case Stage::Release:
            value *= coefficient;
            if (value < envelopeFloor) {
                value = 0.0f;
                stage = Stage::Finished;
            }
            break;
        default:
            break;
        }
    }
};

}  // namespace modulation_reference



