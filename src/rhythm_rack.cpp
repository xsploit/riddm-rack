#include "rhythm_rack.h"
#include "imported_cv.h"
#include "performance.h"
#include "BodeFrequencyShifter.hpp"
#include "rack_compressor.h"
#include "rack_macros.h"
#include "utility.h"
#include "web_editor.h"

#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstpresetfile.h"

#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <numbers>
#include <numeric>
#include <type_traits>

namespace rhythm {

namespace {
constexpr char presetMessage[] = "RiddmFactoryPreset";
constexpr char presetBytes[] = "Component";
constexpr int32 presetCursorMagic = 0x50585252;

bool isImportedCvControl(ParamID id) {
    switch (id) {
        case shapeA: case rateA: case syncA: case oneShotA: case modOnA:
        case shapeB: case rateB: case syncB: case oneShotB: case modOnB:
        case riffMacro: case riffMacroEnabled: case riffMacroMin: case riffMacroMax:
            return true;
        default: return false;
    }
}

bool isImportedField(ParamID id) {
    return id == soundSource || id == mixedReturnSource ||
        (id >= rackRoute1 && id <= rackMax11) || isImportedCvControl(id);
}

ParamID importedSource(Param src) {
    return src == modWheel ? midiWheel : macroParam(static_cast<int>(src) - rackRotary1);
}

float importedPosition(Param src,float value) {
    return src == rackSwitch1 || src == rackSwitch2 ? (value >= .5f ? 1.f : 0.f) : value;
}

bool readBuffer(BufferStream& stream,const void* data,std::size_t size) {
    if (!data || size == 0 || size > 1024 * 1024) return false;
    const auto bytes = static_cast<int32>(size);
    int32 written{};
    return stream.write(const_cast<void*>(data),bytes,&written) == kResultOk &&
        written == bytes && stream.seek(0,IBStream::kIBSeekSet) == kResultOk;
}

int lfoIndex(ParamID id) {
    if (id >= lfo1Mode && id <= lfo2Destination) return static_cast<int>((id-lfo1Mode)/lfoLength);
    if (id >= extraLfoStart && id < extraEnvStart)
        return 2+static_cast<int>((id-extraLfoStart)/lfoLength);
    return -1;
}

int envIndex(ParamID id) {
    if (id >= envAttack && id <= envDestination) return 0;
    if (id >= extraEnvStart && id < macrosStart)
        return 1+static_cast<int>((id-extraEnvStart)/envelopeLength);
    return -1;
}

MatrixField matrixField(ParamID id) {
    if (id < matrixStart || id >= version2ParamCount) return MatrixField::count;
    return static_cast<MatrixField>((id-matrixStart)%static_cast<int>(MatrixField::count));
}

LfoOption lfoField(ParamID id) {
    if (id < lfoOptionsStart || id >= envOptionsStart) return LfoOption::count;
    return static_cast<LfoOption>((id-lfoOptionsStart)%static_cast<int>(LfoOption::count));
}

EnvOption envField(ParamID id) {
    if (id < envOptionsStart || id >= lfoPointsStart) return EnvOption::count;
    return static_cast<EnvOption>((id-envOptionsStart)%static_cast<int>(EnvOption::count));
}

bool isMidiValue(ParamID id) { return id >= midiWheel && id <= midiPanic; }
constexpr std::array bodeRanges {10.,100.,1000.,10000.};
constexpr std::array utilityFrequencyRanges {std::pair{20.25,400.},std::pair{5.,400.},std::pair{50.,20000.}};
double utilityFrequency(ParamID id,float x) {
    const auto [start,end] = utilityFrequencyRanges[id-utilityBassFreq];
    return start * std::exp2(x * std::log2(end/start));
}
double bodeMilliseconds(float x) { return 1. + 1999. * x; }
double utilityGain(float x) { return 4. * x * x; }

struct CompressorControl {
    std::wstring_view label;
    std::wstring_view unit;
    double low, high, initial;
    bool logarithmic = false;

    double plain(double value) const {
        return logarithmic ? low*std::exp2(value*std::log2(high/low)) : std::lerp(low,high,value);
    }
    double normalized(double value) const {
        if (logarithmic) return value <= low ? 0. : std::log2(value/low)/std::log2(high/low);
        return (value-low)/(high-low);
    }
};
constexpr std::array compressorControls {
    CompressorControl{L"Present",L"",0.,1.,0.},
    CompressorControl{L"Position",L"%",0.,100.,100.},
    CompressorControl{L"Revision",L"",0.,1.,0.},
    CompressorControl{L"Power",L"",0.,1.,1.},
    CompressorControl{L"Mode",L"",0.,1.,0.},
    CompressorControl{L"Threshold",L" dB",-60.,0.,-18.},
    CompressorControl{L"Ratio",L":1",1.,20.,4.,true},
    CompressorControl{L"Attack",L" ms",.1,1000.,90.,true},
    CompressorControl{L"Release",L" ms",.1,1000.,90.,true},
    CompressorControl{L"Gain",L" dB",-24.,24.,0.},
    CompressorControl{L"Mix",L"%",0.,100.,100.},
    CompressorControl{L"X-low",L" Hz",20.,2000.,88.,true},
    CompressorControl{L"Below ratio",L"",0.,1.,.75},
    CompressorControl{L"X-high",L" Hz",200.,20000.,2500.,true},
    CompressorControl{L"Low gain",L" dB",-24.,24.,0.},
    CompressorControl{L"Mid gain",L" dB",-24.,24.,0.},
    CompressorControl{L"High gain",L" dB",-24.,24.,0.}
};
static_assert(compressorControls.size() == static_cast<std::size_t>(CompressorParam::count));

const CompressorControl& compressorControl(CompressorParam field) {
    return compressorControls[static_cast<std::size_t>(field)];
}

float compressorDefault(CompressorParam field) {
    const auto& control = compressorControl(field);
    return static_cast<float>(control.normalized(control.initial));
}
}

bool isOrder(ParamID id) {
    return id != paramCount && std::ranges::any_of(modules,[id](const Module& m) { return m.order == id; });
}

bool isExposed(ParamID id) {
    if (id >= rackParamCount || id == rvPlateGateExternal) return false;
    if (id >= rackMix || isOrder(id)) return true;
    return std::ranges::any_of(modules,[id](const Module& m) {
        return std::ranges::any_of(m.knobs,[id](Range r) { return r.first != 0 && id >= r.first && id <= r.last; });
    });
}

bool precedes(ParamID a,float positionA,ParamID b,float positionB) {
    return positionA == positionB ? a < b : positionA < positionB;
}

bool isDestinationControl(ParamID id) {
    const int lfo = lfoIndex(id), env = envIndex(id);
    return (lfo >= 0 && id == lfoStarts[lfo]+7) || (env >= 0 && id == envelopeStarts[env]+5)
        || matrixField(id) == MatrixField::destination;
}

int stepsFor(ParamID id) {
    if (const auto field = compressorField(id); field != CompressorParam::count)
        return field == CompressorParam::present || field == CompressorParam::power || field == CompressorParam::mode ? 1 : 0;
    if (isOrder(id)) return static_cast<int>(insertCount - 1);
    if (id < paramCount) return specs[id].steps;
    if (id == rackBypass || id == pumpOn || id == noteLatch) return 1;
    if (id == pumpBeats) return static_cast<int>(beats.size() - 1);
    switch (id) {
        case bodeOn: case bodeMono: case bodeRetrigger: case bodeSync:
        case utilityOn: case utilityBassMono: case utilityInvertL: case utilityInvertR: case utilityFilterResponse: return 1;
        case bodeRange: return static_cast<int>(bodeRanges.size())-1;
        case bodeDivision: return static_cast<int>(lfoDivisions.size())-1;
        default: break;
    }
    if (isDestinationControl(id)) return destinationDomain;
    if (const auto i = lfoIndex(id); i >= 0) {
        constexpr std::array counts {2,4,1,0,static_cast<int>(lfoDivisions.size()-1),0,0,0};
        return counts[id-lfoStarts[i]];
    }
    switch (lfoField(id)) {
        case LfoOption::kind: return 5;
        case LfoOption::direction: return 2;
        case LfoOption::loop: case LfoOption::rateRange: case LfoOption::anchor: return 1;
        default: break;
    }
    if (envField(id) == EnvOption::sync || envField(id) == EnvOption::legato ||
        id == midiPanic || id == midiSustain) return 1;
    switch (matrixField(id)) {
        case MatrixField::source: case MatrixField::aux: return modSourceCount-1;
        case MatrixField::bipolar: case MatrixField::invert: case MatrixField::bypass: return 1;
        default: break;
    }
    return 0;
}

bool isModDestination(ParamID id) {
    if (const auto field = compressorField(id); field != CompressorParam::count)
        return field >= CompressorParam::threshold;
    if (id == pumpDepth || id == pumpCurve || id == rackMix || (id >= macrosStart && id < midiWheel)) return true;
    if (id >= bodeOn && id <= utilityMix) return !isOrder(id) && !stepsFor(id);
    if (const auto i = lfoIndex(id); i >= 0)
        return id == lfoStarts[i]+3 || id == lfoStarts[i]+5;
    if (const auto i = envIndex(id); i >= 0) return id < envelopeStarts[i]+4;
    if (id >= paramCount || !isExposed(id) || isOrder(id)) return false;
    const auto steps = stepsFor(id);
    return (steps == 0 || steps >= 64) &&
        (id < synchronousResonanceStep01 || id > synchronousResonanceStep32);
}

ParamID destinationCode(ParamID id) {
    if (!isModDestination(id)) return 0;
    return id >= compressorsStart ? compressorDestinationBase + (id-compressorsStart) + 1 : id+1;
}

ParamID modulationDestination(float normalized) {
    const auto position = static_cast<ParamID>(std::round(normalized * destinationDomain));
    if (position == 0) return rackParamCount;
    const auto index = position-1;
    const auto id = index >= compressorDestinationBase ? compressorsStart+(index-compressorDestinationBase) : index;
    return isModDestination(id) ? id : rackParamCount;
}

bool isBipolar(ParamID id) {
    return (id < paramCount && specs[id].bipolar)
        || (lfoIndex(id) >= 0 && id == lfoStarts[lfoIndex(id)]+6)
        || (envIndex(id) >= 0 && id == envelopeStarts[envIndex(id)]+4)
        || id == bodeShift || id == bodeDirection || id == bodeBalance || id == utilityBalance
        || matrixField(id) == MatrixField::amount;
}

std::wstring decimal(double value) {
    auto text = std::to_wstring(std::round(value*100.)/100.);
    const auto last = text.find_last_not_of(L'0');
    text.resize(text[last] == L'.' ? last : last+1);
    return text;
}

float normalize(ParamID id,double value) {
    const auto count = stepsFor(id);
    const float v = static_cast<float>(std::clamp(value,0.,1.));
    return count ? std::round(v * count) / count : v;
}

State initialState() {
    State state {};
    const auto core = initialParameters();
    std::copy(core.begin(),core.end(),state.begin());
    for (std::size_t i = 0; i < modules.size(); ++i) {
        const auto& module = modules[i];
        state[module.power] = 0;
        if (i < insertCount)
            state[module.order] = static_cast<float>(i) / static_cast<float>(insertCount - 1);
    }
    state[soundSource] = 0;
    state[rvPlateGateExternal] = 0;
    state[mixedReturnSource] = 0;
    state[bvCenter] = 1;
    for (int slot=0; slot<compressorCount; ++slot)
        for (const auto key : {CompressorParam::order,CompressorParam::power,CompressorParam::mode,
                             CompressorParam::threshold,CompressorParam::ratio,CompressorParam::attack,
                             CompressorParam::release,CompressorParam::gain,CompressorParam::mix,
                             CompressorParam::low,CompressorParam::below,CompressorParam::high,
                             CompressorParam::lowGain,CompressorParam::midGain,CompressorParam::highGain})
            state[compressorParam(slot,key)] = compressorDefault(key);
    state[rackMix] = 1;
    state[pumpBeats] = .6f;
    state[pumpDepth] = .75f;
    state[pumpCurve] = .5f;
    state[bodeShift] = .5f;
    state[bodeRange] = 2.f/3;
    state[bodeDirection] = .5f;
    state[bodeWidth] = 1.f;
    state[bodeDelay] = .05f;
    state[bodeDivision] = 4.f/11;
    state[bodeBalance] = .5f;
    state[bodeMix] = 1.f;
    state[bodeLevel] = .5f;
    state[utilityBassFreq] = .58f;
    state[utilityLowpass] = 1.f;
    state[utilityWidth] = .125f;
    state[utilityBalance] = .5f;
    state[utilityLevel] = .5f;
    state[utilityMix] = 1.f;
    state[utilityFilterResponse] = 1.f;
    for (const auto start : lfoStarts) {
        state[start+2] = 1.f;
        state[start+3] = .45f;
        state[start+4] = 6.f / static_cast<float>(lfoDivisions.size()-1);
        state[start+6] = .5f;
    }
    for (const auto start : envelopeStarts) {
        state[start] = .08f;
        state[start+1] = .35f;
        state[start+2] = .6f;
        state[start+3] = .25f;
        state[start+4] = .5f;
    }
    for (int i=0; i<lfoCount; ++i) {
        state[lfoOption(i,LfoOption::anchor)] = 1.f;
        for (int p=0; p<lfoPointCount; ++p) {
            const auto phase = static_cast<float>(p)/(lfoPointCount-1);
            state[lfoPoint(i,p)] = 1.f-2.f*std::abs(phase-.5f);
            state[lfoPoint(i,p,1)] = phase;
        }
    }
    for (int i=0; i<envelopeCount; ++i)
        for (auto which : {EnvOption::attackCurve,EnvOption::decayCurve,EnvOption::releaseCurve})
            state[envOption(i,which)] = .5f;
    for (int i=0; i<matrixRows; ++i) {
        state[matrixParam(i,MatrixField::amount)] = .5f;
        state[matrixParam(i,MatrixField::curve)] = .5f;
        state[matrixParam(i,MatrixField::auxCurve)] = .5f;
        state[matrixParam(i,MatrixField::output)] = 1.f;
    }
    state[midiBend] = .5f;
    state[midiExpression] = 1.f;
    return state;
}

std::wstring sourceName(int source) {
    if (source < 0 || source >= modSourceCount || source == noSource) return L"None";
    if (source < firstLfoY) return L"LFO " + std::to_wstring(source-firstLfo+1);
    if (source < firstEnvelope) return L"LFO " + std::to_wstring(source-firstLfoY+1) + L" Y";
    if (source < firstMacro) return L"Envelope " + std::to_wstring(source-firstEnvelope+1);
    if (source < noteNumber) return L"Macro " + std::to_wstring(source-firstMacro+1);
    constexpr std::array names {L"Note",L"Velocity",L"Release velocity",L"Note gate",L"Note random 1",
        L"Note random 2",L"Note alternate 1",L"Note alternate 2",L"Mod wheel",L"Pitch bend",
        L"Pressure",L"Breath",L"Expression",L"Input level",L"Sidechain level"};
    return names[source-noteNumber];
}

std::wstring label(ParamID id) {
    if (const auto field = compressorField(id); field != CompressorParam::count) {
        const auto slot = (id-compressorsStart)/static_cast<int>(CompressorParam::count);
        return std::wstring(compressorNames[slot]) + L" " + std::wstring(compressorControl(field).label);
    }
    if (isOrder(id)) {
        const auto module = std::ranges::find_if(modules,[id](const Module& m) { return m.order == id; });
        return std::wstring(module->name) + L" position";
    }
    if (const auto i = lfoIndex(id); i >= 0) {
        constexpr std::array names {L"Mode",L"Shape",L"Tempo sync",L"Rate",L"Division",L"Phase",L"Amount",L"Destination"};
        return sourceName(firstLfo+i) + L" " + names[id-lfoStarts[i]];
    }
    if (const auto i = envIndex(id); i >= 0) {
        constexpr std::array names {L"Attack",L"Decay",L"Sustain",L"Release",L"Amount",L"Destination"};
        return sourceName(firstEnvelope+i) + L" " + names[id-envelopeStarts[i]];
    }
    if (id >= macrosStart && id < midiWheel) return sourceName(firstMacro+id-macrosStart);
    if (isMidiValue(id)) {
        constexpr std::array names {L"Wheel",L"Bend",L"Pressure",L"Breath",L"Expression",L"Sustain",L"Panic"};
        return std::wstring(L"MIDI ") + names[id-midiWheel];
    }
    if (const auto field = lfoField(id); field != LfoOption::count) {
        constexpr auto stride = static_cast<int>(LfoOption::count);
        constexpr std::array names {L"Shape type",L"Direction",L"Delay",L"Rise",L"Smooth",L"Loop",
            L"Loop start",L"Extended rate",L"Host anchor"};
        return sourceName(firstLfo+(id-lfoOptionsStart)/stride) + L" " + names[static_cast<int>(field)];
    }
    if (const auto field = envField(id); field != EnvOption::count) {
        constexpr auto stride = static_cast<int>(EnvOption::count);
        constexpr std::array names {L"Hold",L"Tempo sync",L"Attack curve",L"Decay curve",L"Release curve",L"Legato"};
        return sourceName(firstEnvelope+(id-envOptionsStart)/stride) + L" " + names[static_cast<int>(field)];
    }
    if (id >= lfoPointsStart && id < matrixStart) {
        const auto point = id-lfoPointsStart;
        return sourceName(firstLfo+point/(2*lfoPointCount)) + (point/lfoPointCount%2 ? L" Y " : L" X ")
            + L"point " + std::to_wstring(point%lfoPointCount+1);
    }
    if (id >= envelopeLevelsStart && id < version3ParamCount) {
        const auto offset = id-envelopeLevelsStart;
        return sourceName(firstEnvelope+1+offset/2) + (offset%2 ? L" End level" : L" Start level");
    }
    if (const auto field = matrixField(id); field != MatrixField::count) {
        constexpr std::array names {L"Source",L"Destination",L"Amount",L"Polarity",L"Aux",L"Invert aux",
            L"Curve",L"Aux curve",L"Output",L"Bypass"};
        return L"Route " + std::to_wstring((id-matrixStart)/static_cast<int>(MatrixField::count)+1)
            + L" " + names[static_cast<int>(field)];
    }
    switch (id) {
        case bodeOn: return L"Bode power";
        case bodeMono: return L"Bode mono input";
        case bodeRetrigger: return L"Bode note retrigger";
        case bodeShift: return L"Bode shift";
        case bodeRange: return L"Bode range";
        case bodeDirection: return L"Bode direction";
        case bodeWidth: return L"Bode width";
        case bodeBlur: return L"Bode blur";
        case bodeDelay: return L"Bode delay";
        case bodeSync: return L"Bode tempo sync";
        case bodeDivision: return L"Bode division";
        case bodeFeedback: return L"Bode feedback";
        case bodeBalance: return L"Bode balance";
        case bodeMix: return L"Bode mix";
        case bodeLevel: return L"Bode level";
        case utilityOn: return L"Utility power";
        case utilityInvertL: return L"Utility invert left";
        case utilityInvertR: return L"Utility invert right";
        case utilityBassMono: return L"Utility bass mono";
        case utilityBassFreq: return L"Utility bass frequency";
        case utilityHighpass: return L"Utility high-pass";
        case utilityLowpass: return L"Utility low-pass";
        case utilityWidth: return L"Utility width";
        case utilityBalance: return L"Utility balance";
        case utilityLevel: return L"Utility level";
        case utilityMix: return L"Utility mix";
        case utilityFilterResponse: return L"Utility response";
        case rackMix: return L"Rack mix";
        case rackBypass: return L"Bypass";
        case pumpOn: return L"Pump";
        case pumpBeats: return L"Pump division";
        case pumpDepth: return L"Pump depth";
        case pumpCurve: return L"Pump curve";
        case noteLatch: return L"Note Latch";
        case motionFilterAType: return L"Filter A type";
        case motionFilterBType: return L"Filter B type";
        case motionFilterACutoff: return L"Filter A cutoff";
        case motionFilterBCutoff: return L"Filter B cutoff";
        case motionFilterARes: return L"Filter A resonance";
        case motionFilterBRes: return L"Filter B resonance";
        case motionFilterAMix: return L"Filter A mix";
        case motionFilterBMix: return L"Filter B mix";
        case motionShaperType: return L"Shaper type";
        case motionShaperDrive: return L"Shaper drive";
        case motionShaperMix: return L"Shaper mix";
        default: {
            const auto name = specs[id].label;
            return {name.begin(),name.end()};
        }
    }
}

std::wstring format(ParamID id,float value) {
    value = std::isfinite(value) ? normalize(id,value) : 0.f;
    const auto steps = stepsFor(id);
    const int n = static_cast<int>(std::round(value * steps));
    if (const auto field = compressorField(id); field != CompressorParam::count) {
        if (field == CompressorParam::mode) return n ? L"Multiband" : L"Single";
        if (steps == 1) return n ? L"On" : L"Off";
        const auto& control = compressorControl(field);
        return decimal(control.plain(value)) + std::wstring(control.unit);
    }
    if (isOrder(id)) return std::to_wstring(n + 1);
    const auto module = std::ranges::find_if(modules,[id](const Module& m) { return m.power == id; });
    if (module != modules.end() && module->threeWay) {
        if (id == screamEnabled) return std::array{L"Bypass",L"Off",L"On"}[n];
        return std::array{L"Bypass",L"On",L"Off"}[n];
    }
    if (isDestinationControl(id)) {
        const auto destination = modulationDestination(value);
        return destination == rackParamCount ? L"None" : label(destination);
    }
    if (const auto i = lfoIndex(id); i >= 0) {
        switch (id-lfoStarts[i]) {
            case 0: return std::array{L"Free",L"Retrigger",L"One shot"}[n];
            case 1: return std::array{L"Sine",L"Triangle",L"Ramp up",L"Ramp down",L"Square"}[n];
            case 3: return decimal(.05 * std::exp2(9.*value)) + L" Hz";
            case 4: return std::array{L"1/32",L"1/16T",L"1/16",L"1/8T",L"1/8",L"1/8D",
                                      L"1/4",L"1/4D",L"1/2",L"1/2D",L"1 bar",L"2 bars"}[n];
            case 5: return std::to_wstring(std::lround(value*360.f)) + L" deg";
            default: break;
        }
    }
    if (const auto i = envIndex(id); i >= 0) {
        const auto field = id-envelopeStarts[i];
        if (field == 0 || field == 1 || field == 3)
            return std::to_wstring(std::lround(std::exp2(13.*value))) + L" ms";
    }
    switch (lfoField(id)) {
        case LfoOption::kind: return std::array{L"Basic",L"Sample & hold",L"Lorenz",L"Rössler",
            L"Drawn",L"XY path"}[n];
        case LfoOption::direction: return std::array{L"Forward",L"Reverse",L"Ping-pong"}[n];
        case LfoOption::delay: case LfoOption::rise: case LfoOption::smooth:
            return decimal(std::exp2(12.*value)-1.) + L" ms";
        case LfoOption::rateRange: return n ? L"Extended" : L"Standard";
        default: break;
    }
    if (envField(id) == EnvOption::hold) return decimal(std::exp2(13.*value)-1.) + L" ms";
    switch (matrixField(id)) {
        case MatrixField::source: case MatrixField::aux: return sourceName(n);
        case MatrixField::bipolar: return n ? L"Bipolar" : L"Unipolar";
        case MatrixField::bypass: return n ? L"Bypassed" : L"Enabled";
        default: break;
    }
    switch (id) {
        case pumpBeats: return std::array{L"1/32",L"1/16",L"1/8T",L"1/8",L"1/4",L"1/2"}[n];
        case echoInputMode: return std::array{L"Normal",L"Triggered",L"Roll"}[n];
        case echoDriveType: return std::array{L"Saved mode",L"Tube",L"Distortion",L"Overdrive",L"Limiter"}[n];
        case screamType: return std::array{L"Overdrive",L"Distortion",L"Fuzz",L"Tube",L"Tape",
            L"Feedback",L"Modulation",L"Warp",L"Digital",L"Scream"}[n];
        case screamBodyType: return std::wstring(1,static_cast<wchar_t>(L'A'+n));
        case screamLow: case screamMid: case screamHigh: return decimal(screamCutDecibels(value)) + L" dB";
        case limiterAttack: return std::array{L"Fast",L"Slow",L"Slower"}[n];
        case limiterRelease: return std::array{L"Fast",L"Slow",L"Auto"}[n];
        case imagerMonitor: return std::array{L"Both",L"Low",L"High"}[n];
        case phaserMonoInput: return n ? L"Left mono" : L"Stereo";
        case quartetStereo: return n ? L"Stereo" : L"Mono sum";
        case chorusMode: case chorus2Mode: return n ? L"Wet only" : L"Insert";
        case sweeperFlanger: return std::array{L"Dry gain",L"Phaser",L"Flanger"}[n];
        case sweeperLfoWave: return n ? L"Triangle" : L"Sine";
        case sweeperFreqCvSource: case echoFilterCvSource: case echoTriggerCvSource:
        case echoRollCvSource: case echoDelayCvSource:
            return std::array{L"Unplugged",L"LFO 1",L"LFO 2",L"Envelope"}[n];
        case audiomaticMode: return n ? L"Hi-Fi" : L"Tape";
        case rv7Algorithm: return std::array{L"Hall",L"Large Hall",L"Hall 2",L"Large Room",L"Medium Room",
            L"Small Room",L"Gated",L"Low Density",L"Stereo Echoes",L"Pan Room"}[n];
        case convolutionVariant: return std::array{L"MM05",L"MM07",L"MM08 / MM09"}[n];
        case bvVocoder: return n ? L"Vocoder" : L"EQ";
        case bvCenter: return n ? L"Centered" : L"Left";
        case bvFft: return n ? L"FFT" : L"Filter bank";
        case bvFreeze: return n ? L"Hold" : L"Live";
        case bvBands: return std::array{L"4",L"8",L"16",L"32"}[n];
        case ottCrossover: return std::array{L"Shrub",L"Xfer Classic",L"Xfer Clean"}[n];
        case motionFilterAType: case motionFilterBType:
            return std::array{L"LP12",L"BP12",L"Comb +",L"Comb -",L"AM"}[n];
        case motionShaperType: return std::array{L"Sine",L"Saturate",L"Clip",L"Quantize",L"Noise"}[n];
        case delaySteps: return std::to_wstring(n+1) + (n ? L" steps" : L" step");
        case delayTime: return std::to_wstring(1+std::lround(1999.f*value)) + L" ms";
        case bodeRange: return decimal(bodeRanges[n]) + L" Hz";
        case bodeDelay: return decimal(bodeMilliseconds(value)) + L" ms";
        case bodeDivision: return format(lfo1Division,value);
        case bodeLevel: return decimal((value-.5)*48.) + L" dB";
        case utilityBassFreq: return decimal(utilityFrequency(id,value)) + L" Hz";
        case utilityHighpass: return value == 0.f ? L"Off" : decimal(utilityFrequency(id,value)) + L" Hz";
        case utilityLowpass: return value == 1.f ? L"Off" : decimal(utilityFrequency(id,value)) + L" Hz";
        case utilityWidth: return decimal(value*800.) + L"%";
        case utilityLevel: return value == 0.f ? L"Mute" : decimal(20.*std::log10(utilityGain(value))) + L" dB";
        case utilityFilterResponse: return n ? L"Steep" : L"Legacy";
        default: break;
    }
    if (steps == 1) return n ? L"On" : L"Off";
    if (steps > 1 && steps < 64) return std::to_wstring(n);
    return std::to_wstring(static_cast<int>(std::round(100.f * (isBipolar(id) ? 2.f * value - 1.f : value)))) + L"%";
}

namespace {
constexpr int blockSize = InsertEffects::blockSize;
constexpr int32 stateMagic = 0x4b525852; // RXRK
constexpr int32 stateVersion = 5;

bool readState(IBStream* stream, State& state) {
    if (!stream) return false;
    IBStreamer reader(stream,kLittleEndian);
    int32 magic{},version{},count{};
    if (!reader.readInt32(magic) || !reader.readInt32(version) || !reader.readInt32(count) ||
        magic != stateMagic || !((version == 1 && count == legacyParamCount) ||
                                (version == 2 && count == version2ParamCount) ||
                                (version == 3 && count == version3ParamCount) ||
                                (version == 4 && count == version4ParamCount) ||
                                (version == stateVersion && count == rackParamCount)))
        return false;
    state = initialState();
    if (version < 5) state[utilityFilterResponse] = 0.f;
    for (ParamID id = 0; id < static_cast<ParamID>(count); ++id) {
        float value{};
        if (!reader.readFloat(value) || !std::isfinite(value)) return false;
        if ((isExposed(id) || isImportedField(id)) && !isMidiValue(id)) {
            const auto normalized = normalize(id,value);
            const auto target = isDestinationControl(id) ? modulationDestination(normalized) : rackParamCount;
            state[id] = version < 4 && target >= compressorsStart && target < version4ParamCount ? 0.f : normalized;
        }
    }
    if (version == 1)
        for (int i=0; i<lfoCount; ++i) state[lfoOption(i,LfoOption::anchor)] = 0.f;
    return true;
}

bool writeState(IBStream* stream,const State& state) {
    IBStreamer writer(stream,kLittleEndian);
    if (!writer.writeInt32(stateMagic) || !writer.writeInt32(stateVersion) ||
        !writer.writeInt32(rackParamCount))
        return false;
    for (ParamID id=0; id<rackParamCount; ++id) {
        const float value = isMidiValue(id) ? (id == midiBend ? .5f : id == midiExpression ? 1.f : 0.f)
                                            : state[id];
        if (!writer.writeFloat(value)) return false;
    }
    return true;
}

// The audio thread owns DSP state. The two exchanges have one writer each,
// so a host save can race automation or a project restore without torn state.
class StateExchange {
public:
    explicit StateExchange(const State& initial) { publish(initial); }

    void publish(const State& state) {
        revision_.fetch_add(1);
        for (std::size_t i = 0; i < state.size(); ++i) values_[i].store(state[i]);
        revision_.fetch_add(1);
    }
    std::uint64_t revision() const { return revision_.load(); }
    bool read(State& state,std::uint64_t revision) const {
        if ((revision & 1u) != 0u) return false;
        for (std::size_t i = 0; i < state.size(); ++i) state[i] = values_[i].load();
        return revision == revision_.load();
    }
    State snapshot() const {
        State state;
        while (!read(state,revision())) {}
        return state;
    }
private:
    std::array<std::atomic<float>,rackParamCount> values_ {};
    std::atomic<std::uint64_t> revision_ {0};
};

std::filesystem::path resourcesDirectory() {
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&processorUid), &module))
        return {};
    std::array<wchar_t,32768> path {};
    const auto length = GetModuleFileNameW(module,path.data(),static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    return std::filesystem::path(path.data()).parent_path().parent_path() / L"Resources";
}

class Processor final : public AudioEffect {
public:
    Processor() {
        setControllerClass(controllerUid);
        processContextRequirements.needTempo();
        processContextRequirements.needProjectTimeMusic();
        processContextRequirements.needTransportState();
    }
    static FUnknown* create(void*) { return static_cast<IAudioProcessor*>(new Processor); }

    tresult PLUGIN_API initialize(FUnknown* context) override {
        const auto result = AudioEffect::initialize(context);
        if (result != kResultOk) return result;
        addAudioInput(STR16("Stereo Input"),SpeakerArr::kStereo);
        addAudioInput(STR16("Vocoder Modulator"),SpeakerArr::kStereo,kAux,0);
        addAudioOutput(STR16("Stereo Output"),SpeakerArr::kStereo);
        addEventInput(STR16("Modulation MIDI"),16);
        return kResultOk;
    }
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* inputs,int32 nin,
                                         SpeakerArrangement* outputs,int32 nout) override {
        if (!inputs || !outputs || nin < 1 || nin > 2 || nout != 1 ||
            inputs[0] != SpeakerArr::kStereo || outputs[0] != SpeakerArr::kStereo ||
            (nin == 2 && inputs[1] != SpeakerArr::kStereo && inputs[1] != SpeakerArr::kMono))
            return kResultFalse;
        SpeakerArrangement arranged[]{SpeakerArr::kStereo,nin == 2 ? inputs[1] : SpeakerArr::kStereo};
        return AudioEffect::setBusArrangements(arranged,2,outputs,nout);
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override {
        return size == kSample32 || size == kSample64 ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
        if (!std::isfinite(setup.sampleRate) || setup.sampleRate < 8000 || setup.sampleRate > 384000)
            return kInvalidArgument;
        sampleRate_ = setup.sampleRate;
        const auto resources = resourcesDirectory();
        inserts_.prepare(sampleRate_,resources / L"Theatre Rear");
        importedCv_.prepare(sampleRate_,resources / L"ImportedCv.grc");
        bode_.prepare(sampleRate_);
        for (auto& instance : compressors_) instance.prepare(sampleRate_);
        return AudioEffect::setupProcessing(setup);
    }
    tresult PLUGIN_API setActive(TBool active) override {
        if (active) reset();
        return AudioEffect::setActive(active);
    }
    uint32 PLUGIN_API getLatencySamples() override { return blockSize; }
    uint32 PLUGIN_API getTailSamples() override { return kInfiniteTail; }

    tresult PLUGIN_API setState(IBStream* stream) override {
        State state;
        if (!readState(stream,state)) return kResultFalse;
        const std::scoped_lock lock(loadMutex_);
        requested_.publish(state);
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream* stream) override {
        if (!stream) return kInvalidArgument;
        const auto pending = requested_.revision();
        const auto state = (pending != applied_.load() ? requested_ : published_).snapshot();
        return writeState(stream,state) ? kResultOk : kResultFalse;
    }

    tresult PLUGIN_API notify(IMessage* message) override {
        if (!message || !FIDStringsEqual(message->getMessageID(),presetMessage))
            return AudioEffect::notify(message);
        const void* bytes{};
        uint32 size{};
        BufferStream state;
        auto* attributes = message->getAttributes();
        if (!attributes || attributes->getBinary(presetBytes,bytes,size) != kResultOk ||
            !readBuffer(state,bytes,size))
            return kResultFalse;
        return setState(&state);
    }

    tresult PLUGIN_API process(ProcessData& data) override {
        bool restored = false;
        const auto revision = requested_.revision();
        if (revision != applied_.load()) {
            State next;
            if (requested_.read(next,revision)) {
                values_ = next;
                modulation_ = {};
                resetCompressors();
                importedCv_.reset();
                restored = true;
            }
        }
        bool changed;
        if (data.symbolicSampleSize == kSample32)
            changed = render<Sample32>(data);
        else if (data.symbolicSampleSize == kSample64)
            changed = render<Sample64>(data);
        else return kResultFalse;
        if (changed || restored) published_.publish(values_);
        if (restored) applied_.store(revision);
        return kResultOk;
    }

private:
    struct Edit {
        IParamValueQueue* queue{};
        int32 next{}, count{}, offset{};
        ParamValue value{};
        void advance() {
            while (next < count) {
                if (queue->getPoint(next++,offset,value) == kResultTrue) {
                    offset = std::max(offset,0);
                    return;
                }
            }
            offset = std::numeric_limits<int32>::max();
        }
    };

    void reset() {
        inserts_.reset();
        bode_.reset();
        utility_.reset();
        resetCompressors();
        noteOn_ = {};
        input_ = {};
        output_ = {};
        dry_ = {};
        modulator_ = {};
        offset_ = 0;
        previousMix_ = -1;
        bandwidthPhase_ = 0;
        wasPlaying_ = false;
        hasAux_ = false;
        clock_ = {};
        performance_.reset();
        importedCv_.reset();
        modulation_ = {};
    }

    void resetCompressors() {
        for (auto& instance : compressors_) instance.reset();
        compressorActive_.fill(false);
        compressorRevision_.fill(0.f);
    }

    template<class Sample>
    static Sample** channels(AudioBusBuffers& bus) {
        if constexpr (std::is_same_v<Sample,Sample32>) return bus.channelBuffers32;
        else return bus.channelBuffers64;
    }
    template<class Sample>
    static double readSample(AudioBusBuffers* bus,int32 lane,int32 i) {
        if (!bus || lane >= bus->numChannels || (bus->silenceFlags & (uint64{1} << lane))) return 0.;
        auto** ptr = channels<Sample>(*bus);
        if (!ptr || !ptr[lane]) return 0.;
        const double value = ptr[lane][i];
        return std::isfinite(value) ? value : 0.;
    }
    static float pump(const State& state,double beat) {
        if (state[pumpOn] < .5f) return 1.f;
        const auto division = beats[static_cast<std::size_t>(std::round(state[pumpBeats] * (beats.size() - 1)))];
        const auto cycles = beat / division;
        const float phase = static_cast<float>(cycles - std::floor(cycles));
        // One millisecond-scale descent eliminates the reset click on the beat.
        const float edge = std::min(1.f,phase / .02f);
        const float recovery = std::pow(phase,.35f + 3.65f * state[pumpCurve]);
        return 1.f - state[pumpDepth] * edge * (1.f - recovery);
    }

    template<class Sample> bool render(ProcessData& data) {
        std::array<Edit,rackParamCount> queues {};
        std::array<ParamID,rackParamCount> active {};
        std::size_t queueCount{};
        if (auto* changes = data.inputParameterChanges) {
            for (int32 i=0; i<changes->getParameterCount(); ++i) {
                auto* queue = changes->getParameterData(i);
                if (!queue || !isExposed(queue->getParameterId())) continue;
                const auto id = queue->getParameterId();
                auto& edit = queues[id];
                if (!edit.queue) active[queueCount++] = id;
                edit = {queue,0,queue->getPointCount(),0,0};
                edit.advance();
            }
        }
        bool changed = false;
        std::bitset<paramCount> mappedTargets;
        const auto update = [&](int32 sample) {
            std::bitset<paramCount> directTargets;
            std::array<bool,rackMacroSources.size()> editedSources{};
            for (std::size_t i=0; i<queueCount; ++i) {
                const auto id = active[i];
                auto& e = queues[id];
                while (e.offset <= sample) {
                    if (id == midiPanic) {
                        performance_.stopMidi();
                        values_[midiSustain] = 0.f;
                    } else if (std::isfinite(e.value)) {
                        values_[id] = normalize(id,e.value);
                        if (id < paramCount) directTargets.set(id);
                        if (values_[rackRoute1] > 0.f) {
                            for (std::size_t source=0; source<rackMacroSources.size(); ++source)
                                editedSources[source] |= id == importedSource(rackMacroSources[source]);
                        }
                        changed = true;
                    }
                    e.advance();
                }
            }
            if (std::ranges::any_of(editedSources,[](bool value) { return value; })) {
                Parameters core;
                std::copy_n(values_.begin(),core.size(),core.begin());
                for (std::size_t index=0; index<editedSources.size(); ++index) {
                    if (!editedSources[index]) continue;
                    const auto source = rackMacroSources[index];
                    applyRackMacro(core,source,importedPosition(source,values_[importedSource(source)]),
                        [&](Param target,float value) {
                            const bool exposed = isExposed(target);
                            if (!exposed && !(values_[soundSource] >= .5f && isImportedCvControl(target))) return;
                            if (!directTargets[target]) values_[target] = normalize(target,value);
                            if (exposed) mappedTargets.set(target);
                        });
                }
            }
        };
        const auto publishMappedTargets = [&] {
            auto* changes = data.outputParameterChanges;
            if (!changes || mappedTargets.none()) return;
            const auto offset = std::max(0,data.numSamples-1);
            for (ParamID target=0; target<paramCount; ++target) {
                if (!mappedTargets[target]) continue;
                int32 queue{},point{};
                if (auto* output = changes->addParameterData(target,queue))
                    output->addPoint(offset,values_[target],point);
            }
        };
        if (data.numSamples <= 0) {
            update(std::numeric_limits<int32>::max()-1);
            publishMappedTargets();
            return changed;
        }
        auto* main = data.inputs && data.numInputs > 0 ? &data.inputs[0] : nullptr;
        auto* aux = data.inputs && data.numInputs > 1 && getAudioInput(1)->isActive() ? &data.inputs[1] : nullptr;
        auto* outputBus = data.outputs && data.numOutputs > 0 ? &data.outputs[0] : nullptr;
        auto** out = outputBus ? channels<Sample>(*outputBus) : nullptr;
        uint64 silent = 3;
        const auto* context = data.processContext;
        const double bpm = context && (context->state & ProcessContext::kTempoValid) &&
            std::isfinite(context->tempo) ? std::clamp(context->tempo,1.,999.) : 120.;
        const bool playing = context && (context->state & ProcessContext::kPlaying);
        if (wasPlaying_ && !playing) {
            performance_.stopMidi();
            values_[midiSustain] = 0.f;
        }
        wasPlaying_ = playing;
        const auto hostBeat = playing && (context->state & ProcessContext::kProjectTimeMusicValid) &&
            std::isfinite(context->projectTimeMusic) ? std::optional{std::clamp(context->projectTimeMusic,-1.e12,1.e12)}
                                                   : std::nullopt;
        const auto delta = bpm / (60. * sampleRate_);
        if (hostBeat) bandwidthPhase_ = *hostBeat;
        const auto first = offset_ ? blockSize - offset_ : 0;
        clock_.beginCallback(sampleRate_,bpm,playing,hostBeat,data.numSamples,first);
        Event event {};
        int32 eventIndex = 0;
        const auto* events = data.inputEvents;
        const int32 eventCount = events ? data.inputEvents->getEventCount() : 0;
        const auto nextEvent = [&] {
            while (eventIndex < eventCount)
                if (data.inputEvents->getEvent(eventIndex++,event) == kResultOk) return;
            event.sampleOffset = std::numeric_limits<int32>::max();
        };
        nextEvent();
        for (int32 i=0; i<data.numSamples; ++i) {
            update(i);
            if (offset_ == 0) performance_.configure(values_,modulation_,sampleRate_,delta);
            noteOn_[offset_] = false;
            while (event.sampleOffset <= i) {
                noteOn_[offset_] = noteOn_[offset_] || (event.type == Event::kNoteOnEvent && event.noteOn.velocity > 0.f);
                performance_.note(event);
                nextEvent();
            }
            const double left = readSample<Sample>(main,0,i);
            const double right = readSample<Sample>(main,1,i);
            const double external = aux && aux->numChannels > 1 ?
                .5 * readSample<Sample>(aux,0,i) + .5 * readSample<Sample>(aux,1,i) :
                readSample<Sample>(aux,0,i);
            performance_.tick(values_,bandwidthPhase_,std::max(std::abs(left),std::abs(right)),std::abs(external));
            if (offset_ == 0) {
                sliceTempo_ = bpm;
                sliceBeat_ = bandwidthPhase_;
                sliceControls_ = values_;
                performance_.route(values_,modulation_);
                for (ParamID id=0; id<modulation_.size(); ++id)
                    if (modulation_[id] != 0.f) sliceControls_[id] = normalize(id,values_[id]+modulation_[id]);
                sliceClock_ = clock_.nextSlice();
            }

            const float normalizedMix = std::clamp(values_[rackMix]+modulation_[rackMix],0.f,1.f);
            if (previousMix_ < 0) previousMix_ = values_[rackBypass] < .5f ? normalizedMix : 0.f;
            const float targetMix = values_[rackBypass] < .5f ? normalizedMix : 0.f;
            previousMix_ += std::clamp(targetMix - previousMix_,-1.f / 64.f,1.f / 64.f);
            for (int32 lane=0; lane<2; ++lane) {
                const auto value = output_[offset_][lane];
                if (value != 0.) silent &= ~(uint64{1} << lane);
                if (out && lane < outputBus->numChannels && out[lane]) out[lane][i] = static_cast<Sample>(value);
            }
            const auto bounded = [](double sample) { return static_cast<float>(std::clamp(sample,-64.,64.)); };
            input_[offset_].main = {bounded(left),bounded(right)};
            input_[offset_].mainActive = left != 0. || right != 0.;
            if (noteOn_[offset_] && values_[soundSource] >= .5f) importedCv_.noteOn();
            if (offset_ == 0) {
                auto cv = performance_.cv(values_);
                if (sliceControls_[soundSource] >= .5f) {
                    const auto imported = importedCv_.tick(sliceControls_,sliceClock_);
                    cv.modA = imported.modA;
                    cv.modB = imported.modB;
                }
                input_.front().cv = cv;
            }
            dry_[offset_] = {left,right};
            mix_[offset_] = previousMix_;
            pump_[offset_] = pump(sliceControls_,bandwidthPhase_);
            bandwidthPhase_ += delta;
            modulator_[offset_] = bounded(external);
            hasAux_ = hasAux_ || aux != nullptr;
            if (++offset_ == blockSize) {
                renderSlice();
                offset_ = 0;
            }
        }
        if (outputBus) outputBus->silenceFlags = silent;
        publishMappedTargets();
        return changed;
    }

    void renderBode(std::span<float,blockSize> left,std::span<float,blockSize> right) {
        const auto& s = sliceControls_;
        const BodeFrequencyShifter::Controls controls {
            s[bodeMono] > .5f,s[bodeSync] > .5f,2.*s[bodeShift]-1.,
            bodeRanges[std::lround(s[bodeRange]*stepsFor(bodeRange))],2.*s[bodeDirection]-1.,s[bodeWidth],
            bodeMilliseconds(s[bodeDelay]),lfoDivisions[std::lround(s[bodeDivision]*stepsFor(bodeDivision))],
            s[bodeFeedback],2.*s[bodeBalance]-1.,s[bodeBlur],s[bodeMix],(s[bodeLevel]-.5)*48.
        };
        std::size_t start = 0;
        if (s[bodeRetrigger] > .5f) {
            for (std::size_t i=0; i<noteOn_.size(); ++i) {
                if (!noteOn_[i]) continue;
                if (i > start) bode_.processBlock(left.subspan(start,i-start),right.subspan(start,i-start),controls,sliceTempo_);
                bode_.retrigger();
                start = i;
            }
        }
        bode_.processBlock(left.subspan(start),right.subspan(start),controls,sliceTempo_);
    }

    void renderUtility(std::span<float,blockSize> left,std::span<float,blockSize> right) {
        const auto& s = sliceControls_;
        utility_.process(left,right,{s[utilityInvertL] > .5f,s[utilityInvertR] > .5f,s[utilityBassMono] > .5f,
            utilityFrequency(utilityBassFreq,s[utilityBassFreq]),
            s[utilityHighpass] == 0.f ? 0. : utilityFrequency(utilityHighpass,s[utilityHighpass]),
            s[utilityLowpass] == 1.f ? 0. : utilityFrequency(utilityLowpass,s[utilityLowpass]),
            8.*s[utilityWidth],2.*s[utilityBalance]-1.,
            utilityGain(s[utilityLevel]),s[utilityMix],s[utilityFilterResponse] > .5f},sampleRate_);
    }

    void renderSlice() {
        Parameters p;
        std::copy_n(sliceControls_.begin(),p.size(),p.begin());
        p[soundSource] = 0.f;
        std::array<Stereo,blockSize> wet;
        const auto aux = hasAux_ ? std::span<const float>(modulator_) : std::span<const float>{};
        using Extra = InsertEffects::ExtraInsert;
        std::array<Extra,2+compressorCount> external;
        struct CompressorSlice {
            RackCompressor* instance;
            RackCompressor::Controls controls;
        };
        std::array<CompressorSlice,compressorCount> compressorSlices;
        std::size_t count = 0;
        if (sliceControls_[bodeOn] > .5f) {
            external[count++] = {sliceControls_[bodeOrder],this,[](void* self,auto left,auto right) {
                static_cast<Processor*>(self)->renderBode(left,right);
            }};
        } else {
            bode_.reset();
        }
        if (sliceControls_[utilityOn] > .5f) {
            external[count++] = {sliceControls_[utilityOrder],this,[](void* self,auto left,auto right) {
                static_cast<Processor*>(self)->renderUtility(left,right);
            }};
        } else {
            utility_.reset();
        }
        for (int slot=0; slot<compressorCount; ++slot) {
            using Key = CompressorParam;
            const auto value = [&](Key key) { return sliceControls_[compressorParam(slot,key)]; };
            const auto enabled = value(Key::present) >= .5f && value(Key::power) >= .5f;
            const auto revision = value(Key::revision);
            if (compressorRevision_[slot] != revision) {
                // Hosts may coalesce remove and re-add before processing a slice.
                compressors_[slot].reset();
                compressorActive_[slot] = false;
                compressorRevision_[slot] = revision;
            }
            if (!enabled) {
                if (compressorActive_[slot]) compressors_[slot].reset();
                compressorActive_[slot] = false;
                continue;
            }
            compressorActive_[slot] = true;
            const auto read = [&](Key key) { return compressorControl(key).plain(value(key)); };
            auto& frame = compressorSlices[slot];
            frame = {&compressors_[slot],{
                .mode = static_cast<int>(value(Key::mode) >= .5f), .thresholdDb = read(Key::threshold),
                .ratio = read(Key::ratio), .attackMs = read(Key::attack), .releaseMs = read(Key::release),
                .gainDb = read(Key::gain), .lowHz = read(Key::low), .belowRatio = read(Key::below),
                .highHz = read(Key::high), .bandGainDb = {read(Key::lowGain),read(Key::midGain),read(Key::highGain)},
                .mix = value(Key::mix)
            }};
            const auto& module = modules[fixedModules.size()+slot];
            external[count++] = {rackPosition(module,value(Key::order)),&frame,[](void* raw,auto left,auto right) {
                const auto& slice = *static_cast<CompressorSlice*>(raw);
                slice.instance->process(left,right,slice.controls);
            }};
        }
        // Initial array order is ParamID order. Keep that order on tied positions.
        for (std::size_t i=1; i<count; ++i) {
            const auto entry = external[i];
            auto j = i;
            while (j > 0 && entry.position < external[j-1].position) {
                external[j] = external[j-1];
                --j;
            }
            external[j] = entry;
        }
        inserts_.processBlock(input_,wet,p,sliceTempo_,sliceBeat_,{},&sliceClock_,nullptr,{},aux,
                              std::span(external).first(count));
        const bool active = std::ranges::any_of(modules,[&](const auto& module) {
            return sliceControls_[module.power] > 0.f &&
                (module.present == paramCount || sliceControls_[module.present] >= .5f);
        });
        for (std::size_t n = 0; n < output_.size(); ++n) {
            const std::array samples {wet[n].left,wet[n].right};
            const double mix = mix_[n];
            for (std::size_t lane = 0; lane < samples.size(); ++lane) {
                const double dry = dry_[n][lane];
                const auto wetSample = std::isfinite(samples[lane]) ?
                    std::clamp(samples[lane]*pump_[n],-1.f,1.f) : 0.f;
                output_[n][lane] = !active || mix == 0. ? dry : std::lerp(dry,static_cast<double>(wetSample),mix);
            }
        }
        hasAux_ = false;
    }

    InsertEffects inserts_;
    ImportedCv importedCv_;
    BodeFrequencyShifter bode_;
    Utility utility_;
    std::array<RackCompressor,compressorCount> compressors_;
    std::array<bool,compressorCount> compressorActive_{};
    std::array<float,compressorCount> compressorRevision_{};
    Performance performance_;
    ModOffsets modulation_ {};
    PhaserRackClock clock_;
    PhaserTempoFrame sliceClock_;
    double sampleRate_ = 48000., sliceTempo_ = 120., sliceBeat_ = 0., bandwidthPhase_ = 0.;
    State values_ = initialState(), sliceControls_ {};
    StateExchange requested_ {values_}, published_ {values_};
    std::mutex loadMutex_;
    std::atomic<std::uint64_t> applied_ {2};
    std::array<Engine::Output,blockSize> input_ {};
    std::array<std::array<double,2>,blockSize> dry_ {}, output_ {};
    std::array<float,blockSize> mix_ {}, pump_ {}, modulator_ {};
    std::array<bool,blockSize> noteOn_ {};
    int offset_ = 0;
    float previousMix_ = -1.f;
    bool hasAux_ = false;
    bool wasPlaying_ = false;
};
}

namespace {
std::filesystem::path userPresetDirectory() {
    PWSTR documents{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents,0,nullptr,&documents))) return {};
    const std::filesystem::path root(documents);
    CoTaskMemFree(documents);
    return root / L"VST3 Presets" / L"Riddm Rack" / L"Riddm Rack";
}

std::wstring presetKey(const std::filesystem::path& file,const std::filesystem::path& root) {
    if (root.empty()) return {};
    const auto normalized = file.lexically_normal();
    auto part = normalized.begin();
    for (const auto& folder : root) {
        if (part == normalized.end() || _wcsicmp(part->c_str(),folder.c_str()) != 0) return {};
        ++part;
    }
    if (part == normalized.end()) return {};
    std::filesystem::path relative;
    for (; part != normalized.end(); ++part) relative /= *part;
    const auto group = relative.parent_path().generic_wstring();
    return (group.empty() ? L"." : group) + L"/" + relative.stem().wstring();
}

bool writeCursor(IBStream* stream,const std::wstring& key) {
    IBStreamer writer(stream,kLittleEndian);
    if (key.size() > 1024 || !writer.writeInt32(presetCursorMagic) ||
        !writer.writeInt32(static_cast<int32>(key.size()))) return false;
    for (const auto ch : key)
        if (!writer.writeInt16u(static_cast<uint16>(ch))) return false;
    return true;
}

bool replacePresetFile(const std::filesystem::path& path,MemoryStream& bytes) {
    GUID guid{};
    wchar_t unique[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid,unique,std::size(unique))) return false;
    const auto temp = path.parent_path() / (std::wstring(unique) + L".tmp");
    const auto handle = CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    const auto size = static_cast<DWORD>(bytes.getSize());
    DWORD written{};
    const bool ready = WriteFile(handle,bytes.getData(),size,&written,nullptr) &&
        written == size && FlushFileBuffers(handle);
    CloseHandle(handle);
    if (ready && MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temp.c_str());
    return false;
}
}

bool Controller::refreshPresets() {
    const auto less = [](const std::wstring& a,const std::wstring& b) { return _wcsicmp(a.c_str(),b.c_str()) < 0; };
    std::map<std::wstring,FactoryPreset,decltype(less)> catalog;
    const auto scan = [&](const std::filesystem::path& root,const wchar_t* rootLabel) {
        if (root.empty()) return;
        std::error_code scanError;
        for (std::filesystem::recursive_directory_iterator file(root,
                 std::filesystem::directory_options::skip_permission_denied,scanError), end;
             file != end && !scanError; file.increment(scanError)) {
            std::error_code fileError;
            if (!file->is_regular_file(fileError)) continue;
            const auto& path = file->path();
            if (_wcsicmp(path.extension().c_str(),L".vstpreset") != 0) continue;
            const auto key = presetKey(path,root);
            if (key.empty() || key.size() > 1024) continue;
            auto group = path.parent_path().lexically_relative(root).generic_wstring();
            if (group == L".") group = rootLabel;
            catalog.insert_or_assign(key,FactoryPreset{path,path.stem().wstring(),std::move(group),key});
        }
    };
    const auto resources = resourcesDirectory();
    if (!resources.empty()) scan(resources / L"Presets",L"Factory Presets");
    // A user copy at the same relative path takes precedence over the bundled copy.
    scan(userPresetDirectory(),L"User Presets");
    std::vector<FactoryPreset> latest;
    latest.reserve(catalog.size());
    for (auto& entry : catalog) latest.push_back(std::move(entry.second));
    if (presets_ == latest) return false;
    presets_ = std::move(latest);
    ++presetRevision_;
    return true;
}

int Controller::currentFactoryPreset() const {
    const auto found = std::ranges::find_if(presets_,[&](const auto& preset) {
        return _wcsicmp(preset.key.c_str(),presetKey_.c_str()) == 0;
    });
    return found == presets_.end() ? -1 : static_cast<int>(found - presets_.begin());
}

Controller::Controller() = default;
Controller::~Controller() = default;

tresult PLUGIN_API Controller::terminate() {
    parkedEditor_.reset();
    return EditController::terminate();
}

tresult PLUGIN_API Controller::initialize(FUnknown* context) {
    const auto result = EditController::initialize(context);
    if (result != kResultOk) return result;
    const auto defaults = initialState();
    std::copy_n(defaults.begin(),importedRoutes_.size(),importedRoutes_.begin());
    for (ParamID id = 0; id < rackParamCount; ++id) {
        if (!isExposed(id)) continue;
        String128 title;
        const auto name = label(id);
        UString(title,128).fromAscii(std::string(name.begin(),name.end()).c_str());
        const auto compressor = compressorField(id);
        const bool hidden = isMidiValue(id) || compressor == CompressorParam::present || compressor == CompressorParam::revision;
        const int32 flags = ParameterInfo::kCanAutomate | (id == rackBypass ? ParameterInfo::kIsBypass : 0)
            | (hidden ? ParameterInfo::kIsHidden : 0);
        parameters.addParameter(title,nullptr,stepsFor(id),defaults[id],flags,id);
    }
    return kResultOk;
}

tresult PLUGIN_API Controller::setComponentState(IBStream* stream) {
    State state;
    if (!readState(stream,state)) return kResultFalse;
    adoptState(state);
    presetKey_.clear();
    return kResultOk;
}

void Controller::adoptState(const State& state) {
    std::copy_n(state.begin(),importedRoutes_.size(),importedRoutes_.begin());
    for (ParamID id=0; id<rackParamCount; ++id)
        if (isExposed(id)) EditController::setParamNormalized(id,state[id]);
}

tresult PLUGIN_API Controller::setState(IBStream* stream) {
    if (!stream) return kInvalidArgument;
    IBStreamer reader(stream,kLittleEndian);
    int32 magic{}, length{};
    if (!reader.readInt32(magic) || magic != presetCursorMagic ||
        !reader.readInt32(length) || length < 0 || length > 1024)
        return kResultFalse;
    std::wstring key(static_cast<std::size_t>(length),L'\0');
    for (auto& ch : key) {
        uint16 value{};
        if (!reader.readInt16u(value)) return kResultFalse;
        ch = static_cast<wchar_t>(value);
    }
    presetKey_ = std::move(key);
    return kResultOk;
}

tresult PLUGIN_API Controller::getState(IBStream* stream) {
    if (!stream) return kInvalidArgument;
    return writeCursor(stream,presetKey_) ? kResultOk : kResultFalse;
}

bool Controller::loadFactoryPreset(std::size_t index) {
    if (index >= presets_.size()) return false;
    std::ifstream input(presets_[index].path,std::ios::binary | std::ios::ate);
    const auto size = input ? static_cast<std::streamoff>(input.tellg()) : 0;
    if (size < 48 || size > 1024 * 1024) return false;
    std::vector<char> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    BufferStream file;
    if (!input.read(bytes.data(),size) || !readBuffer(file,bytes.data(),bytes.size())) return false;
    PresetFile preset(&file);
    if (!preset.readChunkList() || preset.getClassID() != processorUid) return false;
    const auto* chunk = preset.getEntry(kComponentState);
    if (!chunk || chunk->offset < 48 || chunk->offset > size || chunk->size <= 0 || chunk->size > size - chunk->offset)
        return false;
    ReadOnlyBStream component(&file,chunk->offset,chunk->size);
    State state;
    if (!readState(&component,state)) return false;
    const auto message = owned(allocateMessage());
    if (!message || !message->getAttributes()) return false;
    message->setMessageID(presetMessage);
    if (message->getAttributes()->setBinary(presetBytes,bytes.data()+chunk->offset,static_cast<uint32>(chunk->size))
            != kResultOk || sendMessage(message) != kResultOk)
        return false;
    adoptState(state);
    presetKey_ = presets_[index].key;
    if (auto* handler = getComponentHandler()) {
        handler->restartComponent(kParamValuesChanged);
        if (FUnknownPtr<IComponentHandler2> change{handler}) change->setDirty(true);
    }
    return true;
}

bool Controller::savePresetAs(void* owner) {
    const auto userRoot = userPresetDirectory();
    std::error_code error;
    if (!userRoot.empty()) std::filesystem::create_directories(userRoot,error);
    std::array<wchar_t,32768> file{};
    const auto window = static_cast<HWND>(owner);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.lpstrFilter = L"Riddm Rack preset (*.vstpreset)\0*.vstpreset\0\0";
    dialog.lpstrFile = file.data();
    dialog.nMaxFile = static_cast<DWORD>(file.size());
    dialog.lpstrInitialDir = userRoot.empty() || error ? nullptr : userRoot.c_str();
    dialog.lpstrTitle = L"Save Riddm Rack Preset";
    dialog.lpstrDefExt = L"vstpreset";
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetSaveFileNameW(&dialog)) return false;

    const std::filesystem::path path(file.data());
    auto state = initialState();
    for (ParamID id=0; id<rackParamCount; ++id) {
        if (isExposed(id)) state[id] = normalize(id,getParamNormalized(id));
        else if (isImportedField(id)) state[id] = importedRoutes_[id];
    }
    const auto resources = resourcesDirectory();
    auto key = presetKey(path,userRoot);
    if (key.empty() && !resources.empty()) key = presetKey(path,resources / L"Presets");
    MemoryStream component,cursor,encoded;
    if (_wcsicmp(path.extension().c_str(),L".vstpreset") != 0 ||
        !writeState(&component,state) || !writeCursor(&cursor,key) ||
        component.seek(0,IBStream::kIBSeekSet,nullptr) != kResultOk ||
        cursor.seek(0,IBStream::kIBSeekSet,nullptr) != kResultOk ||
        !PresetFile::savePreset(&encoded,processorUid,&component,&cursor) || !replacePresetFile(path,encoded)) {
        MessageBoxW(window,L"Could not save the Riddm Rack preset. Choose a writable folder and a .vstpreset filename.",
            L"Riddm Rack",MB_OK | MB_ICONERROR);
        return false;
    }
    presetKey_ = std::move(key);
    refreshPresets();
    if (auto* handler = getComponentHandler()) {
        if (FUnknownPtr<IComponentHandler2> change{handler}) change->setDirty(true);
    }
    return true;
}

tresult PLUGIN_API Controller::getParamStringByValue(ParamID id,ParamValue value,String128 text) {
    if (!isExposed(id) || !std::isfinite(value)) return kResultFalse;
    const auto display = format(id,normalize(id,value));
    UString(text,128).fromAscii(std::string(display.begin(),display.end()).c_str());
    return kResultOk;
}

tresult PLUGIN_API Controller::getParamValueByString(ParamID id,TChar* source,ParamValue& value) {
    if (!isExposed(id) || !source) return kResultFalse;
    char ascii[128] {};
    UString128(source).toAscii(ascii,128);
    std::wstring text(ascii,ascii+std::strlen(ascii));
    const auto first = text.find_first_not_of(L" \t");
    if (first == std::wstring::npos) return kResultFalse;
    text = text.substr(first,text.find_last_not_of(L" \t")-first+1);
    if (((id == utilityHighpass || id == utilityLowpass) && _wcsicmp(text.c_str(),L"Off") == 0) ||
        (id == utilityLevel && _wcsicmp(text.c_str(),L"Mute") == 0)) {
        value = id == utilityLowpass ? 1. : 0.;
        return kResultOk;
    }
    const int steps = stepsFor(id);
    if ((steps > 0 && steps < 64) || isDestinationControl(id)) {
        for (int i=0; i<=steps; ++i) {
            const auto normalized = static_cast<float>(i)/steps;
            if (_wcsicmp(text.c_str(),format(id,normalized).c_str()) == 0) {
                value = normalized;
                return kResultOk;
            }
        }
        return kResultFalse;
    }
    wchar_t* tail{};
    const double number = std::wcstod(text.c_str(),&tail);
    if (tail == text.c_str() || !std::isfinite(number)) return kResultFalse;
    while (*tail == L' ' || *tail == L'\t') ++tail;
    const auto hasUnit = [&](const wchar_t* unit) { return !*tail || _wcsicmp(tail,unit)==0; };
    if (const auto field = compressorField(id); field != CompressorParam::count) {
        const auto& control = compressorControl(field);
        const auto unit = control.unit;
        if (!hasUnit(unit.data()+(unit.starts_with(L" ") ? 1 : 0))) return kResultFalse;
        value = normalize(id,control.normalized(number));
        return kResultOk;
    }
    const auto env = envIndex(id), lfo = lfoIndex(id);
    const auto envControl = env < 0 ? envelopeLength : id-envelopeStarts[env];
    const auto lfoControl = lfo < 0 ? lfoLength : id-lfoStarts[lfo];
    const auto lfoSpecial = lfoField(id);
    double normalized;
    if (id >= utilityBassFreq && id <= utilityLowpass && hasUnit(L"Hz") && number > 0.) {
        const auto [start,end] = utilityFrequencyRanges[id-utilityBassFreq];
        normalized = std::log(number/start)/std::log(end/start);
    } else if (id == utilityLevel && hasUnit(L"dB"))
        normalized = .5*std::pow(10.,number/40.);
    else if (id == utilityWidth && hasUnit(L"%"))
        normalized = number/800.;
    else if (id == bodeLevel && hasUnit(L"dB"))
        normalized = .5+number/48.;
    else if (id == bodeDelay && hasUnit(L"ms"))
        normalized = (number-1.)/1999.;
    else if (id == delayTime && hasUnit(L"ms"))
        normalized = (number-1.)/1999.;
    else if ((lfoSpecial == LfoOption::delay || lfoSpecial == LfoOption::rise || lfoSpecial == LfoOption::smooth)
             && hasUnit(L"ms") && number >= 0.)
        normalized = std::log2(1.+number)/12.;
    else if (envField(id) == EnvOption::hold && hasUnit(L"ms") && number >= 0.)
        normalized = std::log2(1.+number)/13.;
    else if ((envControl == 0 || envControl == 1 || envControl == 3) && hasUnit(L"ms") && number > 0.)
        normalized = std::log2(number)/13.;
    else if (lfoControl == 3 && hasUnit(L"Hz") && number > 0.)
        normalized = std::log2(number/.05)/9.;
    else if (lfoControl == 5 && hasUnit(L"deg"))
        normalized = number/360.;
    else if (hasUnit(L"%"))
        normalized = isBipolar(id) ? .5+number/200. : number/100.;
    else return kResultFalse;
    value = normalize(id,normalized);
    return kResultOk;
}

tresult PLUGIN_API Controller::getMidiControllerAssignment(int32 bus,int16 channel,CtrlNumber number,ParamID& id) {
    if (bus != 0 || channel < 0 || channel >= 16) return kResultFalse;
    switch (number) {
        case kCtrlModWheel: id = midiWheel; break;
        case kPitchBend: id = midiBend; break;
        case kAfterTouch: id = midiPressure; break;
        case kCtrlBreath: id = midiBreath; break;
        case kCtrlExpression: id = midiExpression; break;
        case kCtrlSustainOnOff: id = midiSustain; break;
        case kCtrlAllNotesOff: case kCtrlAllSoundsOff: id = midiPanic; break;
        default: return kResultFalse;
    }
    return kResultTrue;
}

IPlugView* PLUGIN_API Controller::createView(FIDString name) {
    return name && std::strcmp(name,ViewType::kEditor) == 0 ? newEditor(*this) : nullptr;
}

tresult PLUGIN_API Controller::setParamNormalized(ParamID id,ParamValue value) {
    const auto previous = getParamNormalized(id);
    const auto result = EditController::setParamNormalized(id,value);
    if (result == kResultOk && value != previous && hasRackMacros(importedRoutes_)) {
        for (const auto source : rackMacroSources) {
            if (id != importedSource(source)) continue;
            applyRackMacro(importedRoutes_,source,importedPosition(source,normalize(id,value)),
                [&](Param target,float mapped) {
                    if (isExposed(target)) EditController::setParamNormalized(target,normalize(target,mapped));
                    else if (importedRoutes_[soundSource] >= .5f && isImportedCvControl(target))
                        importedRoutes_[target] = normalize(target,mapped);
                });
            break;
        }
    }
    return result;
}

void Controller::edit(ParamID id,float value) {
    const auto normalized = normalize(id,value);
    beginEdit(id);
    setParamNormalized(id,normalized);
    performEdit(id,normalized);
    endEdit(id);
}

int Controller::assignSource(int source,ParamID destination) {
    if (source <= noSource || source >= modSourceCount || !isModDestination(destination)) return -1;
    if (destination >= compressorsStart) {
        const auto slot = (destination-compressorsStart)/static_cast<int>(CompressorParam::count);
        if (!modulePresent(fixedModules.size()+slot)) return -1;
    }
    const float sourceValue = static_cast<float>(source)/(modSourceCount-1);
    const float destinationValue = static_cast<float>(destinationCode(destination))/destinationDomain;
    int empty = -1;
    for (int row=0; row<matrixRows; ++row) {
        const auto currentSource = normalize(matrixParam(row,MatrixField::source),
            getParamNormalized(matrixParam(row,MatrixField::source)));
        const auto currentDestination = normalize(matrixParam(row,MatrixField::destination),
            getParamNormalized(matrixParam(row,MatrixField::destination)));
        if (currentSource == sourceValue && currentDestination == destinationValue) {
            const auto amount = matrixParam(row,MatrixField::amount);
            const auto bypass = matrixParam(row,MatrixField::bypass);
            const auto output = matrixParam(row,MatrixField::output);
            const bool parked = getParamNormalized(amount) == .5;
            const bool disabled = getParamNormalized(bypass) >= .5;
            const bool muted = getParamNormalized(output) == 0.;
            if (parked || disabled || muted) {
                const bool grouped = startGroupEdit() == kResultOk;
                if (parked) edit(amount,.6f);
                if (disabled) edit(bypass,0.f);
                if (muted) edit(output,1.f);
                if (grouped) finishGroupEdit();
            }
            return row;
        }
        if (empty < 0 && currentSource == 0.f && currentDestination == 0.f) empty = row;
    }
    if (empty < 0) return -1;

    const bool grouped = startGroupEdit() == kResultOk;
    const auto set = [&](MatrixField field,float value) {
        const auto id = matrixParam(empty,field);
        if (static_cast<float>(getParamNormalized(id)) != value) edit(id,value);
    };
    set(MatrixField::amount,.6f);
    set(MatrixField::bipolar,std::abs(getParamNormalized(destination) - .5) < 1.e-6 ? 1.f : 0.f);
    set(MatrixField::aux,0.f);
    set(MatrixField::invert,0.f);
    set(MatrixField::curve,.5f);
    set(MatrixField::auxCurve,.5f);
    set(MatrixField::output,1.f);
    set(MatrixField::bypass,0.f);
    set(MatrixField::destination,destinationValue);
    set(MatrixField::source,sourceValue);
    if (grouped) finishGroupEdit();
    return empty;
}

bool Controller::modulePresent(std::size_t index) {
    if (index >= modules.size()) return false;
    const auto present = modules[index].present;
    return present == paramCount || getParamNormalized(present) >= .5;
}

std::vector<std::size_t> Controller::orderedInserts() {
    std::vector<std::size_t> ranks;
    ranks.reserve(modules.size()-2);
    for (std::size_t i=0; i<modules.size(); ++i)
        if (modulePresent(i) && modules[i].order != paramCount) ranks.push_back(i);
    const auto position = [&](const Module& module) {
        return rackPosition(module,normalize(module.order,getParamNormalized(module.order)));
    };
    std::sort(ranks.begin(),ranks.end(),[&](std::size_t a,std::size_t b) {
        return precedes(modules[a].order,position(modules[a]),modules[b].order,position(modules[b]));
    });
    return ranks;
}

void Controller::setInsertOrder(const std::vector<std::size_t>& ranks) {
    std::size_t nextLegacyRank = 0;
    std::size_t firstCompressor = 0;
    float left = -orderMargin;
    const auto set = [&](ParamID id,float next) {
        if (normalize(id,getParamNormalized(id)) != normalize(id,next)) edit(id,next);
    };
    const auto placeCompressors = [&](std::size_t end,float right) {
        const float span = static_cast<float>(end-firstCompressor+1);
        for (auto i=firstCompressor; i<end; ++i) {
            const auto fraction = static_cast<float>(i-firstCompressor+1)/span;
            const auto position = std::lerp(left,right,fraction);
            set(modules[ranks[i]].order,(position+orderMargin)/(1.f+2.f*orderMargin));
        }
    };
    for (std::size_t i=0; i<ranks.size(); ++i) {
        const auto& module = modules[ranks[i]];
        if (module.present != paramCount) continue;
        const auto right = static_cast<float>(nextLegacyRank++)/static_cast<float>(insertCount-1);
        placeCompressors(i,right);
        set(module.order,right);
        left = right;
        firstCompressor = i+1;
    }
    placeCompressors(ranks.size(),1.f+orderMargin);
}

void Controller::moveModule(std::size_t from,std::size_t to) {
    if (from == to || !modulePresent(from) || !modulePresent(to)) return;
    if (modules[from].order == paramCount || modules[to].order == paramCount) return;
    auto ranks = orderedInserts();
    const auto start = std::find(ranks.begin(),ranks.end(),from);
    const auto end = std::find(ranks.begin(),ranks.end(),to);
    if (start < end) std::rotate(start,start+1,end+1);
    else std::rotate(end,start,start+1);

    const bool grouped = startGroupEdit() == kResultOk;
    setInsertOrder(ranks);
    if (grouped) finishGroupEdit();
}

int Controller::insertCompressor(std::optional<std::size_t> copy) {
    if (copy && (*copy < fixedModules.size() || !modulePresent(*copy))) return -1;
    int slot = 0;
    while (slot < compressorCount && modulePresent(fixedModules.size()+slot)) ++slot;
    if (slot == compressorCount) return -1;
    const auto index = fixedModules.size()+slot;
    auto ranks = orderedInserts();
    ranks.insert(copy ? std::next(std::find(ranks.begin(),ranks.end(),*copy)) : ranks.end(),index);

    const bool grouped = startGroupEdit() == kResultOk;
    for (auto key = static_cast<int>(CompressorParam::power); key < static_cast<int>(CompressorParam::count); ++key) {
        const auto field = static_cast<CompressorParam>(key);
        const auto id = compressorParam(slot,field);
        const auto next = copy ? static_cast<float>(getParamNormalized(
            compressorParam(static_cast<int>(*copy-fixedModules.size()),field))) : compressorDefault(field);
        if (static_cast<float>(getParamNormalized(id)) != next) edit(id,next);
    }
    setInsertOrder(ranks);
    const auto revision = compressorParam(slot,CompressorParam::revision);
    constexpr double revisionStep = 1./65536.;
    auto nextRevision = std::floor(getParamNormalized(revision)/revisionStep)*revisionStep + revisionStep;
    if (nextRevision >= 1.) nextRevision = 0.;
    edit(revision,static_cast<float>(nextRevision));
    edit(modules[index].present,1.f);
    if (grouped) finishGroupEdit();
    return static_cast<int>(index);
}

void Controller::removeCompressor(std::size_t index) {
    if (index < fixedModules.size() || !modulePresent(index)) return;
    const auto& module = modules[index];
    const auto targetsSlot = [&](ParamID selector) {
        const auto id = modulationDestination(static_cast<float>(getParamNormalized(selector)));
        return id >= module.knobs[0].first && id <= module.knobs[0].last;
    };
    const bool grouped = startGroupEdit() == kResultOk;
    for (int row=0; row<matrixRows; ++row) {
        const auto dest = matrixParam(row,MatrixField::destination);
        if (!targetsSlot(dest)) continue;
        edit(matrixParam(row,MatrixField::source),0.f);
        edit(dest,0.f);
    }
    for (const auto start : lfoStarts) if (targetsSlot(start+7)) edit(start+7,0.f);
    for (const auto start : envelopeStarts) if (targetsSlot(start+5)) edit(start+5,0.f);
    edit(module.present,0.f);
    if (grouped) finishGroupEdit();
}
}
using namespace Steinberg;
BEGIN_FACTORY_DEF("Riddm Rack", "", "")
DEF_CLASS2(INLINE_UID_FROM_FUID(rhythm::processorUid), PClassInfo::kManyInstances,
    kVstAudioEffectClass, "Riddm Rack", Vst::kDistributable,"Fx", RIDDM_RACK_VERSION, kVstVersionString,rhythm::Processor::create)
DEF_CLASS2(INLINE_UID_FROM_FUID(rhythm::controllerUid), PClassInfo::kManyInstances,
    kVstComponentControllerClass, "Riddm Rack Controller", 0,"", RIDDM_RACK_VERSION,kVstVersionString,rhythm::Controller::create)
END_FACTORY
