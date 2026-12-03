#pragma once

#include "insert_effects.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace relay {

inline const Steinberg::FUID processorUid {0x6B007361, 0x72D84740, 0xAA7F1ED3, 0xF89731BB};
inline const Steinberg::FUID controllerUid {0x8FD96C17, 0x9C364703, 0xBB905B21, 0x134F096E};

inline std::wstring canonicalPresetKey(std::wstring key) {
    if (!key.starts_with(L"F:")) return key;
    const auto groupEnd = key.find_first_of(L"\\/",2);
    if (groupEnd == std::wstring::npos) return key;
    const auto categoryEnd = key.find_first_of(L"\\/",groupEnd + 1);
    if (categoryEnd == std::wstring::npos) return key;
    const auto category = std::wstring_view(key).substr(groupEnd + 1,categoryEnd - groupEnd - 1);
    if (category == L"Partial rack" || category == L"Complete settings" || category == L"Synth only")
        key.erase(groupEnd + 1,categoryEnd - groupEnd);
    return key;
}

struct PresetSession {
    struct Draft { std::wstring key; Parameters values; };
    std::wstring activeKey;
    std::wstring factoryKey;
    std::vector<Draft> drafts;
};

struct PresetGesture {
    Steinberg::int32 id;
    float value;
    Steinberg::int64 issued;
    std::vector<float> pending;
};

class Processor final : public Steinberg::Vst::AudioEffect {
public:
    Processor();
    static Steinberg::FUnknown* createInstance(void*) {
        return static_cast<Steinberg::Vst::IAudioProcessor*>(new Processor);
    }

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown*) override;
    Steinberg::tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement* inputs,
        Steinberg::int32 inputCount, Steinberg::Vst::SpeakerArrangement* outputs,
        Steinberg::int32 outputCount) override;
    Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32 size) override;
    Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup& setup) override;
    Steinberg::tresult PLUGIN_API setActive(Steinberg::TBool active) override;
    Steinberg::tresult PLUGIN_API setProcessing(Steinberg::TBool processing) override;
    Steinberg::uint32 PLUGIN_API getLatencySamples() override { return InsertEffects::blockSize; }
    Steinberg::uint32 PLUGIN_API getTailSamples() override;
    Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData&) override;
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream*) override;
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream*) override;
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage*) override;

private:
    struct Frame {
        Parameters settings;
        Transport transport;
        bool startsHostBlock = false;
    };
    Engine::VoiceModulation referenceVoiceModulation_;
    struct FactoryEffectControl {
        Param id;
        bool signedByte = false;
    };
    static constexpr std::size_t bvPowerControl = 0;
    static constexpr std::array factoryEffectControls {
        FactoryEffectControl{bvEnabled}, FactoryEffectControl{bvMix}, FactoryEffectControl{convolutionMix},
        FactoryEffectControl{bvBands}, FactoryEffectControl{bvFft}, FactoryEffectControl{bvVocoder},
        FactoryEffectControl{convolutionDecay}, FactoryEffectControl{convolutionHighEq,true},
        FactoryEffectControl{mEq1HiGain,true}, FactoryEffectControl{mEq2HiGain,true},
        FactoryEffectControl{mEq3HiGain,true}, FactoryEffectControl{mEq4HiGain,true},
        FactoryEffectControl{mEq5HiGain,true},
    };
    static_assert(factoryEffectControls[bvPowerControl].id == bvEnabled);
    std::optional<std::array<float,factoryEffectControls.size()>> factoryEffectValues_;
    std::array<std::optional<float>,factoryEffectControls.size()> pendingEffectValues_ {};
    RackCableReset rackCableReset_ {};
    struct Note {
        std::size_t offset;
        int pitch;
        int channel;
        int id;
        float velocity;
        bool on;
        bool carryToNextSlice;
    };
    template<class Sample> void render(Steinberg::Vst::ProcessData&, Sample* left, Sample* right);
    void renderBlock(const Parameters& outputBoundary);
    void resetRender();
    void queueNote(Note note);
    void publishPreset(const Parameters&);
    unsigned readPendingPreset(Parameters&) const;
    void publishRenderState();
    Parameters stateValues(std::span<const PresetGesture> gestures = {}) const;
    void rememberAutomation(std::size_t id, float value, Steinberg::int64 time);
    static constexpr std::size_t receiptCount = 8;
    struct Receipt { Steinberg::int64 time {}; float value {}; };
    struct RecentAutomation {
        std::array<Receipt,receiptCount> events {};
        std::size_t next {};
        Steinberg::int64 evicted {};
        unsigned changedSlots {};
    };
    struct PublishedAutomation {
        std::array<std::atomic<Steinberg::int64>,receiptCount> time {};
        std::array<std::atomic<float>,receiptCount> value {};
        std::atomic<Steinberg::int64> evicted {};
    };
    std::array<RecentAutomation,paramCount> recentAutomation_ {};
    std::array<PublishedAutomation,paramCount> publishedAutomation_ {};

    Steinberg::tresult handlePresetOperation(Steinberg::Vst::IMessage*);
    Steinberg::tresult rememberPresetGestures(Steinberg::Vst::IMessage*);
    void publishOttMeters();
    Engine engine_;
    InsertEffects inserts_;
    PhaserRackClock phaserClock_;
    PhaserTempoFrame phaserTempo_;
    std::array<std::atomic<std::uint64_t>,3> ottMeters_ {};
    std::array<std::atomic<float>, paramCount> shared_;
    std::array<std::atomic<float>, paramCount> pendingPreset_ {};
    std::atomic<unsigned> presetRevision_ {0};
    std::atomic<unsigned> snapshotRevision_ {0};
    std::atomic<unsigned> snapshotPresetRevision_ {0};
    Parameters renderValues_ = initialParameters();
    unsigned renderPresetRevision_ = 0;
    // Browser data travels through VST3 state and messages only. The audio callback never locks it.
    std::mutex presetSessionMutex_;
    PresetSession presetSession_;
    std::vector<PresetGesture> pendingProjectGestures_;
    Steinberg::int64 presetChangedAt_ = 0;
    Steinberg::int64 projectRevision_ = 0;
    bool awaitingLegacySession_ = false;
    std::array<Frame, InsertEffects::blockSize> frames_ {};
    std::array<Stereo, InsertEffects::blockSize> output_ {};
    std::array<Note, 4096> notes_ {};
    std::array<Parameters, InsertEffects::blockSize> carriedNoteSettings_ {};
    std::size_t frameCount_ = 0;
    std::size_t noteCount_ = 0;
    std::size_t carriedNoteCount_ = 0;
    std::optional<bool> referenceDamper_;
    std::optional<bool> nextReferenceDamper_;
    bool noteOverflow_ = false;
    bool hostWasPlaying_ = false;
    bool stopPending_ = false;
    bool releaseAtSliceStart_ = false;
};

class Controller final : public Steinberg::Vst::EditController, public Steinberg::Vst::IMidiMapping {
public:
    static Steinberg::FUnknown* createInstance(void*) {
        return static_cast<Steinberg::Vst::IEditController*>(new Controller);
    }

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown*) override;
    Steinberg::tresult PLUGIN_API setComponentState(Steinberg::IBStream*) override;
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream*) override;
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream*) override;
    Steinberg::tresult PLUGIN_API getParamStringByValue(Steinberg::Vst::ParamID,
        Steinberg::Vst::ParamValue, Steinberg::Vst::String128) override;
    Steinberg::tresult PLUGIN_API setParamNormalized(Steinberg::Vst::ParamID,
        Steinberg::Vst::ParamValue) override;
    Steinberg::tresult PLUGIN_API getMidiControllerAssignment(Steinberg::int32 bus,
        Steinberg::int16 channel, Steinberg::Vst::CtrlNumber controller,
        Steinberg::Vst::ParamID& id) override;
    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString) override;
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage*) override;

    void edit(Param id, double normalised);
    bool canEditParameters() const;
    Steinberg::int64 parameterEditRevision() const { return parameterEditRevision_; }
    void pollRackTargets();
    ThreeBandDynamics::Meters pollOttMeters();
    bool openPreset(const std::filesystem::path&, const std::wstring& key);
    bool savePreset(const std::filesystem::path&, const std::wstring& key);
    bool returnToWorkingPatch();
    bool hasWorkingPatch() const;
    std::optional<bool> takePresetFailure();
    const std::wstring& activePresetKey() const { return presetSession_.activeKey; }
    const std::wstring& factoryPresetKey() const;

    OBJ_METHODS(Controller, Steinberg::Vst::EditController)
    DEFINE_INTERFACES
        DEF_INTERFACE(Steinberg::Vst::IMidiMapping)
    END_DEFINE_INTERFACES(Steinberg::Vst::EditController)
    DELEGATE_REFCOUNT(Steinberg::Vst::EditController)

private:
    const PresetSession::Draft* findDraft(const std::wstring& key) const;
    Parameters currentValues();
    std::optional<Parameters> requestProcessorPatch();
    void setValues(const Parameters&);
    void sendPresetGestures(std::span<const Steinberg::Vst::ParamID> ids);
    bool selectPreset(const std::wstring& key, Parameters values);
    bool sendPresetSession(const PresetSession&, const Parameters&, bool replaceSound);
    struct PresetOperation {
        Steinberg::int64 id;
        std::wstring key;
        Parameters values;
        std::filesystem::path path;
        std::optional<Steinberg::int64> projectRevision;
        bool returned = false;
    };
    bool enqueuePreset(PresetOperation);
    void sendNextPreset();
    void finishPreset(bool success, bool advance = true);
    Steinberg::tresult receivePresetResult(Steinberg::Vst::IMessage*);
    std::deque<PresetOperation> presetOperations_;
    Steinberg::int64 nextPresetOperation_ = 0;
    Steinberg::int64 completedPresetOperation_ = 0;
    Steinberg::int64 parameterEditRevision_ = 0;
    bool completedPresetSucceeded_ = false;
    bool awaitingPresetResult_ = false;
    std::optional<bool> presetFailure_;
    PresetSession presetSession_;
    std::optional<PresetSession> pendingLegacySession_;
    bool awaitingLegacySession_ = false;
    struct EditorChange {
        std::vector<float> pendingValues;
        float value;
        Steinberg::int64 issued {};
    };
    std::array<std::optional<EditorChange>,paramCount> editorChanges_;
    std::optional<Parameters> processorPatch_;
    Steinberg::int64 patchRequest_ = 0;
    std::optional<Parameters> rackPatch_;
    Steinberg::int64 rackPatchRequest_ = 0;
    bool awaitingRackPatch_ = false;
    ThreeBandDynamics::Meters ottMeters_ {};
};

std::wstring displayValue(Param id, double normalised, bool xferOtt = false);
Steinberg::IPlugView* createEditor(Controller& controller);

} // namespace relay
