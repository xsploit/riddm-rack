#pragma once

#include "MotionFilter.hpp"
#include "PhaserRackClock.h"
#include "ReferenceBank.h"
#include "modulation.h"
#include "parameters.h"
#include "waves.h"

#include <array>
#include <cstdint>
#include <numeric>
#include <optional>

namespace relay {

struct Stereo {
    float left = 0.f;
    float right = 0.f;
};
struct Transport {
    double bpm = 0;
    double beat = 0;
    bool hasBeat = false;
    bool playing = false;
};

class Engine {
public:
    struct ModulationCv {
        float modA = 0.f;
        float modB = 0.f;
        float filterEnvelope = 0.f;
    };
    struct Output {
        Stereo main;
        float directSub = 0.f;
        ModulationCv cv;
        bool mainActive = false;
        std::optional<bool> referenceSignal;
    };

    struct VoiceModulator {
        int shape = 0;
        bool oneShot = false;
        bool sync = false;
        bool enabled = false;
    };
    struct VoiceTargets {
        std::array<float,2> index {};
        std::array<float,2> shift {};
        std::array<float,2> motion {};
        std::array<float,2> cutoff {};
        std::array<float,2> decay {};
        std::array<int,2> modRates {};
        float pitch = .5f;
        float modIndex = .5f;
        float modShift = .5f;
        float modLevel = .5f;
        float modCutoff = .5f;
        float modCross = .5f;
        float modMotion = .5f;
        float drive = 0.f;
    };
    using VoiceModulators = std::array<VoiceModulator,2>;
    struct VoiceModulation {
        VoiceModulators modulators;
        VoiceTargets targets;
        int voiceShapeA = 0;
    };
    static VoiceTargets voiceTargets(const Parameters& settings);
    static VoiceModulators voiceModulators(const Parameters& settings);

    void prepare(double sampleRate);
    void reset(bool keepCvSchedule = false);
    void beginBlock(Transport transport);
    void setReferenceRackTempo(PhaserTempoFrame tempo) noexcept { referenceRackTempo_ = tempo; }
    void noteOn(int note, int channel, int noteId, float velocity, const Parameters& settings);
    void noteOff(int note, int channel, int noteId, bool damperDown,
                 std::optional<bool> rackDamper = std::nullopt);
    void setReferenceDamper(bool down);
    void releaseReferenceNotes();
    Output process(const Parameters& settings, const VoiceModulation* rackVoiceModulation = nullptr);
private:
    struct Oscillator {
        struct Lane {
            float grain = 0.f;
            float samplePhase = 0.f;
            float readStep = 0.f;
            float gain = 1.f;
            int wave = 0;
            int band = 0;
        };
        float outerPhase = 0.f;
        int motionPosition = 0;
        std::array<float,2> controls {};
        std::array<float,2> targetControls {};
        std::array<float,2> retention {};
        int controlPhase = 0;
        std::array<Lane,2> lane {};
        bool primed = false;
        float dc = 0.f;
        float next(const WaveBank& bank, double sampleRate, int wave, float noteHz,
                   float index, float motion, float shiftOctaves, bool pingPong);
    };
    struct ReferenceGainRamp {
        float value = 0.f;
        float target = 0.f;
        float step = 0.f;
        void begin(float next) {
            value = target;
            target = next;
            step = (target - value) / 32.f;
        }
    };
    struct FactoryOscillator {
        ReferenceOscillator dsp;
        const ReferenceBank::Table* table = nullptr;
        std::array<float,64> output {};
        float gain = 0.f;
        float targetGain = 0.f;
        float gainStep = 0.f;
        bool hasSignal = false;
        void begin(const ReferenceBank::Table& wave, const ReferenceOscillatorTables& tables,
                   float note, int octave, float index, float motion, float shift, float initialGain, float newGain,
                   float noteStartMotion);
        ReferenceGainRamp scaledGain(float startScale, float endScale) const;
        ReferenceGainRamp scaledGain(float scale) const { return scaledGain(scale,scale); }
        float sample(std::size_t index);
    };
    struct Voice {
        std::array<Oscillator,2> osc;
        std::array<FactoryOscillator,2> referenceOsc;
        std::array<ReferenceGainRamp,2> referenceDirectGain;
        std::array<modulation_reference::Lfo,2> referenceLfo;
        std::array<const ReferenceBank::Shape*,2> referenceShapes {};
        std::array<float,2> referenceLfoOutput {};
        std::array<modulation_reference::Envelope,3> referenceEnv;
        std::size_t referenceSample = 0;
        std::array<bool,2> referenceFilterRuns {};
        int filterBScaledSource = -1;
        ReferenceGainRamp filterBInputGain;
        bool combineShaperAndFilterGain = false;
        ReferenceGainRamp shaperInputGain;
        float shaperAndFilterGain = 0.f;
        RhythmShaper referenceShaper;
        bool referenceShaperHasInput = false;
        float referenceSubLevel = 0.f;
        float referenceSubTarget = 0.f;
        float referenceSubStep = 0.f;
        std::array<Envelope,3> env;
        std::array<Lfo,2> lfo;
        std::array<MotionFilter,2> filter;
        std::array<FilterMode,2> filterMode {};
        std::array<RhythmShaper,2> shaping;
        int filterTick = 0;
        int quietSamples = 0;
        std::uint64_t age = 0;
        bool refreshReferenceParameters = false;
        int note = 60;
        int channel = 0;
        int id = -1;
        bool active = false;
        bool held = false;
        bool sustained = false;
        bool referenceNote = false;
        bool referenceDeselected = false;
        float referenceFade = 1.f;
        float referenceFadeTarget = 1.f;
        float referenceFadeStep = 0.f;
        float velocity = 0.f;
        float currentNote = 60.f;
        float currentVelocity = 0.f;
        float referencePitch = 60.f;
        float referenceVelocity = 0.f;
        float pan = 0.f;
        double subPhase = 0.;
        void clear();
        void triggerEnvelopes();
    };
    struct ReferenceControl {
        float span;
        float current = 1.e-8f;
        float target = 1.e-8f;
        float retention = .9999f;
        void setTarget(float value);
        void tick();
    };
    struct ReferenceVoiceControls {
        ReferenceControl index {1.f};
        ReferenceControl shift {6.f};
        ReferenceControl levelDb {60.f};
        ReferenceControl cutoff {8.f};
        ReferenceControl resonance {1.f};
    };
    struct ReferenceControls {
        std::array<ReferenceVoiceControls,2> voice {};
        ReferenceControl drive {1.f};
        ReferenceControl filterEnvelope {2.f};
        ReferenceControl master {60.f};
        ReferenceControl spread {36.f};
        ReferenceGainRamp masterGain;
        ReferenceGainRamp crossfeed {1.f,1.f};
        bool mono = true;
    };
    std::array<float,2> beginReferenceBlock(Voice& voice, const Parameters& p, float bpm, bool rackClocked);
    void tickReferenceVoiceSlots(std::size_t slot);
    void tickReferenceControls(const Parameters& p, bool readNewTargets, const VoiceTargets* rackTargets);
    void tickReferenceCv(const Parameters& p, float bpm, double beat, bool refreshShape,
                         const VoiceModulation* rackModulation);
    void triggerReferenceCv(const Parameters& p);
    void mixReferenceVoice(Voice& voice, const Parameters& p, float bpm, Stereo& out,
                           bool& busActive, bool rackClocked);
    Voice& allocateReferenceVoice(int note, int limit);
    void releaseVoice(Voice& voice, bool damperDown);
    void releaseSustainedVoices(bool reference);
    float referenceGain(float db) const;
    struct HeldNote {
        std::uint64_t age = 0;
        int pitch = 0;
        int channel = 0;
        int id = -1;
        float velocity = 0.f;
    };
    std::array<HeldNote,128> legatoNotes_ {};
    bool legatoMode_ = false;
    const WaveBank* bank_ = nullptr;
    const ReferenceBank* refBank_ = nullptr;
    ReferenceOscillatorTables referenceTables_ {};
    static constexpr int maxVoices = 16;
    static constexpr int referenceTailSlots = 4;
    std::array<Voice,maxVoices + referenceTailSlots> voices_;
    std::array<std::size_t,maxVoices + referenceTailSlots> referenceVoiceOrder_ = [] {
        std::array<std::size_t,maxVoices + referenceTailSlots> order {};
        std::iota(order.begin(),order.end(),std::size_t{0});
        return order;
    }();
    Envelope::Table envelopeTable_ {};
    std::array<float,1921> referenceGainTable_ {};
    std::uint64_t age_ = 0;
    std::array<float,128> glideTable_ {};
    std::array<float,128> referenceGlideTable_ {};
    std::array<float,128> referenceLfoSteps_ {};
    ReferenceControls referenceControls_;
    VoiceModulation referenceVoiceModulation_;
    std::array<modulation_reference::Lfo,2> cvLfo_ {};
    std::array<const ReferenceBank::Shape*,2> cvShapes_ {};
    modulation_reference::Envelope cvEnvelope_;
    ModulationCv cvOutput_;
    std::size_t cvSample_ = 0;
    bool cvReleasePending_ = false;
    Voice* lastReferenceVoice_ = nullptr;
    float referenceFadeCoefficient_ = 0.f;
    float lastNote_ = 60.f;
    float lastVelocity_ = 0.f;
    bool hasLastNote_ = false;
    bool sustainDown_ = false;
    bool referenceDamperDown_ = false;
    double sampleRate_ = 44100;
    double beat_ = 0;
    double bpm_ = 0;
    std::optional<PhaserTempoFrame> referenceRackTempo_;
    bool playing_ = false;
    bool hasTransportBeat_ = false;
    float masterNormaliser_ = 1.f;
};

} // namespace relay
