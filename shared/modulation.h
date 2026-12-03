#pragma once

#include <array>

namespace relay {

struct Lfo {
    float phase = 0.f;
    float tick(int shape, float rate, bool sync, bool oneShot, float bpm, double sampleRate,
               bool transport, double beat);
private:
    int previousRate_ = -1;
    float freeStep_ = 0.f;
};

class Envelope {
public:
    struct Point { float attack, initial, decayRelease, sustain; };
    using Table = std::array<Point,128>;
    static Table build(double sampleRate);

    void reset();
    void trigger();
    void close();
    float tick(const Table& table, float attack, float decay, float sustain, float release);
    bool finished() const;
    float value() const { return value_; }
private:
    enum class Stage { Idle, Trigger, Attack, Decay, Sustain, Release };
    Stage stage_ = Stage::Idle;
    float value_ = 0.f;
    bool fresh_ = true;
};

} // namespace relay
