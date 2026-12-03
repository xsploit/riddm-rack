#pragma once

#include "AudiomaticReference.hpp"
#include "Bv512EqReference.hpp"
#include "Bv512FftReference.hpp"
#include "Bv512VocoderReference.hpp"
#include "ChannelEqReference.hpp"
#include "ChorusReference.hpp"
#include "Comp01Reference.hpp"
#include "DigitalDelay.hpp"
#include "D11FoldbackReference.hpp"
#include "EchoGentleReference.hpp"
#include "MaximizerReference.hpp"
#include "MClassCompressorReference.hpp"
#include "MClassEqReference.hpp"
#include "QuartetChorus.hpp"
#include "RackVoiceGate.hpp"
#include "ReferencePhaser.h"
#include "ReferenceUnison.hpp"
#include "Rv7000PlateEffect.hpp"
#include "Rv7000Room.hpp"
#include "Rv7000TheatreRear.hpp"
#include "Rv7HallReference.hpp"
#include "ScreamBody.hpp"
#include "ScreamCut.hpp"
#include "ScreamDamage.hpp"
#include "ScreamDrive.hpp"
#include "StereoImager.hpp"
#include "SweeperFlangerReference.hpp"
#include "SweeperPhaserControls.hpp"
#include "SynchronousDelayReference.hpp"
#include "SynchronousFilterVerbReference.hpp"
#include "ThreeBandDynamics.hpp"
#include "engine.h"

#include <filesystem>
#include <optional>
#include <span>

namespace relay {

struct RackCableReset {
    bool bv512 = false;
    bool scream = false;
};

class InsertEffects {
public:
    static constexpr int blockSize = 64;
    static constexpr int bv512PowerPoll = 4;
    static constexpr int screamPowerPoll = 6;
    struct ExtraInsert {
        float position;
        void* context;
        void (*render)(void*, std::span<float,blockSize>, std::span<float,blockSize>);
    };
    void prepare(double sampleRate, const std::filesystem::path& theatreAssets = {});
    void reset();
    void processBlock(std::span<const Engine::Output, blockSize> instrument,
        std::span<Stereo, blockSize> output, const Parameters& p, double bpm, double beat,
        std::optional<rv7000_reference::TheatrePower> convolutionOutputPower = {},
        const PhaserTempoFrame* phaserTempo = nullptr, const Parameters* rackSliceControls = nullptr,
        RackCableReset cableReset = {}, std::span<const float> vocoderModulator = {},
        std::span<const ExtraInsert> extraInserts = {});
    auto ottMeters() const { return ott_.meters(); }
    struct RackControlClock {
        int phase;
        std::optional<int> bv512Power;
        std::optional<ScreamPower> screamPower;
    };
    RackControlClock rackControlClock() const {
        return {rackControlSlice_,bvPower_,screamInitialPoll_ ? std::nullopt : std::optional{screamPower_}};
    }
    static int bv512Mode(float value) { return 2 - static_cast<int>(std::round(value * 2.f)); }

private:
    using Block = std::array<float, blockSize>;
    using StereoBlock = std::array<Block,2>;
    std::array<std::array<MotionFilter,2>,2> motionFilters_;
    std::array<RhythmShaper,2> motionShaper_;
    template<class Controls>
    struct FilterTransition {
        Controls applied {};
        int remaining = 0;
        bool initialized = false;
    };
    struct ChannelEqControls {
        bool highpass;
        float passFrequency;
        bool highShelf;
        float shelfFrequency, shelfGain;
    };
    template<class Controls, class LargeChange, class Render>
    void runFilter(FilterTransition<Controls>& transition, const Controls& desired,
                   LargeChange isLargeChange, Render render);
    void render(const Parameters& p, bool instrumentActive, std::optional<bool> referenceSignal,
                std::optional<rv7000_reference::TheatrePower> convolutionOutputPower,
                const PhaserTempoFrame* phaserTempo, const Parameters* rackSliceControls,
                RackCableReset cableReset, std::span<const float> vocoderModulator,
                std::span<const ExtraInsert> extraInserts);
    void updateScreamDamage(const Parameters& p, bool modeChanged, float fs, float ratio);
    std::optional<bool> renderScream(const Parameters& p, std::optional<bool> upstreamActivity);
    std::optional<bool> renderPlate(const Parameters& p, std::optional<bool> upstreamActivity);
    bool renderRoom(const Parameters& p, std::optional<bool> inputActivity);
    void renderConvolution(const Parameters& p, std::optional<rv7000_reference::TheatrePower> outputPower,
                           std::optional<bool> upstreamActivity);
    void renderQuartet(const Parameters& p, std::optional<bool> upstreamActivity);
    std::array<bool,2> renderSweeper(const Parameters& p, bool mixedReturn);
    void renderMixedReturn(const std::array<bool,2>& active);
    std::optional<bool> renderEcho(const Parameters& p, std::optional<bool> upstreamActivity);
    bool renderAudiomatic(const Parameters& p);
    std::optional<bool> renderBv512(const Parameters& p, std::array<bool, 2> inputActive,
                                   std::optional<bool> plateActivity, bool knownActivity,
                                   std::optional<std::array<bool, 2>>& fftOutputActivity,
                                   std::span<const float> vocoderModulator);
    void renderSynchronousDelay(const Parameters& p);
    void renderSynchronousFilterVerb(const Parameters& p, std::optional<std::int64_t> rackTick);
    void renderCompressor(const Parameters& p);
    std::array<bool,2> renderPhaser(const Parameters& p, const PhaserTempoFrame* tempo,
                                  const std::optional<std::array<bool,2>>& upstreamActivity);

    struct MClassEqSlot {
        MClassEqReference filter;
        MClassEqReference::Settings polled;
        FilterTransition<MClassEqReference::Settings> transition;
        bool active = false;
        bool rackEnabled = false;
        bool renderedAudio = false;
        std::array<bool,2> outputAwake {true,true};
        std::array<bool,2> trackActivity(const std::array<bool,2>& inputActive);
    };

    ChannelEqReference eq_;
    FilterTransition<ChannelEqControls> channelEqTransition_;
    std::array<MClassEqSlot,5> mClassEq_;
    int mClassEqStartup_ = 0;
    std::array<ChorusRackEffect,2> chorus_;
    quartet_reference::RackChorus quartet_;
    grainrelay::Bv512EqReference bv_;
    grainrelay::Bv512VocoderReference vocoder_;
    std::array<grainrelay::Bv512FftReference,2> bvFft_;
    grainrelay::D11FoldbackReference d11_;
    grainrelay::Comp01Reference comp01_;
    grainrelay::SweeperFlangerReference sweeper_;
    grainrelay::RackVoiceGate sweeperFlangerGate_;
    bool sweeperFlangerRan_ = false;
    grainrelay::SweeperPhaserReference sweeperPhaser_;
    grainrelay::SweeperPhaserControls sweeperModulation_;
    grainrelay::RackVoiceGate sweeperPhaserGate_;
    grainrelay::EchoGentleReference echo_;
    grainrelay::AudiomaticReference audiomatic_;
    grainrelay::SynchronousDelayReference synchronousDelay_;
    grainrelay::SynchronousFilterVerbReference synchronousFilterVerb_;
    std::array<std::uint32_t,5> sweeperCurve_ {};
    ReferencePhaser phaser_;
    FilterTransition<PhaserControls> phaserTransition_;
    std::optional<PhaserControls> phaserPolled_;
    int phaserSlice_ = 0;
    bool phaserColdEnabled_ = false;
    bool phaserSleeping_ = true;
    MaximizerReference max_;
    mclass_compressor_reference::Compressor compressor_;
    ThreeBandDynamics ott_;
    ScreamBody body_;
    StereoImager imager_;
    rv7_reference::Hall hall_;
    ReferenceUnison unison_;
    rv7000_reference::PlateEffect plate_;
    rv7000_reference::Room room_;
    std::array<rv7000_reference::TheatreRear,3> theatre_;
    std::array<bool,3> theatreLoaded_ {};
    int theatrePlaying_ = -1;
    bool rackStarting_ = true;
    bool theatreUsesRackClock_ = false;
    delay_reference::DigitalDelay delay_;
    struct ScreamControl {
        float current = 1.e-8f;
        float target = 1.e-8f;
        float retention = 0.f;
        void setTarget(float next, float scale, float response);
        void tick(float scale);
    };
    std::array<TapeChannel,2> tape_ {};
    std::array<ScreamDriveChannel,2> drive_ {};
    std::array<FeedbackDamageChannel,2> feedbackDamage_ {};
    std::array<ModulationDamageChannel,2> modulationDamage_ {};
    std::array<WarpChannel,2> warp_ {};
    std::array<DigitalChannel,2> digital_ {};
    std::array<ResonantDamageChannel,2> resonant_ {};
    std::array<ScreamControl,3> cutControls_ {};
    ScreamControl damageGain_ {}, damageP1_ {}, damageP2_ {}, screamLevel_ {};
    ScreamDamageCoefficients damageCoefficients_ {};
    int screamSelectedMode_ = 9;
    int screamModeTransition_ = 0;
    int rackControlSlice_ = 0;
    bool screamInitialPoll_ = true;
    ScreamPower screamPower_ = ScreamPower::bypass;
    float screamDamageTarget_ = 0.f;
    float screamDamageMix_ = 0.f;
    float screamCutTarget_ = 0.f;
    float screamCutMix_ = 0.f;
    void resetScreamDamageHistory();
    std::array<CutChannel,2> cut_ {};
    std::array<CutBand,3> cutBands_ {};
    StereoBlock input_ {};
    StereoBlock output_ {};
    bool screamSleeping_ = true;
    bool screamCheckTail_ = false;
    float screamTailPeak_ = 0.f;
    float screamTailHistory_ = 0.f;
    bool hallActive_ = false;
    bool plateInitialized_ = false;
    bool roomInitialized_ = false;
    bool compressorActive_ = false;
    enum class BvMode { eq, vocoder, fftEq, fftVocoder };
    BvMode bvMode_ = BvMode::eq;
    bool bvVocoderStarted_ = false;
    std::optional<int> bvPower_;
    int bvMix_ = 0;
    int bvBands_ = 0;
    bool bvUseFft_ = false;
    bool bvUseVocoder_ = false;
    bool synchronousDelayActive_ = false;
    bool synchronousFilterVerbActive_ = false;
    int sweeperWarmup_ = 0;
    float sweeperGain_ = 0.f;
    float sweeperVolume_ = 0.f;
    float mixedReturnGain_ = 0.f;
    Engine::ModulationCv modulationCv_ {};
    grainrelay::EchoRackTempo echoRackTempo_ {};
    double sampleRate_ = 44100.;
    double bpm_ = 120.;
    double beat_ = 0.;
};

} // namespace relay
