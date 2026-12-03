#pragma once

#include <array>
#include <cstdint>

namespace relay {

class WaveBank {
public:
    static constexpr int waveCount = 8;
    static constexpr int grainCount = 64;
    static constexpr int period = 256;
    static constexpr int bandCount = 6;

    WaveBank();
    static const WaveBank& get();
    float sample(int wave, int band, float position, float phase) const;
    static int bandFor(double sampleRate, float hz);

private:
    using Grain = std::array<std::int16_t, period>;
    using Band = std::array<Grain, grainCount>;
    std::array<std::array<Band, bandCount>, waveCount> data_ {};
};

} // namespace relay
