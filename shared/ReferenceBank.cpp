#include "ReferenceBank.h"

#include <windows.h>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace relay {
namespace {
template<class T> T readValue(std::istream& stream) {
    T value {};
    if (!stream.read(reinterpret_cast<char*>(&value), sizeof(T)))
        throw std::runtime_error("Truncated bank");
    return value;
}
void require(bool valid) {
    if (!valid) throw std::runtime_error("Invalid bank");
}
} // namespace

const ReferenceBank& ReferenceBank::get() {
    static const ReferenceBank bank = [] {
        HMODULE module = nullptr;
        std::array<wchar_t,32768> path {};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<const wchar_t*>(&ReferenceBank::get), &module))
            return ReferenceBank {};
        const DWORD size = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (!size || size >= path.size()) return ReferenceBank {};
        const auto directory = std::filesystem::path(path.data()).parent_path();
        auto result = read(directory.parent_path() / L"Resources" / L"Reference.grb");
        if (!result.available()) result = read(directory / L"Reference.grb");
        return result;
    }();
    return bank;
}

ReferenceBank ReferenceBank::read(const std::filesystem::path& file) {
    std::ifstream in(file,std::ios::binary);
    if (!in) return {};
    try {
        require(readValue<std::array<char,4>>(in) == std::array {'G','R','B','1'});
        require(readValue<std::int32_t>(in) == tableCount);
        ReferenceBank result;
        result.tables_.reserve(tableCount);
        for (int index = 0; index < tableCount; ++index) {
            auto& table = result.tables_.emplace_back();
            const auto tag = readValue<std::array<char,64>>(in);
            require(tag.back() == 0 && tag.front() != 0);
            table.name = tag.data();
            auto& wave = table.wave;
            wave.grainCount = readValue<std::int32_t>(in);
            wave.loopStart = readValue<std::int32_t>(in);
            wave.pingPong = readValue<std::int32_t>(in) != 0;
            wave.pitchBaseline = readValue<float>(in);
            wave.notePitchCompensation = readValue<float>(in);
            table.gain = readValue<float>(in);
            const auto count = readValue<std::int32_t>(in);
            require(wave.grainCount > 0 && wave.grainCount <= 16384 &&
                wave.loopStart >= 0 && wave.loopStart < wave.grainCount &&
                std::abs(wave.pitchBaseline) <= 20 && std::abs(wave.notePitchCompensation) <= 20 &&
                table.gain >= 0.f && table.gain <= 32.f && count > 0 && count <= 4000000);
            for (auto& row : wave.bands) {
                row.lower = readValue<std::int32_t>(in);
                row.length = readValue<std::int32_t>(in);
                row.grid = readValue<std::int32_t>(in);
                row.period = readValue<std::int32_t>(in);
                row.readPitchCorrection = readValue<float>(in);
                row.pitchContribution = readValue<float>(in);
                row.motionContribution = readValue<float>(in);
                row.weights = readValue<decltype(row.weights)>(in);
                require(row.lower >= 0 && row.length >= 0 && row.lower <= count &&
                    row.length <= count - row.lower && row.period >= 0 && row.period <= 32768 &&
                    row.grid >= -32768 && row.grid <= count + 32768 &&
                    std::abs(row.readPitchCorrection) <= 20 && std::abs(row.pitchContribution) <= 20 &&
                    std::abs(row.motionContribution) <= 20);
            }
            table.samples.resize(static_cast<std::size_t>(count));
            require(bool(in.read(reinterpret_cast<char*>(table.samples.data()), count * 2LL)));
            wave.pcm = table.samples;
        }
        const auto shapeCount = readValue<std::int32_t>(in);
        require(shapeCount == 32);
        for (int i = 0; i < shapeCount; ++i) {
            auto& shape = result.shapes_.emplace_back();
            shape.linear = readValue<std::int32_t>(in) != 0;
            shape.bipolar = readValue<std::int32_t>(in) != 0;
            const auto points = readValue<std::int32_t>(in);
            require(points > 0 && points <= 2048);
            float previous = 0;
            for (int n = 0; n < points; ++n) {
                const auto phase = readValue<float>(in);
                const auto amplitude = readValue<float>(in);
                require(phase >= previous && phase <= 64.f && std::abs(amplitude) <= 2.f);
                shape.knots.push_back({phase,amplitude});
                previous = phase;
            }
            require(previous > 0);
        }
        require(in.peek() == std::char_traits<char>::eof());
        return result;
    } catch (const std::exception&) {
        return {};
    }
}

const ReferenceBank::Table* ReferenceBank::table(int index) const {
    return available() && index >= 0 && index < static_cast<int>(tables_.size()) ? &tables_[index] : nullptr;
}

const ReferenceBank::Shape* ReferenceBank::shape(int index) const {
    return index >= 0 && index < static_cast<int>(shapes_.size()) ? &shapes_[index] : nullptr;
}
} // namespace relay
