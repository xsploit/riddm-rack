#pragma once

#include "insert_effects.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rhythm {
using namespace relay;
using namespace Steinberg;
using namespace Steinberg::Vst;

inline const FUID processorUid(0x515B37C1, 0xCC2B45AE, 0xA109C35F, 0x8BA12854);
inline const FUID controllerUid(0xD2C0128D, 0x65ED4AB5, 0xB5FB3028, 0xC614822B);

inline constexpr int lfoCount = 10, envelopeCount = 4, macroCount = 8;
inline constexpr int lfoLength = 8, envelopeLength = 6, lfoPointCount = 16, matrixRows = 64;
inline constexpr int compressorCount = 8;
enum class CompressorParam { present, order, revision, power, mode, threshold, ratio, attack, release, gain, mix,
    low, below, high, lowGain, midGain, highGain, count };
enum class LfoOption { kind, direction, delay, rise, smooth, loop, loopStart, rateRange, anchor, count };
enum class EnvOption { hold, sync, attackCurve, decayCurve, releaseCurve, legato, count };
enum class MatrixField { source, destination, amount, bipolar, aux, invert, curve, auxCurve, output, bypass, count };
enum ModSource : int {
    noSource, firstLfo, firstLfoY = firstLfo + lfoCount, firstEnvelope = firstLfoY + lfoCount,
    firstMacro = firstEnvelope + envelopeCount, noteNumber = firstMacro + macroCount,
    noteVelocity, releaseVelocity, noteGate, noteRandom1, noteRandom2, noteAlt1, noteAlt2,
    modWheelSource, pitchBendSource, pressureSource, breathSource, expressionSource,
    inputLevel, sidechainLevel, modSourceCount
};

enum RackParam : ParamID {
    rackMix = paramCount, rackBypass, pumpOn, pumpBeats, pumpDepth, pumpCurve,
    noteLatch,
    lfo1Mode, lfo1Shape, lfo1Sync, lfo1Rate, lfo1Division, lfo1Phase, lfo1Amount, lfo1Destination,
    lfo2Mode, lfo2Shape, lfo2Sync, lfo2Rate, lfo2Division, lfo2Phase, lfo2Amount, lfo2Destination,
    envAttack, envDecay, envSustain, envRelease, envAmount, envDestination,
    extraLfoStart,
    legacyParamCount = extraLfoStart,
    extraEnvStart = extraLfoStart + (lfoCount-2)*lfoLength,
    macrosStart = extraEnvStart + (envelopeCount-1)*envelopeLength,
    midiWheel = macrosStart + macroCount, midiBend, midiPressure, midiBreath, midiExpression, midiSustain, midiPanic,
    bodeOrder, bodeOn, bodeMono, bodeRetrigger, bodeShift, bodeRange, bodeDirection, bodeWidth, bodeBlur,
    bodeDelay, bodeSync, bodeDivision, bodeFeedback, bodeBalance, bodeMix, bodeLevel,
    utilityOrder, utilityOn, utilityInvertL, utilityInvertR, utilityBassMono, utilityBassFreq,
    utilityHighpass, utilityLowpass, utilityWidth, utilityBalance, utilityLevel, utilityMix,
    lfoOptionsStart,
    envOptionsStart = lfoOptionsStart + lfoCount*static_cast<int>(LfoOption::count),
    lfoPointsStart = envOptionsStart + envelopeCount*static_cast<int>(EnvOption::count),
    matrixStart = lfoPointsStart + lfoCount*2*lfoPointCount,
    version2ParamCount = matrixStart + matrixRows*static_cast<int>(MatrixField::count),
    envelopeLevelsStart = version2ParamCount,
    version3ParamCount = envelopeLevelsStart + (envelopeCount-1)*2,
    compressorsStart = version3ParamCount,
    version4ParamCount = compressorsStart + compressorCount*static_cast<int>(CompressorParam::count),
    utilityFilterResponse = version4ParamCount,
    rackParamCount
};
inline constexpr int destinationDomain = 1023;
// Reserve unused destination codes instead of re-encoding existing automation.
inline constexpr ParamID compressorDestinationBase = lfoOptionsStart;
static_assert(compressorDestinationBase + (version4ParamCount-compressorsStart) <= destinationDomain);
constexpr ParamID compressorParam(int slot,CompressorParam key) {
    return compressorsStart+slot*static_cast<int>(CompressorParam::count)+static_cast<int>(key);
}
constexpr CompressorParam compressorField(ParamID id) {
    if (id < compressorsStart || id >= version4ParamCount) return CompressorParam::count;
    return static_cast<CompressorParam>((id-compressorsStart)%static_cast<int>(CompressorParam::count));
}
inline constexpr std::array<ParamID,lfoCount> lfoStarts = [] {
    std::array<ParamID,lfoCount> ids {lfo1Mode,lfo2Mode};
    for (int i=2; i<lfoCount; ++i) ids[i] = extraLfoStart+(i-2)*lfoLength;
    return ids;
}();
inline constexpr std::array<ParamID,envelopeCount> envelopeStarts = [] {
    std::array<ParamID,envelopeCount> ids {envAttack};
    for (int i=1; i<envelopeCount; ++i) ids[i] = extraEnvStart+(i-1)*envelopeLength;
    return ids;
}();
constexpr ParamID macroParam(int macro) { return macrosStart + macro; }
constexpr ParamID lfoOption(int lfo,LfoOption option) {
    return lfoOptionsStart + lfo*static_cast<int>(LfoOption::count) + static_cast<int>(option);
}
constexpr ParamID envOption(int envelope,EnvOption option) {
    return envOptionsStart + envelope*static_cast<int>(EnvOption::count) + static_cast<int>(option);
}
constexpr ParamID lfoPoint(int lfo,int point,int axis = 0) {
    return lfoPointsStart + (lfo*2+axis)*lfoPointCount + point;
}
constexpr ParamID matrixParam(int row,MatrixField field) {
    return matrixStart + row*static_cast<int>(MatrixField::count) + static_cast<int>(field);
}
constexpr ParamID envelopeLevel(int envelope,bool end) {
    return envelopeLevelsStart + (envelope-1)*2 + (end ? 1 : 0);
}
struct Range { ParamID first{}, last{}; };
struct Module {
    std::wstring_view name;
    ParamID power;
    ParamID order;
    std::array<Range, 5> knobs;
    bool threeWay = false;
    ParamID present = paramCount;
};
inline constexpr std::array fixedModules {
    Module{L"Malström Filter A", motionFilterAOn, motionFilterAOrder, {{{motionFilterAOn,motionFilterAMix}}}},
    Module{L"Malström Filter B", motionFilterBOn, motionFilterBOrder, {{{motionFilterBOn,motionFilterBMix}}}},
    Module{L"Malström Shaper", motionShaperOn, motionShaperOrder, {{{motionShaperOn,motionShaperMix}}}},
    Module{L"Scream 4", screamEnabled, orderScream, {{{screamEnabled,screamMaster}}}, true},
    Module{L"CF-101 Chorus", chorusEnabled, orderChorus, {{{chorusEnabled,chorusMode}}}},
    Module{L"PH-90 Phaser", phaserEnabled, orderPhaser, {{{phaserEnabled,phaserSync},{phaserMonoInput,phaserMonoInput}}}},
    Module{L"DDL-1 Delay", delayEnabled, orderDelay, {{{delayEnabled,delayMix}}}, true},
    Module{L"Channel EQ", eqEnabled, orderEq, {{{eqEnabled,eqHighShelfFreq}}}},
    Module{L"Stereo Imager", imagerEnabled, orderImager, {{{imagerEnabled,imagerMonitor}}}},
    Module{L"Maximizer", limiterEnabled, orderLimit, {{{limiterEnabled,limiterRelease},{limiterDetector,limiterDetector}}}},
    Module{L"MClass EQ 1", mEq1On, mEq1Order, {{{mEq1On,mEq1HiQ}}}},
    Module{L"MClass EQ 2", mEq2On, mEq2Order, {{{mEq2On,mEq2HiQ}}}},
    Module{L"MClass EQ 3", mEq3On, mEq3Order, {{{mEq3On,mEq3HiQ}}}},
    Module{L"MClass EQ 4", mEq4On, mEq4Order, {{{mEq4On,mEq4HiQ}}}},
    Module{L"MClass EQ 5", mEq5On, mEq5Order, {{{mEq5On,mEq5HiQ}}}},
    Module{L"RV-7 Reverb", rv7On, rv7Order, {{{rv7On,rv7Mix},{rv7Algorithm,rv7Algorithm}}}},
    Module{L"Unison", unisonOn, unisonOrder, {{{unisonOn,unisonMix}}}},
    Module{L"RV7000 Plate", rvPlateMode, rvPlateOrder, {{{rvPlateMode,rvPlateEqParamQ}}}, true},
    Module{L"MClass Compressor", mCompMode, mCompOrder, {{{mCompMode,mCompOutput}}}, true},
    Module{L"CF-101 Chorus 2", chorus2Enabled, chorus2Order, {{{chorus2Enabled,chorus2Sync}}}},
    Module{L"BV512 EQ / Vocoder", bvEnabled, bvOrder, {{{bvEnabled,bvBand32},{bvVocoder,bvCenter},
        {bvFft,bvFft},{bvCvInput01,bvCvInput16}}}, true},
    Module{L"Stereo Swap", stereoSwapOn, stereoSwapOrder, {{{stereoSwapOn,stereoSwapOn}}}},
    Module{L"D-11 Foldback", d11Enabled, d11Order, {{{d11Enabled,d11Foldback}}}, true},
    Module{L"Sweeper", sweeperDryOn, sweeperDryOrder, {{{sweeperDryOn,sweeperDryVolume},
        {sweeperFlanger,sweeperStereo},{sweeperBandwidth,sweeperCurvePoint5}}}},
    Module{L"COMP-01", comp01Mode, comp01Order, {{{comp01Mode,comp01Release}}}, true},
    Module{L"RV7000 Room", roomMode, roomOrder, {{{roomMode,roomModAmount}}}, true},
    Module{L"RV7000 Theatre Rear", convolutionMode, convolutionOrder, {{{convolutionMode,convolutionVariant},{convolutionDecay,convolutionHighEq}}}, true},
    Module{L"Quartet Chorus", quartetMode, quartetOrder, {{{quartetMode,quartetStereo}}}, true},
    Module{L"Synchronous Delay", synchronousDelayEnabled, synchronousDelayOrder, {{{synchronousDelayEnabled,synchronousDelayAmount},{synchronousDelayFeedback,synchronousDelayMaster}}}},
    Module{L"The Echo", echoMode, echoOrder, {{{echoMode,echoMode},{echoWet,echoFilterCvAmount},
        {echoTime,echoLfoAmount},{echoPingPong,echoDelayCvAmount}}}, true},
    Module{L"Audiomatic", audiomaticPower, audiomaticOrder, {{{audiomaticPower,audiomaticMix}}}, true},
    Module{L"Synchronous Filter Verb", synchronousFilterVerbEnabled, synchronousFilterVerbOrder, {{{synchronousFilterVerbEnabled,synchronousFilterVerbDecay},{synchronousResonanceStep01,synchronousResonanceStep32}}}},
    Module{L"Bode Frequency Shifter", bodeOn, bodeOrder, {{{bodeOn,bodeLevel}}}},
    Module{L"Utility", utilityOn, utilityOrder, {{{utilityOn,utilityMix},{utilityFilterResponse,utilityFilterResponse}}}},
    Module{L"OTT Multiband", ottEnabled, paramCount, {{{ottEnabled,ottHighDown},{ottCrossover,ottCrossover}}}},
    Module{L"Pump", pumpOn, paramCount, {{{pumpOn,pumpCurve}}}}
};
inline constexpr std::size_t insertCount = fixedModules.size() - 2;
inline constexpr float orderMargin = 1.f / static_cast<float>(insertCount - 1);
inline constexpr std::array compressorNames {L"Compressor 1",L"Compressor 2",L"Compressor 3",L"Compressor 4",
    L"Compressor 5",L"Compressor 6",L"Compressor 7",L"Compressor 8"};
inline constexpr auto modules = [] {
    std::array<Module,fixedModules.size()+compressorCount> result{};
    for (std::size_t i=0; i<fixedModules.size(); ++i) result[i] = fixedModules[i];
    for (int i=0; i<compressorCount; ++i) {
        const auto id = [i](CompressorParam key) { return compressorParam(i,key); };
        result[fixedModules.size()+i] = Module{compressorNames[i],id(CompressorParam::power),
            id(CompressorParam::order),{{{id(CompressorParam::mode),id(CompressorParam::highGain)}}},
            false,id(CompressorParam::present)};
    }
    return result;
}();
inline constexpr float rackPosition(const Module& module,float position) {
    return module.present == paramCount ? position : position*(1.f+2.f*orderMargin)-orderMargin;
}
inline constexpr std::array<double,6> beats {.125,.25,1./3.,.5,1.,2.};
inline constexpr std::array<double,12> lfoDivisions {.125,1./6.,.25,1./3.,.5,.75,1.,1.5,2.,3.,4.,8.};
using State = std::array<float,rackParamCount>;

struct FactoryPreset {
    std::filesystem::path path;
    std::wstring name;
    std::wstring group;
    std::wstring key;
    bool operator==(const FactoryPreset&) const = default;
};

bool isExposed(ParamID id);
int stepsFor(ParamID id);
float normalize(ParamID id,double value);
State initialState();
std::wstring label(ParamID id);
std::wstring format(ParamID id,float value);
bool isDestinationControl(ParamID id);
bool isModDestination(ParamID id);
ParamID destinationCode(ParamID id);
ParamID modulationDestination(float normalized);
bool isBipolar(ParamID id);
bool precedes(ParamID a,float positionA,ParamID b,float positionB);
std::wstring sourceName(int source);

class Editor;
class WebEditorSurface;

class Controller final : public EditController, public IMidiMapping {
public:
    Controller();
    ~Controller() override;
    static FUnknown* create(void*) { return static_cast<IEditController*>(new Controller); }
    tresult PLUGIN_API initialize(FUnknown*) override;
    tresult PLUGIN_API terminate() override;
    tresult PLUGIN_API setComponentState(IBStream*) override;
    tresult PLUGIN_API setState(IBStream*) override;
    tresult PLUGIN_API getState(IBStream*) override;
    tresult PLUGIN_API setParamNormalized(ParamID,ParamValue) override;
    tresult PLUGIN_API getParamStringByValue(ParamID,ParamValue,String128) override;
    tresult PLUGIN_API getParamValueByString(ParamID,TChar*,ParamValue&) override;
    tresult PLUGIN_API getMidiControllerAssignment(int32,int16,CtrlNumber,ParamID&) override;
    IPlugView* PLUGIN_API createView(FIDString) override;
    void edit(ParamID id,float value);
    bool refreshPresets();
    const std::vector<FactoryPreset>& presets() const { return presets_; }
    unsigned presetRevision() const { return presetRevision_; }
    bool loadFactoryPreset(std::size_t index);
    int currentFactoryPreset() const;
    bool savePresetAs(void* owner);
    int assignSource(int source,ParamID destination);
    void moveModule(std::size_t from,std::size_t to);
    int insertCompressor(std::optional<std::size_t> copy = std::nullopt);
    void removeCompressor(std::size_t index);
    std::vector<std::size_t> orderedInserts();
    DEFINE_INTERFACES
        DEF_INTERFACE(IMidiMapping)
    END_DEFINE_INTERFACES(EditController)
    REFCOUNT_METHODS(EditController)
private:
    friend class Editor;
    bool modulePresent(std::size_t index);
    void setInsertOrder(const std::vector<std::size_t>& ranks);
    void adoptState(const State& state);
    Parameters importedRoutes_{};
    std::vector<FactoryPreset> presets_;
    std::wstring presetKey_;
    unsigned presetRevision_ = 0;
    std::unique_ptr<WebEditorSurface> parkedEditor_;
};

IPlugView* newEditor(Controller& controller);
}
