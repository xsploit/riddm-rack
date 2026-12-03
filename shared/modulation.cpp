#include "modulation.h"
#include "ModulationReference.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace relay {
namespace {
constexpr float tau = 2 * std::numbers::pi_v<float>;

float curve(int kind, float phase) {
    if (kind >= 16) {
        constexpr std::array<float,8> accents {1.f,-0.6f,0.3f,-0.8f,0.8f,-0.4f,0.5f,-1.f};
        constexpr std::array<float,8> broken {0.6f,0.2f,-0.9f,1.f,0.3f,-0.5f,0.9f,-0.35f};
        const bool fine = kind >= 24;
        const int count = fine ? 16 : 8;
        const int step = std::min(static_cast<int>(phase * count), count - 1);
        const float p = static_cast<float>(step) / float(count - 1);
        const float odd = step % 2 ? -1.f : 1.f;
        switch (kind & 7) {
            case 0: return 2.f*p - 1.f;
            case 1: return 1.f - 2.f*p;
            case 2: return 1.f - 4.f*std::abs(p - 0.5f);
            case 3: return odd * (1.f - 0.8f*p);
            case 4: return (step % 3 == 0) ? 1.f : -1.f;
            case 5: return (step % 5 <= 1) ? 1.f : -1.f;
            case 6: return (fine ? broken : accents)[step % 8] * (1.f - 0.5f*p);
            default: return (fine ? accents : broken)[step % 8];
        }
    }
    const float p = phase;
    const float tri = 1.f - 4.f * std::abs(p - 0.5f);
    switch (kind) {
        case 0: return std::sin(tau*p);
        case 1: return tri;
        case 2: return 2.f*p - 1.f;
        case 3: return 1.f - 2.f*p;
        case 4: return p < 0.5f ? 1.f : -1.f;
        case 5: return 0.60f*std::sin(tau*p) + 0.40f*std::sin(tau*3.f*p);
        case 6: return p < 0.3f ? 2.f*p/0.3f - 1.f : 1.f - 2.f*(p-0.3f)/0.7f;
        case 7: return (1.f - 0.65f*p)*std::sin(tau*2.f*p);
        case 8: return std::sin(tau*p*p);
        case 9: return std::copysign(tri*tri,tri);
        case 10: return 2.f*p*p - 1.f;
        case 11: return 1.f - 2.f*std::sqrt(p);
        case 12: return p < 0.21f ? 1.f : -1.f;
        case 13: return std::sin(tau*2.f*p) * std::sin(tau*p);
        case 14: return std::cos(tau*p) * (1.f - p);
        default: return 0.6f*std::sin(tau*5.f*p) + 0.4f*tri;
    }
}

} // namespace

float Lfo::tick(int shape, float rate, bool sync, bool oneShot, float bpm, double sampleRate,
                bool transport, double beat) {
    using namespace modulation_reference;
    const int detent = envelopeIndex(rate);
    if (detent != previousRate_) {
        freeStep_ = detent == 0 ? 0.f : static_cast<float>(freeIncrement(detent,sampleRate) / 64.f);
        previousRate_ = detent;
    }
    const double period = beatPeriods[15 * detent / 127];
    float p = phase;
    if (sync && !oneShot && transport) {
        const double cycles = beat / period;
        p = static_cast<float>(cycles - std::floor(cycles));
    }
    float value = curve(shape, p);
    phase = p + (sync ? static_cast<float>(bpm / (60.0 * period * sampleRate)) : freeStep_);
    if (oneShot)
        phase = std::min(phase, 1.f);
    else if (phase >= 1.f)
        phase -= std::floor(phase);
    return value;
}

Envelope::Table Envelope::build(double sampleRate) {
    Table table {};
    for (int i = 0; i < static_cast<int>(table.size()); ++i) {
        const auto c = modulation_reference::envelopeCoefficients(i, sampleRate);
        table[i] = {c.attack >= 1.f ? 1.f : c.attack / 64.f,
                    modulation_reference::initialEnvelopeAmplitude(i), c.decayRelease, c.sustain};
    }
    return table;
}

void Envelope::reset() {
    value_ = 0.f;
    stage_ = Stage::Idle;
    fresh_ = true;
}

void Envelope::trigger() { stage_ = Stage::Trigger; }
void Envelope::close() { if (stage_ != Stage::Idle) stage_ = Stage::Release; }
bool Envelope::finished() const { return stage_ == Stage::Idle; }

float Envelope::tick(const Table& table, float attack, float decay, float sustain, float release) {
    using modulation_reference::envelopeIndex;
    constexpr float floor = modulation_reference::envelopeFloor;
    const auto& a = table[envelopeIndex(attack)];
    const float s = table[envelopeIndex(sustain)].sustain;
    if (stage_ == Stage::Trigger) {
        if (fresh_) value_ = a.initial;
        fresh_ = false;
        if (attack < floor) {
            value_ = 1.f;
            stage_ = Stage::Decay;
            return value_;
        }
        stage_ = Stage::Attack;
    }
    switch (stage_) {
        case Stage::Attack:
            value_ = std::min(1.f, value_ + a.attack);
            if (value_ >= 1.f) stage_ = Stage::Decay;
            break;
        case Stage::Decay: {
            const float delta = value_ - s;
            if (std::abs(delta) < floor) {
                value_ = s;
                stage_ = Stage::Sustain;
            } else {
                value_ = s + delta * table[envelopeIndex(decay)].decayRelease;
            }
            break;
        }
        case Stage::Sustain:
            value_ = s;
            break;
        case Stage::Release:
            value_ *= table[envelopeIndex(release)].decayRelease;
            if (value_ < floor) reset();
            break;
        default:
            break;
    }
    return value_;
}
} // namespace relay

