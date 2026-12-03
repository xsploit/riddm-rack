#include "ReferenceOscillator.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <limits>

namespace relay {
namespace {

constexpr float minimumCoefficient = 1.e-8f;
constexpr float tableRoundingBias = 0.49998998641967773f;
constexpr std::int32_t oneQ15 = 1 << 15;
constexpr std::int32_t q15Mask = oneQ15 - 1;
constexpr std::uint32_t biasedSilenceBits = 0x43810000;
constexpr float biasedSilence = std::bit_cast<float>(biasedSilenceBits);

float finiteOrZero(float value) noexcept {
    return std::isfinite(value) ? value : 0.f;
}

std::size_t roundedTableIndex(float value, float scale) noexcept {
    return static_cast<std::size_t>(value * scale + tableRoundingBias);
}

float interpolate(float lower, float upper, float fraction) noexcept {
    return (upper - lower) * fraction + lower;
}

float windowSeed(float phase) noexcept {
    const float square = phase * phase;
    float polynomial = square * 26.450786590576172f - 42.52397918701172f;
    polynomial = polynomial * square + 32.44407272338867f;
    polynomial = polynomial * square - 9.863597869873047f;
    return -0.49983885884284973f - polynomial * square;
}

} // namespace

void ReferenceOscillatorTables::prepare(double sampleRate) noexcept {
    const double rate = std::isfinite(sampleRate) && sampleRate >= 1. ? sampleRate : 44100.;
    const double inverseRate = 1. / rate;
    bandCenter_ = 8.f;
    if (rate < 44100.)
        bandCenter_ += static_cast<float>(std::log(44100. * inverseRate) * 1.4426950408889634);

    for (std::size_t i = 0; i < pitch_.size(); ++i) {
        const double ratio = std::pow(2., static_cast<double>(i) * (1. / 1200.) - 4.);
        const double frequency = 261.6255653005986 * ratio;
        const double sourceStep = (inverseRate * 1445068800.) * ratio + .5;
        const double phaseStep = .5 / std::min(rate / frequency, .5 * rate);
        const float phase = std::max(static_cast<float>(phaseStep), minimumCoefficient);
        const float dc = static_cast<float>(1. - std::exp((-821.9209768116716 * ratio) * inverseRate));
        pitch_[i] = {
            static_cast<std::int32_t>(std::min(sourceStep, 1048576.)),
            phase,
            std::max(1.f / phase, minimumCoefficient),
            std::max(static_cast<float>(2. * std::cos(6.2831854820251465 * phaseStep)), minimumCoefficient),
            std::abs(dc) < minimumCoefficient ? 0.f : dc,
        };
    }

    motion_[0] = 0;
    for (std::size_t i = 1; i < motion_.size(); ++i) {
        const double ratio = std::pow(2., static_cast<double>(i) * (1. / 120.) - 8.);
        motion_[i] = static_cast<std::int32_t>(32768. * ratio + .5);
    }
    prepared_ = true;
}

const ReferenceOscillatorTables::Pitch& ReferenceOscillatorTables::lookupPitch(float octaves) const noexcept {
    return pitch_[roundedTableIndex(std::clamp(octaves, -4.f, 4.f) + 4.f, 1200.f)];
}

void ReferenceOscillator::reset(const ReferenceWave& wave, const ReferenceOscillatorTables& tables,
                                float noteOctaves, float index, float motion, float shift, int coarseOctave) noexcept {
    wave_ = nullptr;
    tables_ = nullptr;
    lanes_ = {};
    motionPosition_ = 0;
    phase_ = -.5f;
    dc_ = 0.f;

    if (!tables.prepared_ || wave.pcm.size() < 2 || wave.grainCount <= 0
        || wave.loopStart < 0 || wave.loopStart >= wave.grainCount)
        return;

    wave_ = &wave;
    tables_ = &tables;
    const float note = tunedPitch(noteOctaves, coarseOctave);
    const float inverse = tables_->lookupPitch(note).inversePhaseStep;
    lanes_[0] = prepareLane(0.f, inverse, note, index, motion, shift);
    lanes_[1] = prepareLane(-.5f, inverse, note, index, motion, shift);
}

float ReferenceOscillator::tunedPitch(float noteOctaves, int coarseOctave) const noexcept {
    return std::clamp(finiteOrZero(noteOctaves) + (float(coarseOctave) + finiteOrZero(wave_->notePitchCompensation)),
                      -4.f, 4.f);
}

ReferenceOscillator::Lane ReferenceOscillator::prepareLane(float phase, float inverse, float note,
                                                           float index, float motion, float shift) noexcept {
    const float relativePitch = note - finiteOrZero(wave_->pitchBaseline);
    const float bandPosition = std::clamp(relativePitch + 8.f, 0.f, 16.f);
    const auto row = static_cast<std::size_t>(bandPosition);
    const float fraction = bandPosition - static_cast<float>(row);
    const auto& lower = wave_->bands[row];
    const auto& upper = wave_->bands[std::min(row + 1, wave_->bands.size() - 1)];
    const float pitchLift = interpolate(finiteOrZero(lower.pitchContribution),
                                        finiteOrZero(upper.pitchContribution), fraction);
    const float motionLift = interpolate(finiteOrZero(lower.motionContribution),
                                         finiteOrZero(upper.motionContribution), fraction);
    const float sourcePitch = (relativePitch + finiteOrZero(shift)) + pitchLift;
    const auto bandIndex = static_cast<std::size_t>(
        std::clamp(finiteOrZero(sourcePitch) + tables_->bandCenter_, 0.f, 16.f));
    const auto& band = wave_->bands[bandIndex];
    const auto step = tables_->lookupPitch(finiteOrZero(sourcePitch + band.readPitchCorrection)).sourceStep;
    const auto anchor = static_cast<std::int64_t>((static_cast<float>(step) * phase) * inverse);

    const std::int64_t last = (static_cast<std::int64_t>(wave_->grainCount) - 1) * oneQ15;
    const std::int64_t start = static_cast<std::int64_t>(wave_->loopStart) * oneQ15;
    const std::int64_t edge = last + 1;
    const std::int64_t span = edge - start;
    // Limit out-of-domain input before converting to an integer. Valid controls are
    // near the normalized range and retain the native binary32 multiply above Q15.
    constexpr float positionLimit = static_cast<float>(std::numeric_limits<std::int64_t>::max() / 2);
    const auto offset = static_cast<std::int64_t>(
        std::clamp(static_cast<float>(last) * finiteOrZero(index), -positionLimit, positionLimit));
    auto position = motionPosition_ + offset;
    if (wave_->pingPong) {
        if (position >= start + 2 * span)
            position = start + (position - start) % (2 * span);
        if (position >= edge)
            position = 2 * edge - position - 1;
    } else if (position >= edge) {
        position = start + (position - start) % span;
    }
    position = std::max<std::int64_t>(0, position);

    const std::int64_t lastSample = static_cast<std::int64_t>(band.lower)
        + std::max(std::int32_t{0}, band.length);
    const auto pcmIndex = std::clamp(
        (anchor >> 15) + (position >> 15) * band.period + band.grid,
        static_cast<std::int64_t>(band.lower), lastSample);
    const auto weights = band.weights[static_cast<std::size_t>((position & q15Mask) >> 8)];

    if (motion >= -5.989999771118164f) {
        const float effective = std::clamp(finiteOrZero(motion) + motionLift, -8.f, 8.f);
        motionPosition_ += tables_->motion_[roundedTableIndex(finiteOrZero(effective) + 8.f, 120.f)];
    }
    if (motionPosition_ >= start + 2 * span)
        motionPosition_ = start + (motionPosition_ - start) % (2 * span);

    return {pcmIndex, lastSample, band.period, static_cast<std::int32_t>(anchor & q15Mask), step, weights};
}

void ReferenceOscillator::renderLane(Lane& lane, std::span<float> output) const noexcept {
    if (lane.sample >= lane.upper) {
        std::fill(output.begin(), output.end(), biasedSilence);
        return;
    }

    const auto pcm = wave_->pcm;
    for (float& frame : output) {
        const std::int32_t fraction = lane.phase & q15Mask;
        const auto first = lane.sample;
        const auto second = first + lane.period;
        frame = biasedSilence;
        if (first >= 0 && second >= 0
            && static_cast<std::uint64_t>(std::max(first, second)) + 1 < pcm.size()) {
            const auto a = static_cast<std::size_t>(first);
            const auto b = static_cast<std::size_t>(second);
            const std::int32_t u = pcm[a] + (((pcm[a + 1] - pcm[a]) * fraction) >> 15);
            const std::int32_t v = pcm[b] + (((pcm[b + 1] - pcm[b]) * fraction) >> 15);
            const std::int64_t weighted = std::int64_t{u} * lane.weights[0]
                + std::int64_t{v} * lane.weights[1];
            const auto q15Sample = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(weighted)) >> 15;
            frame = std::bit_cast<float>(biasedSilenceBits + static_cast<std::uint32_t>(q15Sample));
        }
        lane.phase = fraction + lane.step;
        lane.sample += lane.phase >> 15;
    }
}

void ReferenceOscillator::render(float noteOctaves, float index, float motion, float shift,
                                 std::span<float, blockSize> output, int coarseOctave) noexcept {
    if (!wave_ || !tables_) {
        std::fill(output.begin(), output.end(), 0.f);
        return;
    }

    const float note = tunedPitch(noteOctaves, coarseOctave);
    const auto& pitch = tables_->lookupPitch(note);
    std::array<float, blockSize> laneA {};
    int nextLane = phase_ >= 0.f ? 1 : 0;
    float phase = nextLane == 1 ? phase_ - .5f : phase_;
    int position = 0;
    while (position < blockSize) {
        const int remaining = blockSize - position;
        const bool crosses = phase + static_cast<float>(remaining) * pitch.phaseStep >= 0.f;
        const int count = crosses
            ? std::clamp(1 - static_cast<int>(phase * pitch.inversePhaseStep), 1, remaining)
            : remaining;

        renderLane(lanes_[0], std::span<float>(laneA).subspan(
            static_cast<std::size_t>(position), static_cast<std::size_t>(count)));
        renderLane(lanes_[1], output.subspan(static_cast<std::size_t>(position), static_cast<std::size_t>(count)));
        position += count;
        if (crosses) {
            phase = std::clamp(phase + static_cast<float>(count) * pitch.phaseStep - .5f, -.5f, .5f);
            lanes_[static_cast<std::size_t>(nextLane)] = prepareLane(
                phase, pitch.inversePhaseStep, note, index, motion, shift);
            nextLane = 1 - nextLane;
        }
    }

    float nextPhase = phase_ + pitch.phaseStep;
    if (nextPhase >= .5f)
        nextPhase -= 1.f;
    float window = windowSeed(phase_);
    float nextWindow = windowSeed(nextPhase);
    for (std::size_t i = 0; i < output.size(); ++i) {
        const float laneB = output[i];
        const float weight = window + .5f;
        const float mixed = ((laneA[i] - laneB) * weight + laneB) - biasedSilence;
        dc_ -= (mixed + dc_) * pitch.dcCoefficient;
        output[i] = mixed + dc_;

        const float following = pitch.recurrence * nextWindow - window;
        window = nextWindow;
        nextWindow = following;
    }
    if (std::abs(dc_) < minimumCoefficient)
        dc_ = 0.f;

    phase_ += static_cast<float>(blockSize) * pitch.phaseStep;
    if (phase_ >= 64.5f)
        phase_ -= std::floor(phase_ + .5f);
    while (phase_ >= .5f)
        phase_ -= 1.f;
}

} // namespace relay
