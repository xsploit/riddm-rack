#pragma once

#include "rhythm_rack.h"
#include "pluginterfaces/vst/ivstevents.h"

namespace rhythm {

struct ModSignal {
    float value{};
    bool active{};
};
using ModSignals = std::array<ModSignal,modSourceCount>;
using ModOffsets = std::array<float,rackParamCount>;

class Performance {
public:
    void configure(const State& state,const ModOffsets& previous,double sampleRate,double beatsPerSample);
    void note(const Event& event);
    void stopMidi();
    void reset();
    void tick(const State& state,double beat,double peak,double externalPeak);
    const ModSignals& signals() const { return signals_; }
    Engine::ModulationCv cv(const State& state) const;
    void route(const State& state,ModOffsets& offsets) const;

private:
    struct Oscillator {
        void trigger();
        void tick(double beat,bool basePhase,bool gate);
        double phase{}, seconds{}, interval{}, increment{}, samplePeriod{};
        double baseSeconds{}, baseCycle{}, clockCycles{};
        double startPhase{}, delay{}, rise{}, loopStart{}, division{};
        double x{.1}, y{.02}, z{.1};
        float smoothing{1.f}, output{}, second{}, held{.5f};
        bool triggered{}, sync{}, loop{}, active{}, anchor{};
        int mode{}, shape{}, kind{}, direction{};
        std::uint32_t rng{0x21c67d9bu};
        std::array<std::array<float,lfoPointCount>,2> points{};
    };

    struct Envelope {
        enum class Stage { idle, attack, hold, decay, sustain, release };
        void trigger();
        void release();
        void tick();
        Stage stage{};
        double phase{}, attackStep{}, holdStep{}, decayStep{}, releaseStep{};
        float level{}, start{}, sustain{};
        float startLevel{}, endLevel{};
        float attackCurve{.5f}, decayCurve{.5f}, releaseCurve{.5f};
        bool legato{};
    };

    struct HeldNote {
        std::uint64_t order{};
        int channel{}, pitch{};
        int32 id{-1};
        float velocity{}, pressure{};
        double startedAt{};
        std::array<double,lfoCount> startedCycles{};
    };
    void trigger(bool wasHeld);
    void selectLastNote();

    std::array<Oscillator,lfoCount> lfos_;
    std::array<Envelope,envelopeCount> envelopes_;
    std::array<HeldNote,16*128> notes_{};
    std::size_t held_{};
    double midiClockSeconds_{};
    double samplePeriod_{};
    std::uint64_t noteOrder_{}, currentNote_{};
    std::uint32_t rng_{0xdabc5287u};
    int lastPitch_{60}, lastChannel_{};
    float velocity_{}, releaseVelocity_{}, polyPressure_{};
    bool latched_{}, previousGate_{}, hasNote_{}, alternate_{}, physicalNoteSeen_{};
    ModSignals signals_{};
};
}
