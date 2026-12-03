#pragma once

#include <array>

namespace relay {

class Filter {
public:
    void reset();
    float process(float x, int mode, float cutoff, float resonance, float sampleRate);
private:
    static constexpr int delaySize = 4096;
    std::array<float, delaySize> delay_ {};
    int write_ = 0;
    int previousMode_ = 0;
    float y1_ = 0;
    float y2_ = 0;
    float amPhase_ = 0;
};

float shape(float x, int mode, float drive, unsigned& noise);
} // namespace relay
