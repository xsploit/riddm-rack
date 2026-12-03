#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace relay {

struct ReferenceBand {
    std::int32_t lower = 0;
    std::int32_t length = 0;
    std::int32_t grid = 0;
    std::int32_t period = 0;
    float readPitchCorrection = 0.f;
    float pitchContribution = 0.f;
    float motionContribution = 0.f;
    std::array<std::array<std::int16_t, 2>, 128> weights {};
};

struct ReferenceWave {
    float pitchBaseline = 0.f;
    float notePitchCompensation = 0.f;
    std::int32_t grainCount = 0;
    std::int32_t loopStart = 0;
    bool pingPong = false;
    std::array<ReferenceBand, 17> bands {};
    std::span<const std::int16_t> pcm {};
};

class ReferenceOscillatorTables {
public:
    void prepare(double sampleRate) noexcept;

private:
    friend class ReferenceOscillator;

    struct Pitch {
        std::int32_t sourceStep = 0;
        float phaseStep = 0.f;
        float inversePhaseStep = 0.f;
        float recurrence = 0.f;
        float dcCoefficient = 0.f;
    };

    const Pitch& lookupPitch(float octaves) const noexcept;

    std::array<Pitch, 9601> pitch_ {};
    std::array<std::int32_t, 1921> motion_ {};
    float bandCenter_ = 8.f;
    bool prepared_ = false;
};

class ReferenceOscillator {
public:
    static constexpr int blockSize = 64;

    // The wave, its PCM and the prepared tables must outlive the oscillator.
    // Pitch is in octaves relative to MIDI 60, before coarseOctave and notePitchCompensation.
    // Index is normalized. Motion is in logarithmic grain increments and Shift is in octaves.
    void reset(const ReferenceWave& wave, const ReferenceOscillatorTables& tables,
               float noteOctaves, float index, float motion, float shift, int coarseOctave = 0) noexcept;
    void render(float noteOctaves, float index, float motion, float shift,
                std::span<float, blockSize> output, int coarseOctave = 0) noexcept;

private:
    struct Lane {
        std::int64_t sample = 0;
        std::int64_t upper = 0;
        std::int32_t period = 0;
        std::int32_t phase = 0;
        std::int32_t step = 0;
        std::array<std::int16_t, 2> weights {};
    };

    float tunedPitch(float noteOctaves, int coarseOctave) const noexcept;
    Lane prepareLane(float phase, float inverse, float note, float index,
                     float motion, float shift) noexcept;
    void renderLane(Lane& lane, std::span<float> output) const noexcept;

    const ReferenceWave* wave_ = nullptr;
    const ReferenceOscillatorTables* tables_ = nullptr;
    std::array<Lane, 2> lanes_ {};
    std::int64_t motionPosition_ = 0;
    float phase_ = -.5f;
    float dc_ = 0.f;
};

} // namespace relay
