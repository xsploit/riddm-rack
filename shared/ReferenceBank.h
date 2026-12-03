#pragma once

#include "ModulationReference.hpp"
#include "ReferenceOscillator.h"

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace relay {

class ReferenceBank {
public:
    struct Table {
        std::string name;
        ReferenceWave wave;
        float gain = 1.f;
        std::vector<std::int16_t> samples;
    };
    struct Shape {
        std::vector<modulation_reference::Knot> knots;
        bool linear = false;
        bool bipolar = false;
    };
    static constexpr int tableCount = 82;
    static const ReferenceBank& get();
    static ReferenceBank read(const std::filesystem::path& file);
    const Table* table(int index) const;
    const Shape* shape(int index) const;
    bool available() const { return tables_.size() == tableCount; }
private:
    std::vector<Table> tables_;
    std::vector<Shape> shapes_;
};

} // namespace relay
