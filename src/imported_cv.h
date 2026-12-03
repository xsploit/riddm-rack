#pragma once

#include "rhythm_rack.h"
#include "ModulationReference.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <utility>
#include <vector>

namespace rhythm {

class ImportedCv {
public:
    bool prepare(double sampleRate,const std::filesystem::path& assetPath) {
        reset();
        shapes_ = {};
        if (!std::isfinite(sampleRate) || sampleRate <= 0.) return false;
        for (int rate=0; rate<128; ++rate)
            freeSteps_[rate] = modulation_reference::freeIncrement(rate,sampleRate);
        return loadShapes(assetPath);
    }

    bool available() const noexcept { return !shapes_.front().knots.empty(); }

    void reset() noexcept {
        lanes_ = {};
        slice_ = 0;
    }

    void noteOn() noexcept {
        for (auto& lane : lanes_) lane.lfo = {};
    }

    Engine::ModulationCv tick(const State& state,const PhaserTempoFrame& tempo) noexcept {
        if (!available()) return {};
        Engine::ModulationCv result;
        std::array outputs{&result.modA,&result.modB};
        for (std::size_t side=0; side<lanes_.size(); ++side) {
            const auto& ids = controls_[side];
            auto& lane = lanes_[side];
            if (slice_ == 0) {
                const float rate = side == 1 && state[riffMacroEnabled] >= .5f ?
                    std::lerp(state[riffMacroMin],state[riffMacroMax],state[riffMacro]) : state[ids.rate];
                lane.rate = modulation_reference::envelopeIndex(rate);
            }
            const auto shape = slice_ == 3 ? static_cast<std::size_t>(std::round(
                normalise(ids.shape,state[ids.shape]) * specs[ids.shape].steps)) : lane.shape.value_or(0);
            const auto& selected = shapes_[shape];
            const auto curve = selected.curve();
            const bool oneShot = state[ids.oneShot] >= .5f;
            if (shape != lane.shape) {
                lane.lfo.changeCurve(curve,oneShot);
                lane.shape = shape;
            }
            if (state[ids.sync] >= .5f) {
                constexpr double ticksPerBeat = 15360.;
                const auto period = modulation_reference::beatPeriods[(15 * lane.rate) / 127];
                const auto periodTicks = static_cast<float>(period * ticksPerBeat);
                const auto tick = tempo.absoluteTick;
                const auto phase = tick && !oneShot ? static_cast<float>(*tick) / periodTicks :
                    static_cast<float>(lane.lfo.phase + tempo.stationaryStep / periodTicks);
                lane.lfo.seek(curve,phase,oneShot);
            } else {
                modulation_reference::advanceFree(lane.lfo,curve,lane.rate,freeSteps_[lane.rate],oneShot);
            }
            if (state[ids.enabled] >= .5f) *outputs[side] = lane.lfo.value(curve);
        }
        slice_ = (slice_ + 1) % 8;
        return result;
    }

private:
    struct Controls {
        Param shape, rate, oneShot, sync, enabled;
    };
    static constexpr std::array controls_ {
        Controls{shapeA,rateA,oneShotA,syncA,modOnA}, Controls{shapeB,rateB,oneShotB,syncB,modOnB}};

    struct Shape {
        std::vector<modulation_reference::Knot> knots;
        bool linear = false;
        modulation_reference::Curve curve() const noexcept { return {knots.data(),knots.size(),linear}; }
    };
    struct Lane {
        modulation_reference::Lfo lfo;
        std::optional<std::size_t> shape;
        int rate = 0;
    };

    template<class T>
    static bool read(std::istream& input,T& value) {
        return bool(input.read(reinterpret_cast<char*>(&value),sizeof(value)));
    }

    bool loadShapes(const std::filesystem::path& assetPath) {
        std::ifstream input(assetPath,std::ios::binary);
        std::array<char,4> magic{};
        std::uint32_t count{};
        if (!read(input,magic) || magic != std::array{'R','C','V','1'} ||
            !read(input,count) || count != shapes_.size()) return false;
        decltype(shapes_) shapes;
        for (auto& shape : shapes) {
            std::uint32_t linear{}, bipolar{}, points{};
            if (!read(input,linear) || !read(input,bipolar) || !read(input,points) ||
                linear > 1 || bipolar > 1 || points < 2 || points > 2048) return false;
            shape.knots.resize(points);
            shape.linear = linear != 0;
            float previous = 0.f;
            for (auto& knot : shape.knots) {
                if (!read(input,knot.phase) || !read(input,knot.value) || !std::isfinite(knot.phase) ||
                    !std::isfinite(knot.value) || knot.phase < previous || knot.phase > 64.f ||
                    std::abs(knot.value) > 2.f) return false;
                previous = knot.phase;
            }
            if (previous <= 0.f) return false;
        }
        if (input.peek() != std::char_traits<char>::eof()) return false;
        shapes_ = std::move(shapes);
        return true;
    }

    std::array<Shape,32> shapes_;
    std::array<Lane,2> lanes_{};
    std::array<float,128> freeSteps_{};
    unsigned slice_ = 0;
};

} // namespace rhythm
