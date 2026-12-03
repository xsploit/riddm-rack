#include "plugin.h"
#include "rack_macros.h"
#include <bitset>

#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/vstpresetfile.h"

#include <windows.h>
#include <bit>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <limits>
#include <numbers>
#include <utility>

namespace relay {
using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {
constexpr int32 stateMagic = 0x47524C59;
constexpr int32 stateVersion = 2;
constexpr int32 draftMagic = 0x47524446;
constexpr int32 draftVersion = 2;
constexpr int32 controllerReplica = 0x47524352;
constexpr int32 maxDrafts = 256;
constexpr int32 maxPresetKey = 32768;
constexpr auto presetMessage = "GrainRelay.Preset";
constexpr auto presetSessionMessage = "GrainRelay.PresetSession";
constexpr auto presetSessionAttribute = "session";
constexpr auto presetOperationMessage = "GrainRelay.PresetOperation";
constexpr auto presetResultMessage = "GrainRelay.PresetResult";
constexpr auto presetGestureMessage = "GrainRelay.PresetGesture";
constexpr auto operationAttribute = "operation";
constexpr auto projectRevisionAttribute = "project";
enum class PresetAction : int64 { prepareSelect, select, prepareExport, commitExport };
constexpr int32 maxPendingGestureValues = 512;
static_assert(std::atomic<int64>::is_always_lock_free && std::atomic<float>::is_always_lock_free);

int64 gestureClock() {
    LARGE_INTEGER tick;
    QueryPerformanceCounter(&tick);
    return tick.QuadPart;
}
constexpr auto patchRequest = "GrainRelay.PatchRequest";
constexpr auto patchResponse = "GrainRelay.PatchResponse";
constexpr auto patchRequestAttribute = "request";
constexpr auto patchValuesAttribute = "values";
constexpr auto ottMeterRequest = "GrainRelay.OTT.MeterRequest";
constexpr auto ottMeterResponse = "GrainRelay.OTT.MeterResponse";
constexpr auto ottMeterAttribute = "bands";

bool load(IBStream* stream, Parameters& settings) {
    if (!stream) return false;
    IBStreamer reader(stream, kLittleEndian);
    int32 magic = 0, version = 0, size = 0;
    if (!reader.readInt32(magic) || !reader.readInt32(version) ||
        !reader.readInt32(size) || magic != stateMagic || (version != 1 && version != stateVersion) ||
        size <= 0 || size > paramCount)
        return false;
    settings = initialParameters();
    for (int32 i = 0; i < size; ++i) {
        float value;
        if (!reader.readFloat(value))
            return false;
        if (version == 1 && value >= .5f) {
            if (i == delayEnabled) value = .5f;
            if (i == rv7Algorithm) value = 1.f / 9.f;
        }
        settings[i] = normalise(i, value);
    }
    return true;
}

bool save(IBStream* stream, const Parameters& settings) {
    if (!stream) return false;
    IBStreamer writer(stream, kLittleEndian);
    if (!writer.writeInt32(stateMagic) || !writer.writeInt32(stateVersion) ||
        !writer.writeInt32(paramCount))
        return false;
    for (const auto value : settings)
        if (!writer.writeFloat(value))
            return false;
    return true;
}

bool readPresetKey(IBStreamer& reader, std::wstring& key) {
    int32 size = 0;
    if (!reader.readInt32(size) || size < 0 || size > maxPresetKey)
        return false;
    key.resize(size);
    for (auto& character : key) {
        uint16 value;
        if (!reader.readInt16u(value) || value == 0)
            return false;
        character = static_cast<wchar_t>(value);
    }
    return true;
}

bool writePresetKey(IBStreamer& writer, const std::wstring& key) {
    if (key.size() > maxPresetKey || !writer.writeInt32(static_cast<int32>(key.size())))
        return false;
    for (const auto character : key)
        if (!writer.writeInt16u(static_cast<uint16>(character)))
            return false;
    return true;
}

bool readGestures(IBStreamer& reader, std::vector<PresetGesture>& gestures) {
    int32 count = 0;
    if (!reader.readInt32(count) || count < 0 || count > paramCount) return false;
    gestures.reserve(count);
    for (int32 i = 0; i < count; ++i) {
        PresetGesture gesture;
        int32 size = 0;
        if (!reader.readInt32(gesture.id) || gesture.id < 0 || gesture.id >= paramCount ||
            !reader.readFloat(gesture.value) || !reader.readInt64(gesture.issued) || gesture.issued <= 0 ||
            !reader.readInt32(size) || size <= 0 || size > maxPendingGestureValues)
            return false;
        gesture.pending.resize(size);
        for (auto& value : gesture.pending)
            if (!reader.readFloat(value)) return false;
        gestures.push_back(std::move(gesture));
    }
    return true;
}

template<class Edits>
bool writeGestures(IBStreamer& writer, std::span<const ParamID> ids, const Edits& edits) {
    if (!writer.writeInt32(static_cast<int32>(ids.size()))) return false;
    for (const auto id : ids) {
        const auto& edit = *edits[id];
        const auto size = std::min<std::size_t>(edit.pendingValues.size(),maxPendingGestureValues);
        if (!writer.writeInt32(id) || !writer.writeFloat(edit.value) || !writer.writeInt64(edit.issued) ||
            !writer.writeInt32(static_cast<int32>(size))) return false;
        const bool truncated = size < edit.pendingValues.size();
        if (truncated && !writer.writeFloat(edit.pendingValues.front())) return false;
        const auto recent = size - static_cast<std::size_t>(truncated);
        for (auto it = edit.pendingValues.end() - recent; it != edit.pendingValues.end(); ++it)
            if (!writer.writeFloat(*it)) return false;
    }
    return true;
}

enum class SessionRead { absent, valid, invalid };

SessionRead readPresetSession(IBStream* stream, PresetSession& session, Parameters& settings) {
    IBStreamer reader(stream,kLittleEndian);
    int32 magic = 0, version = 0, count = 0;
    if (!reader.readInt32(magic) || magic != draftMagic)
        return SessionRead::absent;
    PresetSession result;
    if (!reader.readInt32(version) || (version != 1 && version != draftVersion) ||
        !readPresetKey(reader,result.activeKey) ||
        (version == draftVersion && !readPresetKey(reader,result.factoryKey)) ||
        !load(stream,settings) || !reader.readInt32(count) || count < 0 || count > maxDrafts)
        return SessionRead::invalid;
    if (version == 1 && result.activeKey.starts_with(L"F:"))
        result.factoryKey = result.activeKey;
    result.activeKey = canonicalPresetKey(std::move(result.activeKey));
    result.factoryKey = canonicalPresetKey(std::move(result.factoryKey));
    if (!result.factoryKey.empty() && !result.factoryKey.starts_with(L"F:"))
        return SessionRead::invalid;
    result.drafts.reserve(count);
    for (int32 index = 0; index < count; ++index) {
        PresetSession::Draft draft;
        if (!readPresetKey(reader,draft.key) || !load(stream,draft.values))
            return SessionRead::invalid;
        draft.key = canonicalPresetKey(std::move(draft.key));
        if (std::ranges::find(result.drafts,draft.key,&PresetSession::Draft::key) != result.drafts.end())
            return SessionRead::invalid;
        result.drafts.push_back(std::move(draft));
    }
    session = std::move(result);
    return SessionRead::valid;
}

bool writePresetSession(IBStream* stream, const PresetSession& session, const Parameters& settings) {
    IBStreamer writer(stream,kLittleEndian);
    if (!writer.writeInt32(draftMagic) || !writer.writeInt32(draftVersion) ||
        !writePresetKey(writer,session.activeKey) || !writePresetKey(writer,session.factoryKey) ||
        !save(stream,settings) || !writer.writeInt32(static_cast<int32>(session.drafts.size())))
        return false;
    for (const auto& draft : session.drafts)
        if (!writePresetKey(writer,draft.key) || !save(stream,draft.values))
            return false;
    return true;
}

void retainDraft(PresetSession& session, const Parameters& values) {
    const auto existing = std::ranges::find(session.drafts,session.activeKey,&PresetSession::Draft::key);
    if (existing != session.drafts.end()) session.drafts.erase(existing);
    else if (session.drafts.size() >= maxDrafts) session.drafts.erase(session.drafts.begin());
    session.drafts.push_back({session.activeKey,values});
}

void copyText(std::wstring_view text, Steinberg::Vst::String128 target) {
    const auto length = std::min(text.size(), std::size_t(127));
    for (std::size_t n = 0; n < length; ++n)
        target[n] = static_cast<TChar>(text[n]);
    target[length] = 0;
}

struct ParameterCursor {
    IParamValueQueue* queue {};
    int32 point = 0;
    int32 offset = 0;
    ParamValue value = 0;
    int32 previousOffset = -1;
    ParamValue previousValue = 0;

    void advance() {
        if (queue && (point >= queue->getPointCount() ||
            queue->getPoint(point++, offset, value) != kResultTrue))
            queue = nullptr;
    }

    void consume() {
        previousOffset = std::max(0,offset);
        previousValue = value;
        advance();
    }

    std::optional<ParamValue> valueForSlice(int32 first, int32 last, int32 callbackSize,
                                           bool signedByte = false) const {
        if (previousOffset < 0) return std::nullopt;
        if (queue && offset > last && offset < callbackSize) {
            const double fraction = static_cast<double>(last - previousOffset) / (offset - previousOffset);
            if (!signedByte) return std::lerp(previousValue,value,fraction);
            // Grain Relay centres the knob at .5. Reason's signed byte centres on 64 of 127.
            const auto raw = [](double normalized) {
                return 64. + (normalized - .5) * (normalized <= .5 ? 128. : 126.);
            };
            // Native half-byte ties round away from the signed zero. Resolve the
            // detent before storing it as a float so the positive tie survives.
            const double sampled = std::round(std::lerp(raw(previousValue),raw(value),fraction) - 64.);
            return .5 + sampled / (sampled <= 0. ? 128. : 126.);
        }
        if (previousOffset >= first) return previousValue;
        return std::nullopt;
    }
};

float nativeBv512Power(double value) {
    // Reason numbers power Off, On, Bypass. Halfway values round in that order.
    if (!std::isfinite(value)) return specs[bvEnabled].initial;
    return static_cast<float>(1. - .5 * std::round(2. * std::clamp(1. - value,0.,1.)));
}
} // namespace

Processor::Processor() {
    setControllerClass(controllerUid);
    processContextRequirements.needTempo();
    processContextRequirements.needProjectTimeMusic();
    processContextRequirements.needTransportState();
    const auto defaults = initialParameters();
    for (std::size_t i = 0; i < defaults.size(); ++i)
        shared_[i].store(defaults[i], std::memory_order_relaxed);
}

tresult PLUGIN_API Processor::initialize(FUnknown* context) {
    const auto result = AudioEffect::initialize(context);
    if (result != kResultOk) return result;
    addEventInput(STR16("MIDI In"), 16);
    addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
    return kResultOk;
}

tresult PLUGIN_API Processor::setBusArrangements(SpeakerArrangement* inputs, int32 inputCount,
        SpeakerArrangement* outputs, int32 outputCount) {
    if (inputCount != 0 || outputCount != 1 || !outputs || outputs[0] != SpeakerArr::kStereo)
        return kResultFalse;
    return AudioEffect::setBusArrangements(inputs, inputCount, outputs, outputCount);
}

tresult PLUGIN_API Processor::canProcessSampleSize(int32 size) {
    return size == kSample32 || size == kSample64 ? kResultTrue : kResultFalse;
}

tresult PLUGIN_API Processor::setupProcessing(ProcessSetup& setup) {
    if (!std::isfinite(setup.sampleRate) || setup.sampleRate < 8000 || setup.sampleRate > 384000)
        return kResultFalse;
    engine_.prepare(setup.sampleRate);
    inserts_.prepare(setup.sampleRate);
    return AudioEffect::setupProcessing(setup);
}

void Processor::resetRender() {
    engine_.reset();
    inserts_.reset();
    phaserClock_ = {};
    phaserTempo_ = {};
    publishOttMeters();
    output_ = {};
    frameCount_ = noteCount_ = carriedNoteCount_ = 0;
    factoryEffectValues_.reset();
    pendingEffectValues_ = {};
    rackCableReset_ = {};
    referenceDamper_.reset();
    nextReferenceDamper_.reset();
    noteOverflow_ = false;
    hostWasPlaying_ = stopPending_ = releaseAtSliceStart_ = false;
}

tresult PLUGIN_API Processor::setActive(TBool active) {
    resetRender();
    return AudioEffect::setActive(active);
}

tresult PLUGIN_API Processor::setProcessing(TBool processing) {
    if (!processing) resetRender();
    return kResultOk;
}

uint32 PLUGIN_API Processor::getTailSamples() {
    return kInfiniteTail;
}

tresult PLUGIN_API Processor::setState(IBStream* stream) {
    Parameters values;
    if (!load(stream, values)) return kResultFalse;
    PresetSession session;
    Parameters sessionValues;
    const auto restored = readPresetSession(stream,session,sessionValues);
    if (restored == SessionRead::invalid)
        return kResultFalse;
    const std::scoped_lock lock(presetSessionMutex_);
    ++projectRevision_;
    awaitingLegacySession_ = restored == SessionRead::absent;
    presetSession_ = std::move(session);
    publishPreset(values);
    return kResultOk;
}

tresult PLUGIN_API Processor::getState(IBStream* stream) {
    const std::scoped_lock lock(presetSessionMutex_);
    const auto values = stateValues(pendingProjectGestures_);
    return save(stream,values) && writePresetSession(stream,presetSession_,values) ?
        kResultOk : kResultFalse;
}

void Processor::publishPreset(const Parameters& values) {
    presetChangedAt_ = gestureClock();
    pendingProjectGestures_.clear();
    presetRevision_.fetch_add(1);
    for (std::size_t i = 0; i < values.size(); ++i)
        pendingPreset_[i].store(values[i]);
    presetRevision_.fetch_add(1);
}

unsigned Processor::readPendingPreset(Parameters& values) const {
    const auto revision = presetRevision_.load();
    if ((revision & 1) || revision == renderPresetRevision_)
        return 0;
    for (std::size_t i = 0; i < values.size(); ++i)
        values[i] = pendingPreset_[i].load();
    return revision == presetRevision_.load() ? revision : 0;
}

void Processor::rememberAutomation(std::size_t id, float value, int64 time) {
    auto& history = recentAutomation_[id];
    auto& event = history.events[history.next];
    history.evicted = event.time;
    event = {time,value};
    history.changedSlots |= 1u << history.next;
    history.next = (history.next + 1) % receiptCount;
}

void Processor::publishRenderState() {
    snapshotRevision_.fetch_add(1);
    std::atomic_thread_fence(std::memory_order_release);
    for (std::size_t i = 0; i < renderValues_.size(); ++i) {
        shared_[i].store(renderValues_[i]);
        auto& history = recentAutomation_[i];
        if (!history.changedSlots) continue;
        auto& published = publishedAutomation_[i];
        while (history.changedSlots) {
            const auto slot = std::countr_zero(history.changedSlots);
            history.changedSlots &= history.changedSlots - 1;
            published.value[slot].store(history.events[slot].value,std::memory_order_relaxed);
            published.time[slot].store(history.events[slot].time,std::memory_order_relaxed);
        }
        published.evicted.store(history.evicted,std::memory_order_relaxed);
    }
    snapshotPresetRevision_.store(renderPresetRevision_);
    snapshotRevision_.fetch_add(1);
}

Parameters Processor::stateValues(std::span<const PresetGesture> gestures) const {
    const auto presetRevision = presetRevision_.load();
    Parameters values;
    for (;;) {
        const auto revision = snapshotRevision_.load();
        if (revision & 1) continue;
        const bool rendered = snapshotPresetRevision_.load() == presetRevision;
        for (std::size_t i = 0; i < values.size(); ++i)
            values[i] = rendered ? shared_[i].load() : pendingPreset_[i].load();
        for (const auto& gesture : gestures) {
            if (std::ranges::find(gesture.pending,values[gesture.id]) == gesture.pending.end()) continue;
            const auto& history = publishedAutomation_[gesture.id];
            // The final gesture or a new value from the host makes the audio state authoritative.
            // The original value and intermediates can also arrive while the edit is pending.
            bool resolved = rendered && history.evicted.load(std::memory_order_relaxed) >= gesture.issued;
            for (std::size_t i = 0; rendered && !resolved && i < receiptCount; ++i) {
                if (history.time[i].load(std::memory_order_relaxed) < gesture.issued) continue;
                const float value = history.value[i].load(std::memory_order_relaxed);
                resolved = value == gesture.value ||
                    std::ranges::find(gesture.pending,value) == gesture.pending.end();
            }
            if (!resolved) values[gesture.id] = normalise(gesture.id,gesture.value);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (revision == snapshotRevision_.load()) return values;
    }
}

tresult Processor::handlePresetOperation(IMessage* message) {
    int64 request = 0, operation = 0;
    const void* data = nullptr;
    uint32 bytes = 0;
    auto* attributes = message->getAttributes();
    if (!attributes || attributes->getInt(patchRequestAttribute,request) != kResultOk ||
        attributes->getInt(operationAttribute,operation) != kResultOk ||
        operation < int64(PresetAction::prepareSelect) || operation > int64(PresetAction::commitExport) ||
        attributes->getBinary(presetSessionAttribute,data,bytes) != kResultOk || !data)
        return kResultFalse;
    const auto action = static_cast<PresetAction>(operation);
    const bool prepared = action == PresetAction::select || action == PresetAction::commitExport;
    int64 project = -1;
    if (prepared && attributes->getInt(projectRevisionAttribute,project) != kResultOk)
        return kResultFalse;
    MemoryStream input(const_cast<void*>(data),bytes);
    IBStreamer reader(&input,kLittleEndian);
    std::wstring key, current;
    Parameters selected;
    std::vector<PresetGesture> gestures;
    if (!readPresetKey(reader,key) || !readPresetKey(reader,current) ||
        !load(&input,selected) || !readGestures(reader,gestures)) return kResultFalse;
    int64 consumed = 0;
    if (input.tell(&consumed) != kResultOk || consumed != bytes) return kResultFalse;
    const auto result = owned(allocateMessage());
    if (!result || !result->getAttributes()) return kResultFalse;
    result->setMessageID(presetResultMessage);
    auto* reply = result->getAttributes();
    if (reply->setInt(patchRequestAttribute,request) != kResultOk ||
        reply->setInt(operationAttribute,operation) != kResultOk) return kResultFalse;
    {
        const std::scoped_lock lock(presetSessionMutex_);
        if (current == presetSession_.activeKey && (!prepared || project == projectRevision_)) {
            if (reply->setInt(projectRevisionAttribute,projectRevision_) != kResultOk)
                return kResultFalse;
            if (action != PresetAction::prepareSelect) {
                auto outgoing = stateValues(gestures);
                auto session = presetSession_;
                if (action != PresetAction::prepareExport && key != current) {
                    if (action == PresetAction::select) {
                        const auto draft = std::ranges::find(session.drafts,key,&PresetSession::Draft::key);
                        if (draft != session.drafts.end()) selected = draft->values;
                    }
                    retainDraft(session,action == PresetAction::commitExport ? selected : outgoing);
                    session.activeKey = key;
                    if (key.starts_with(L"F:")) session.factoryKey = key;
                }
                const auto& values = action == PresetAction::select ? selected : outgoing;
                MemoryStream output;
                if (!writePresetSession(&output,session,values) ||
                    reply->setBinary(presetSessionAttribute,output.getData(),
                        static_cast<uint32>(output.getSize())) != kResultOk)
                    return kResultFalse;
                presetSession_ = std::move(session);
                if (action != PresetAction::prepareExport) awaitingLegacySession_ = false;
                if (action == PresetAction::select && key != current) publishPreset(values);
            }
        }
    }
    // The host may forward the response before this call returns. Never call it under the state lock.
    return sendMessage(result);
}

tresult Processor::rememberPresetGestures(IMessage* message) {
    const void* data = nullptr;
    uint32 bytes = 0;
    auto* attributes = message->getAttributes();
    if (!attributes || attributes->getBinary(presetSessionAttribute,data,bytes) != kResultOk || !data)
        return kResultFalse;
    MemoryStream input(const_cast<void*>(data),bytes);
    IBStreamer reader(&input,kLittleEndian);
    std::wstring key;
    std::vector<PresetGesture> gestures;
    int64 consumed = 0;
    if (!readPresetKey(reader,key) || !readGestures(reader,gestures) ||
        input.tell(&consumed) != kResultOk || consumed != bytes) return kResultFalse;

    const std::scoped_lock lock(presetSessionMutex_);
    if (key != presetSession_.activeKey) return kResultOk;
    for (auto& gesture : gestures) {
        // A deferred edit can arrive after the same preset key has been loaded again.
        if (gesture.issued <= presetChangedAt_) continue;
        const auto old = std::ranges::find(pendingProjectGestures_,gesture.id,&PresetGesture::id);
        if (old == pendingProjectGestures_.end()) pendingProjectGestures_.push_back(std::move(gesture));
        else if (gesture.issued > old->issued) *old = std::move(gesture);
    }
    return kResultOk;
}

tresult PLUGIN_API Processor::notify(IMessage* message) {
    const auto id = message ? message->getMessageID() : nullptr;
    if (!id) return kInvalidArgument;
    if (std::strcmp(id,presetOperationMessage) == 0) return handlePresetOperation(message);
    if (std::strcmp(id,presetGestureMessage) == 0) return rememberPresetGestures(message);
    if (std::strcmp(id,patchRequest) == 0) {
        int64 request = 0;
        auto* attributes = message->getAttributes();
        if (!attributes || attributes->getInt(patchRequestAttribute,request) != kResultOk)
            return kResultFalse;
        const auto response = owned(allocateMessage());
        if (!response || !response->getAttributes()) return kResultFalse;
        const auto values = [&] {
            const std::scoped_lock lock(presetSessionMutex_);
            return stateValues();
        }();
        response->setMessageID(patchResponse);
        auto* reply = response->getAttributes();
        if (reply->setInt(patchRequestAttribute,request) != kResultOk ||
            reply->setBinary(patchValuesAttribute,values.data(),sizeof(values)) != kResultOk)
            return kResultFalse;
        return sendMessage(response);
    }
    if (std::strcmp(id,ottMeterRequest) == 0) {
        ThreeBandDynamics::Meters values;
        for (std::size_t b = 0; b < values.size(); ++b)
            values[b] = std::bit_cast<ThreeBandDynamics::BandMeter>(ottMeters_[b].load(std::memory_order_relaxed));
        const auto response = owned(allocateMessage());
        if (!response || !response->getAttributes()) return kResultFalse;
        response->setMessageID(ottMeterResponse);
        if (response->getAttributes()->setBinary(ottMeterAttribute,values.data(),sizeof(values)) != kResultOk)
            return kResultFalse;
        return sendMessage(response);
    }
    const bool replaceSound = std::strcmp(id,presetMessage) == 0;
    if (!replaceSound && std::strcmp(id,presetSessionMessage) != 0)
        return AudioEffect::notify(message);
    const void* data = nullptr;
    uint32 bytes = 0;
    auto* attributes = message->getAttributes();
    if (!attributes || attributes->getBinary(presetSessionAttribute,data,bytes) != kResultOk || !data)
        return kResultFalse;
    MemoryStream stream(const_cast<void*>(data),bytes);
    PresetSession session;
    Parameters values;
    int64 consumed = 0;
    if (readPresetSession(&stream,session,values) != SessionRead::valid ||
        stream.tell(&consumed) != kResultOk || consumed != bytes)
        return kResultFalse;
    const std::scoped_lock lock(presetSessionMutex_);
    if (!replaceSound && !awaitingLegacySession_) return kResultOk;
    presetSession_ = std::move(session);
    awaitingLegacySession_ = false;
    if (replaceSound)
        publishPreset(values);
    return kResultOk;
}

void Processor::publishOttMeters() {
    const auto values = inserts_.ottMeters();
    for (std::size_t b = 0; b < values.size(); ++b)
        ottMeters_[b].store(std::bit_cast<std::uint64_t>(values[b]),std::memory_order_relaxed);
}

void Processor::queueNote(Note note) {
    if (noteCount_ < notes_.size()) notes_[noteCount_++] = note;
    else noteOverflow_ = true;
}

void Processor::renderBlock(const Parameters& outputBoundary) {
    if (noteOverflow_) {
        engine_.reset(/*keepCvSchedule=*/true);
        noteCount_ = carriedNoteCount_ = 0;
        noteOverflow_ = false;
    }
    const auto& start = frames_.front();
    // Reason releases held keys on the first stopped rack slice, before its new note events.
    if (releaseAtSliceStart_) engine_.releaseReferenceNotes();
    const bool rackDamper = referenceDamper_.value_or(start.settings[damper] >= .5f);
    engine_.setReferenceDamper(rackDamper);
    // The factory engine dispatches the slice's notes before synthesizing it.
    // The original oscillator mode keeps the incoming sample offsets.
    const bool factoryBlock = std::all_of(frames_.begin(),frames_.end(),[](const Frame& frame) {
        return frame.settings[soundSource] >= .5f;
    });
    const auto dispatchNote = [&](const Note& note, const Parameters& settings) {
        if (note.on) engine_.noteOn(note.pitch,note.channel,note.id,note.velocity,settings);
        else engine_.noteOff(note.pitch,note.channel,note.id,settings[damper] >= .5f,rackDamper);
    };
    std::array<Engine::Output, InsertEffects::blockSize> instrument;
    std::size_t nextNote = 0;
    std::size_t deferred = 0;
    engine_.setReferenceRackTempo(phaserTempo_);
    for (std::size_t sample = 0; sample < frames_.size(); ++sample) {
        const auto& frame = frames_[sample];
        if (frame.startsHostBlock) engine_.beginBlock(frame.transport);
        while (nextNote < carriedNoteCount_) {
            const auto& note = notes_[nextNote++];
            dispatchNote(note,carriedNoteSettings_[note.offset]);
        }
        while (nextNote < noteCount_ && (factoryBlock || notes_[nextNote].offset == sample)) {
            const auto note = notes_[nextNote++];
            const auto& settings = frames_[note.offset].settings;
            if (note.carryToNextSlice) {
                // Keep the settings in effect at the event's original offset.
                if (deferred == 0 || notes_[deferred - 1].offset != note.offset)
                    carriedNoteSettings_[note.offset] = settings;
                notes_[deferred++] = note;
            } else {
                dispatchNote(note,settings);
            }
        }
        instrument[sample] = engine_.process(frame.settings,&referenceVoiceModulation_);
    }
    const double beat = start.transport.hasBeat && start.transport.playing ? start.transport.beat :
        std::numeric_limits<double>::quiet_NaN();
    auto rackSettings = start.settings;
    const auto& end = frames_.back().settings;
    const Parameters* rackSliceControls = nullptr;
    if (factoryBlock) {
        // The owning callback can edit this slice up to its last available sample.
        const auto nextCallback = std::find_if(frames_.begin() + 1,frames_.end(),
            [](const Frame& frame) { return frame.startsHostBlock; });
        rackSliceControls = &(nextCallback - 1)->settings;
        if (factoryEffectValues_)
            for (std::size_t i = 0; i < factoryEffectControls.size(); ++i)
                rackSettings[factoryEffectControls[i].id] = (*factoryEffectValues_)[i];
    } else {
        rackSettings[convolutionDecay] = end[convolutionDecay];
        rackSettings[convolutionHighEq] = end[convolutionHighEq];
        if (start.settings[soundSource] >= .5f && factoryEffectValues_)
            rackSettings[bvEnabled] = (*factoryEffectValues_)[bvPowerControl];
    }
    std::optional<rv7000_reference::TheatrePower> outputPower;
    if (choice(outputBoundary,convolutionVariant) == choice(rackSettings,convolutionVariant) &&
        choice(outputBoundary,convolutionOrder) == choice(rackSettings,convolutionOrder))
        outputPower = static_cast<rv7000_reference::TheatrePower>(choice(outputBoundary,convolutionMode));
    inserts_.processBlock(instrument,output_,rackSettings,start.transport.bpm,beat,outputPower,&phaserTempo_,
                           rackSliceControls,rackCableReset_);
    publishOttMeters();
    noteCount_ = carriedNoteCount_ = deferred;
    frameCount_ = 0;
}

template<class Sample>
void Processor::render(ProcessData& data, Sample* left, Sample* right) {
    auto& settings = renderValues_;
    if (!factoryEffectValues_) {
        auto& values = factoryEffectValues_.emplace();
        for (std::size_t i = 0; i < values.size(); ++i)
            values[i] = settings[factoryEffectControls[i].id];
    }
    if (!referenceDamper_.has_value()) referenceDamper_ = settings[damper] >= .5f;

    std::array<ParameterCursor, paramCount> cursors {};
    std::array<ParamID, paramCount> changed {};
    int32 changeCount = 0;
    if (auto* changes = data.inputParameterChanges) {
        for (int32 i = 0; i < changes->getParameterCount(); ++i) {
            auto* queue = changes->getParameterData(i);
            if (!queue || queue->getParameterId() >= paramCount) continue;
            const auto id = queue->getParameterId();
            if (cursors[id].queue || queue->getPointCount() == 0) continue;
            cursors[id].queue = queue;
            cursors[id].advance();
            if (cursors[id].queue) changed[changeCount++] = id;
        }
    }

    const auto nextChange = [&](const auto& activeCursors) -> std::optional<int32> {
        std::optional<int32> next;
        for (int32 i = 0; i < changeCount; ++i) {
            const auto& cursor = activeCursors[changed[i]];
            if (cursor.queue && (!next || cursor.offset < *next)) next = cursor.offset;
        }
        return next;
    };
    auto next = nextChange(cursors);
    const auto receiptTime = next ? gestureClock() : 0;
    std::bitset<paramCount> mappedTargets;
    std::optional<float> flushedBv512Power;
    std::optional<int> voiceShapeABeforeMacro;
    const auto applyChanges = [&](Parameters& values, auto& activeCursors, auto& offset,
                                  int32 sample, bool publish) -> bool {
        bool damperEdited = false;
        while (offset && *offset <= sample) {
            std::bitset<paramCount> direct;
            for (int32 i = 0; i < changeCount; ++i) {
                const auto id = changed[i];
                auto& cursor = activeCursors[id];
                while (cursor.queue && cursor.offset == *offset) {
                    values[id] = normalise(id,cursor.value);
                    if (publish) {
                        rememberAutomation(id,values[id],receiptTime);
                        if (data.numSamples <= 0 && id == bvEnabled)
                            flushedBv512Power = nativeBv512Power(cursor.value);
                    }
                    direct.set(id);
                    cursor.consume();
                }
            }
            damperEdited |= direct[damper];
            // Host automation for a target takes precedence over macro routing at the same offset.
            for (const auto source : rackMacroSources) {
                if (direct[source]) {
                    if (publish && *offset == sample && (frameCount_ == 0 || frameCount_ == frames_.size()) &&
                        !voiceShapeABeforeMacro)
                        voiceShapeABeforeMacro = choice(values,shapeA);
                    applyRackMacro(values,source,[&](Param target,float value) {
                        if (!direct[target]) {
                            values[target] = value;
                            if (publish) {
                                rememberAutomation(target,value,receiptTime);
                                mappedTargets.set(target);
                                if (data.numSamples <= 0 && target == bvEnabled)
                                    flushedBv512Power = value;
                            }
                            damperEdited |= target == damper;
                        }
                    });
                }
            }
            offset = nextChange(activeCursors);
        }
        return damperEdited;
    };
    const auto applyLiveChanges = [&](int32 sample) {
        return applyChanges(settings,cursors,next,sample,true);
    };
    const auto publishMappedTargets = [&] {
        auto* changes = data.outputParameterChanges;
        if (!changes || mappedTargets.none()) return;
        const auto offset = std::max(0,data.numSamples - 1);
        for (ParamID id = 0; id < paramCount; ++id) {
            if (!mappedTargets[id]) continue;
            int32 queueIndex = 0, pointIndex = 0;
            if (auto* queue = changes->addParameterData(id,queueIndex))
                queue->addPoint(offset,settings[id],pointIndex);
        }
    };
    if (data.numSamples <= 0) {
        if (applyLiveChanges(INT32_MAX)) nextReferenceDamper_ = settings[damper] >= .5f;
        // A parameter-only flush cannot change the slice already buffered for output.
        for (std::size_t i = 0; i < factoryEffectControls.size(); ++i) {
            const auto id = factoryEffectControls[i].id;
            if (cursors[id].previousOffset >= 0 || mappedTargets[id])
                pendingEffectValues_[i] = settings[id];
        }
        if (flushedBv512Power) pendingEffectValues_[bvPowerControl] = flushedBv512Power;
        publishMappedTargets();
        return;
    }

    Transport transport {};
    if (const auto* context = data.processContext) {
        transport.playing = (context->state & ProcessContext::kPlaying) != 0;
        if (context->state & ProcessContext::kTempoValid)
            transport.bpm = context->tempo;
        if ((context->state & ProcessContext::kProjectTimeMusicValid) &&
            std::isfinite(context->projectTimeMusic)) {
            transport.hasBeat = true;
            transport.beat = context->projectTimeMusic;
        }
    }
    auto* events = data.inputEvents;
    int32 eventIndex = 0;
    const auto eventCount = events ? events->getEventCount() : 0;
    Event event {};
    bool hasEvent = events && eventCount > 0 && events->getEvent(eventIndex++, event) == kResultOk;
    const double bpm = transport.bpm > 1. && std::isfinite(transport.bpm) ? transport.bpm : 120.;
    const double beatPerSample = bpm / (60. * processSetup.sampleRate);
    static_assert(PhaserRackClock::blockSize == InsertEffects::blockSize);
    const auto firstSlice = static_cast<int32>((frames_.size() - frameCount_) % frames_.size());
    const auto hostBeat = transport.hasBeat ? std::optional {transport.beat} : std::nullopt;
    phaserClock_.beginCallback(processSetup.sampleRate,transport.bpm,transport.playing,
        hostBeat,data.numSamples,firstSlice);
    const auto sampleFactoryEffects = [&](const Parameters& routes, const auto& activeCursors,
                                          std::span<float> values, auto& pendingValues,
                                          int32 start, int32 end) {
        std::array<bool,factoryEffectControls.size()> directlyWritten {};
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (const auto pending = std::exchange(pendingValues[i],std::nullopt))
                values[i] = *pending;
            const auto [id,signedByte] = factoryEffectControls[i];
            if (const auto point = activeCursors[id].valueForSlice(start,end,data.numSamples,signedByte)) {
                values[i] = id == bvEnabled ? nativeBv512Power(*point) : normalise(id,*point);
                directlyWritten[i] = true;
            }
        }
        for (const auto source : rackMacroSources) {
            if (const auto value = activeCursors[source].valueForSlice(start,end,data.numSamples)) {
                const auto controls = std::span(factoryEffectControls).first(values.size());
                applyRackMacro(routes,source,normalise(source,*value),[&](Param target, float mapped) {
                    const auto found = std::ranges::find(controls,target,&FactoryEffectControl::id);
                    if (found == controls.end()) return;
                    const auto index = static_cast<std::size_t>(found - controls.begin());
                    if (!directlyWritten[index]) values[index] = mapped;
                });
            }
        }
    };
    struct CableResetBoundary { int32 bv512 = 0; int32 scream = 0; };
    const auto clearBefore = [&]() -> CableResetBoundary {
        constexpr int32 sliceSize = InsertEffects::blockSize;
        if (data.numSamples <= firstSlice + sliceSize ||
            (settings[soundSource] < .5f && !cursors[soundSource].queue)) return {};

        // A rack device renders its owned slices before the next device reads them.
        // Preview the power polls that can clear earlier cable audio in this callback.
        auto [phase, mode, screamPower] = inserts_.rackControlClock();
        auto held = *factoryEffectValues_;
        auto pending = pendingEffectValues_;
        const auto poll = [&](float power, ScreamPower currentScream) -> RackCableReset {
            const auto previous = mode;
            const auto previousScream = screamPower;
            if (!mode || phase == InsertEffects::bv512PowerPoll) mode = InsertEffects::bv512Mode(power);
            if (!screamPower || phase == InsertEffects::screamPowerPoll) screamPower = currentScream;
            phase = (phase + 1) & 7;
            return {previous == 1 && mode != 1,previousScream && previousScream != screamPower};
        };
        if (frameCount_ != 0) {
            const auto& carried = frames_.front().settings;
            poll(carried[soundSource] >= .5f ? held[bvPowerControl] : carried[bvEnabled],
                 static_cast<ScreamPower>(choice(carried,screamEnabled)));
        }
        const bool hasPowerEdits = std::ranges::any_of(std::span(changed).first(changeCount),[](ParamID id) {
            return id == bvEnabled || id == screamEnabled || id == soundSource || (id >= rackRoute1 && id <= rackMax11) ||
                std::ranges::find(rackMacroSources,id) != rackMacroSources.end();
        });
        if (!hasPowerEdits && !pending[bvPowerControl] &&
            (!mode || *mode == InsertEffects::bv512Mode(held[bvPowerControl])) &&
            (!screamPower || *screamPower == static_cast<ScreamPower>(choice(settings,screamEnabled)))) return {};

        auto queued = cursors;
        auto offset = next;
        auto projected = settings;
        CableResetBoundary before;
        for (int32 start = firstSlice; start < data.numSamples;) {
            const auto length = std::min(sliceSize,data.numSamples - start);
            const auto end = start + length - 1;
            applyChanges(projected,queued,offset,start,false);
            const bool factory = projected[soundSource] >= .5f;
            const float startPower = projected[bvEnabled];
            const auto startScream = static_cast<ScreamPower>(choice(projected,screamEnabled));
            applyChanges(projected,queued,offset,end,false);
            sampleFactoryEffects(projected,queued,std::span(held).first(bvPowerControl + 1),pending,
                                 start == firstSlice ? 0 : start,end);
            const auto reset = poll(factory ? held[bvPowerControl] : startPower,startScream);
            if (factory && reset.bv512) before.bv512 = start;
            if (factory && reset.scream) before.scream = start;
            start += length;
        }
        return before;
    }();
    const bool hostJustStopped = std::exchange(hostWasPlaying_,transport.playing) && !transport.playing;
    const Engine::VoiceModulation modulationAtCallbackStart {
        Engine::voiceModulators(settings), Engine::voiceTargets(settings)};
    auto modulationBeforeSlice = modulationAtCallbackStart;
    for (int32 sample = 0; sample < data.numSamples; ++sample) {
        voiceShapeABeforeMacro.reset();
        // The shared synth poll precedes direct and mapped writes on its rack slice.
        if (frameCount_ == 0 || frameCount_ == frames_.size())
            modulationBeforeSlice = sample == firstSlice ? modulationAtCallbackStart :
                Engine::VoiceModulation{Engine::voiceModulators(settings), Engine::voiceTargets(settings)};
        const bool damperEdited = applyLiveChanges(sample);
        // Finalize the buffered input before emitting its first output sample.
        // Theatre Rear polls its power property on this output boundary.
        if (frameCount_ == frames_.size())
            renderBlock(settings);
        // Reason gives these edits to the containing rack slice if that slice
        // started in this callback. A carried slice has already been rendered there.
        if (sample >= firstSlice && (frameCount_ + 1 == frames_.size() || sample == data.numSamples - 1)) {
            const auto start = sample - static_cast<int32>(frameCount_);
            // The first owned slice also receives edits in the carried prefix.
            sampleFactoryEffects(settings,cursors,*factoryEffectValues_,pendingEffectValues_,
                                 start == firstSlice ? 0 : start,sample);
        }
        if (sample == 0 && hostJustStopped) stopPending_ = true;
        if (frameCount_ == 0) {
            const bool factory = settings[soundSource] >= .5f;
            rackCableReset_ = {factory && sample < clearBefore.bv512,factory && sample < clearBefore.scream};
            if (nextReferenceDamper_.has_value())
                referenceDamper_ = std::exchange(nextReferenceDamper_,std::nullopt);
            phaserTempo_ = phaserClock_.nextSlice();
            releaseAtSliceStart_ = std::exchange(stopPending_,false);
            referenceVoiceModulation_ = modulationBeforeSlice;
            // The Mod A voice descriptor sees direct writes before same-slice Combinator writes.
            referenceVoiceModulation_.voiceShapeA = voiceShapeABeforeMacro.value_or(choice(settings,shapeA));
        }
        if (damperEdited) {
            // The slice uses its final pedal value before dispatching any factory notes.
            // Retain edits when this callback has no new slice, so an up cannot be lost.
            auto& target = sample < firstSlice ? nextReferenceDamper_ : referenceDamper_;
            target = settings[damper] >= .5f;
        }
        auto& frame = frames_[frameCount_];
        frame.settings = settings;
        frame.transport = transport;
        frame.transport.beat += sample * beatPerSample;
        frame.startsHostBlock = sample == 0;
        while (hasEvent && event.sampleOffset <= sample) {
            // Reason has already rendered the partial rack slice at the start of a callback.
            const bool carry = sample < firstSlice && settings[soundSource] >= .5f;
            if (event.type == Event::kNoteOnEvent) {
                const auto& note = event.noteOn;
                queueNote({frameCount_,note.pitch,note.channel,note.noteId,note.velocity,note.velocity > 0.f,carry});
            } else if (event.type == Event::kNoteOffEvent) {
                const auto& note = event.noteOff;
                queueNote({frameCount_,note.pitch,note.channel,note.noteId,0.f,false,carry});
            }
            hasEvent = eventIndex < eventCount && events->getEvent(eventIndex++, event) == kResultOk;
        }
        if (left && right) {
            const auto value = output_[frameCount_];
            left[sample] = static_cast<Sample>(value.left);
            right[sample] = static_cast<Sample>(value.right);
        }
        ++frameCount_;
    }
    if (applyLiveChanges(INT32_MAX)) nextReferenceDamper_ = settings[damper] >= .5f;
    publishMappedTargets();
}

tresult PLUGIN_API Processor::process(ProcessData& data) {
    Parameters values;
    if (const auto revision = readPendingPreset(values)) {
        resetRender();
        renderValues_ = values;
        renderPresetRevision_ = revision;
    }
    const bool changed = data.inputParameterChanges &&
        data.inputParameterChanges->getParameterCount() > 0;
    if (!data.outputs || data.numOutputs == 0 || data.outputs[0].numChannels < 2) {
        render<float>(data, nullptr, nullptr);
    } else {
        auto& bus = data.outputs[0];
        bus.silenceFlags = 0;
        if (data.symbolicSampleSize == kSample64) {
            auto** buffers = bus.channelBuffers64;
            render<double>(data, buffers ? buffers[0] : nullptr, buffers ? buffers[1] : nullptr);
        } else {
            auto** buffers = bus.channelBuffers32;
            render<float>(data, buffers ? buffers[0] : nullptr, buffers ? buffers[1] : nullptr);
        }
    }
    if (changed || snapshotPresetRevision_.load() != renderPresetRevision_)
        publishRenderState();
    return kResultOk;
}

tresult PLUGIN_API Controller::initialize(FUnknown* context) {
    const auto result = EditController::initialize(context);
    if (result != kResultOk) return result;
    for (ParamID id = 0; id < paramCount; ++id) {
        const auto& spec = specs[id];
        String128 title {};
        UString(title, 128).fromAscii(spec.label.data());
        const auto flags = ParameterInfo::kCanAutomate | (spec.hidden ? ParameterInfo::kIsHidden : 0);
        parameters.addParameter(title, nullptr, spec.steps, normalise(id, spec.initial), flags, id);
    }
    return kResultOk;
}

ThreeBandDynamics::Meters Controller::pollOttMeters() {
    if (const auto request = owned(allocateMessage())) {
        request->setMessageID(ottMeterRequest);
        sendMessage(request);
    }
    return ottMeters_;
}

tresult PLUGIN_API Controller::notify(IMessage* message) {
    const auto id = message ? message->getMessageID() : nullptr;
    if (!id) return kInvalidArgument;
    if (std::strcmp(id,presetResultMessage) == 0) return receivePresetResult(message);
    if (std::strcmp(id,patchResponse) == 0) {
        int64 request = 0;
        const void* data = nullptr;
        uint32 bytes = 0;
        auto* attributes = message->getAttributes();
        if (!attributes || attributes->getInt(patchRequestAttribute,request) != kResultOk ||
            attributes->getBinary(patchValuesAttribute,data,bytes) != kResultOk ||
            !data || bytes != sizeof(Parameters)) return kResultFalse;
        if (request < 0 && request == rackPatchRequest_ && awaitingRackPatch_) {
            std::memcpy(rackPatch_.emplace().data(),data,bytes);
            awaitingRackPatch_ = false;
        } else if (request > 0 && request == patchRequest_) {
            std::memcpy(processorPatch_.emplace().data(),data,bytes);
        }
        return kResultOk;
    }
    if (std::strcmp(id,ottMeterResponse) != 0) return EditController::notify(message);
    const void* data = nullptr;
    uint32 bytes = 0;
    auto* attributes = message->getAttributes();
    if (!attributes || attributes->getBinary(ottMeterAttribute,data,bytes) != kResultOk ||
        !data || bytes != sizeof(ottMeters_)) return kResultFalse;
    std::memcpy(ottMeters_.data(),data,sizeof(ottMeters_));
    return kResultOk;
}

tresult PLUGIN_API Controller::setComponentState(IBStream* stream) {
    Parameters values;
    if (!load(stream, values)) return kResultFalse;
    PresetSession session;
    Parameters sessionValues;
    const auto restored = readPresetSession(stream,session,sessionValues);
    if (restored == SessionRead::invalid) return kResultFalse;
    ++parameterEditRevision_;
    presetOperations_.clear();
    awaitingPresetResult_ = false;
    awaitingLegacySession_ = restored == SessionRead::absent;
    if (restored == SessionRead::valid) {
        presetSession_ = std::move(session);
    } else {
        presetSession_ = {};
        if (pendingLegacySession_) {
            presetSession_ = std::move(*pendingLegacySession_);
            awaitingLegacySession_ = false;
            sendPresetSession(presetSession_,values,false);
        }
    }
    pendingLegacySession_.reset();
    setValues(values);
    return kResultOk;
}

tresult PLUGIN_API Controller::getState(IBStream* stream) {
    if (!stream) return kInvalidArgument;
    IBStreamer writer(stream,kLittleEndian);
    return writePresetSession(stream,presetSession_,currentValues()) && writer.writeInt32(controllerReplica) ?
        kResultOk : kResultFalse;
}

tresult PLUGIN_API Controller::setState(IBStream* stream) {
    if (!stream) return kInvalidArgument;
    PresetSession session;
    Parameters settings;
    const auto result = readPresetSession(stream,session,settings);
    if (result == SessionRead::absent) return kNotImplemented;
    if (result == SessionRead::invalid) return kResultFalse;
    // Recent projects carry this session in the component stream.
    IBStreamer reader(stream,kLittleEndian);
    int32 marker = 0;
    if (reader.readInt32(marker) && marker == controllerReplica) {
        pendingLegacySession_.reset();
        return kResultOk;
    }
    if (awaitingLegacySession_) {
        presetSession_ = std::move(session);
        awaitingLegacySession_ = false;
        sendPresetSession(presetSession_,currentValues(),false);
    } else {
        pendingLegacySession_ = std::move(session);
    }
    return kResultOk;
}

Parameters Controller::currentValues() {
    Parameters values;
    for (ParamID id = 0; id < paramCount; ++id)
        values[id] = static_cast<float>(getParamNormalized(id));
    return values;
}

std::optional<Parameters> Controller::requestProcessorPatch() {
    processorPatch_.reset();
    if (const auto request = owned(allocateMessage()); request && request->getAttributes()) {
        request->setMessageID(patchRequest);
        if (request->getAttributes()->setInt(patchRequestAttribute,++patchRequest_) == kResultOk)
            sendMessage(request);
    }
    return processorPatch_;
}

void Controller::setValues(const Parameters& values) {
    editorChanges_.fill(std::nullopt);
    rackPatch_.reset();
    awaitingRackPatch_ = false;
    for (ParamID id = 0; id < paramCount; ++id)
        EditController::setParamNormalized(id,values[id]);
}

void Controller::pollRackTargets() {
    if (awaitingPresetResult_ || getParamNormalized(rackRoute1) <= 0.) return;
    if (!awaitingRackPatch_) {
        const auto request = owned(allocateMessage());
        if (request && request->getAttributes()) {
            request->setMessageID(patchRequest);
            if (request->getAttributes()->setInt(patchRequestAttribute,--rackPatchRequest_) == kResultOk) {
                awaitingRackPatch_ = true;
                if (sendMessage(request) != kResultOk) awaitingRackPatch_ = false;
            }
        }
    }
    if (!rackPatch_) return;
    const auto canonical = *rackPatch_;
    rackPatch_.reset();
    const auto controller = currentValues();
    std::bitset<paramCount> mapped;
    for (const auto source : rackMacroSources)
        applyRackMacro(canonical,source,[&](Param target,float) { mapped.set(target); });
    for (ParamID id = 0; id < paramCount; ++id) {
        if (!mapped[id]) continue;
        const auto& edit = editorChanges_[id];
        if (edit && controller[id] == edit->value &&
            std::ranges::find(edit->pendingValues,canonical[id]) != edit->pendingValues.end())
            continue;
        EditController::setParamNormalized(id,canonical[id]);
    }
}

const PresetSession::Draft* Controller::findDraft(const std::wstring& key) const {
    const auto draft = std::ranges::find(presetSession_.drafts,key,&PresetSession::Draft::key);
    return draft == presetSession_.drafts.end() ? nullptr : &*draft;
}

bool Controller::hasWorkingPatch() const {
    return !presetSession_.activeKey.empty() && findDraft(L"");
}

bool Controller::returnToWorkingPatch() {
    const auto* draft = findDraft(L"");
    return draft && selectPreset(L"",draft->values);
}

const std::wstring& Controller::factoryPresetKey() const {
    for (auto it = presetOperations_.rbegin(); it != presetOperations_.rend(); ++it)
        if (it->key.starts_with(L"F:")) return it->key;
    return presetSession_.factoryKey;
}

bool Controller::openPreset(const std::filesystem::path& path, const std::wstring& key) {
    if (key == (presetOperations_.empty() ? presetSession_.activeKey : presetOperations_.back().key))
        return true;
    if (const auto* draft = findDraft(key))
        return selectPreset(key,draft->values);
    std::ifstream input(path,std::ios::binary | std::ios::ate);
    const auto bytes = input ? static_cast<std::streamoff>(input.tellg()) : 0;
    if (bytes < 48 || bytes > 16 * 1024 * 1024)
        return false;
    std::vector<char> data(static_cast<std::size_t>(bytes));
    input.seekg(0);
    if (!input.read(data.data(),bytes))
        return false;
    MemoryStream stream(data.data(),bytes);
    PresetFile preset(&stream);
    if (!preset.readChunkList() || preset.getClassID() != processorUid)
        return false;
    const auto* chunk = preset.getEntry(kComponentState);
    if (!chunk || chunk->offset < 48 || chunk->offset > bytes || chunk->size <= 0 ||
        chunk->size > bytes - chunk->offset)
        return false;
    MemoryStream component(data.data() + chunk->offset,chunk->size);
    Parameters values;
    if (!load(&component,values))
        return false;
    return selectPreset(key,values);
}

bool Controller::sendPresetSession(const PresetSession& session, const Parameters& values, bool replaceSound) {
    const auto message = owned(allocateMessage());
    if (!message || !message->getAttributes())
        return false;
    MemoryStream stream;
    if (!writePresetSession(&stream,session,values))
        return false;
    message->setMessageID(replaceSound ? presetMessage : presetSessionMessage);
    return message->getAttributes()->setBinary(presetSessionAttribute,stream.getData(),
        static_cast<uint32>(stream.getSize())) == kResultOk && sendMessage(message) == kResultOk;
}

bool Controller::selectPreset(const std::wstring& key, Parameters values) {
    return enqueuePreset({++nextPresetOperation_,key,values,{}});
}

bool Controller::savePreset(const std::filesystem::path& path, const std::wstring& key) {
    return enqueuePreset({++nextPresetOperation_,key,{},path});
}

namespace {
bool writePresetFile(const std::filesystem::path& path, const Parameters& values) {
    MemoryStream component;
    MemoryStream file;
    PresetFile preset(&file);
    preset.setClassID(processorUid);
    if (!save(&component,values) || component.seek(0,IBStream::kIBSeekSet,nullptr) != kResultOk ||
        !preset.writeHeader() || !preset.storeComponentState(&component) || !preset.writeChunkList())
        return false;
    wchar_t temporary[MAX_PATH] {};
    if (!GetTempFileNameW(path.parent_path().c_str(),L"grl",0,temporary))
        return false;
    std::ofstream output(std::filesystem::path(temporary),std::ios::binary | std::ios::trunc);
    output.write(file.getData(),file.getSize());
    output.close();
    if (output && MoveFileExW(temporary,path.c_str(),MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(temporary);
    return false;
}
} // namespace

bool Controller::enqueuePreset(PresetOperation operation) {
    if (presetOperations_.size() >= 32) return false;
    if (operation.path.empty()) ++parameterEditRevision_;
    const auto id = operation.id;
    presetOperations_.push_back(std::move(operation));
    sendNextPreset();
    const auto queued = std::ranges::find(presetOperations_,id,&PresetOperation::id);
    if (queued != presetOperations_.end()) queued->returned = true;
    return completedPresetOperation_ != id || completedPresetSucceeded_;
}

std::optional<bool> Controller::takePresetFailure() {
    const auto failure = presetFailure_;
    presetFailure_.reset();
    return failure;
}

void Controller::finishPreset(bool success, bool advance) {
    const auto& operation = presetOperations_.front();
    if (!success && operation.returned) presetFailure_ = !operation.path.empty();
    completedPresetOperation_ = operation.id;
    completedPresetSucceeded_ = success;
    presetOperations_.pop_front();
    awaitingPresetResult_ = false;
    if (advance) sendNextPreset();
}

void Controller::sendNextPreset() {
    if (awaitingPresetResult_ || presetOperations_.empty()) return;
    const auto& operation = presetOperations_.front();
    const auto id = operation.id;
    const auto action = operation.path.empty() ?
        (operation.projectRevision ? PresetAction::select : PresetAction::prepareSelect) :
        (operation.projectRevision ? PresetAction::commitExport : PresetAction::prepareExport);
    const auto transmission = [&] {
        const auto message = owned(allocateMessage());
        if (!message || !message->getAttributes()) return false;
        MemoryStream stream;
        IBStreamer writer(&stream,kLittleEndian);
        if (!writePresetKey(writer,operation.key) || !writePresetKey(writer,presetSession_.activeKey) ||
            !save(&stream,operation.values)) return false;
        std::array<ParamID,paramCount> pending;
        int32 count = 0;
        if (action == PresetAction::select || action == PresetAction::prepareExport) {
            const auto controller = currentValues();
            for (ParamID p = 0; p < paramCount; ++p)
                if (editorChanges_[p] && editorChanges_[p]->value == controller[p])
                    pending[count++] = p;
        }
        if (!writeGestures(writer,std::span(pending).first(count),editorChanges_)) return false;
        message->setMessageID(presetOperationMessage);
        auto* attributes = message->getAttributes();
        if (attributes->setInt(patchRequestAttribute,id) != kResultOk ||
            attributes->setInt(operationAttribute,int64(action)) != kResultOk ||
            (operation.projectRevision && attributes->setInt(projectRevisionAttribute,
                *operation.projectRevision) != kResultOk) ||
            attributes->setBinary(presetSessionAttribute,stream.getData(),
                static_cast<uint32>(stream.getSize())) != kResultOk) return false;
        awaitingPresetResult_ = true;
        return sendMessage(message) == kResultOk;
    }();
    if (!transmission && !presetOperations_.empty() && presetOperations_.front().id == id)
        finishPreset(false);
}

tresult Controller::receivePresetResult(IMessage* message) {
    if (!awaitingPresetResult_ || presetOperations_.empty()) return kResultOk;
    auto* attributes = message->getAttributes();
    int64 id = 0, action = 0;
    if (!attributes || attributes->getInt(patchRequestAttribute,id) != kResultOk ||
        attributes->getInt(operationAttribute,action) != kResultOk)
        return kResultFalse;
    auto& operation = presetOperations_.front();
    if (operation.id != id) return kResultOk;
    const auto expected = operation.path.empty() ?
        (operation.projectRevision ? PresetAction::select : PresetAction::prepareSelect) :
        (operation.projectRevision ? PresetAction::commitExport : PresetAction::prepareExport);
    if (action != int64(expected)) return kResultOk;
    int64 project = -1;
    if (attributes->getInt(projectRevisionAttribute,project) != kResultOk) {
        finishPreset(false);
        return kResultOk;
    }
    if (expected == PresetAction::prepareSelect) {
        operation.projectRevision = project;
        awaitingPresetResult_ = false;
        sendNextPreset();
        return kResultOk;
    }
    const void* data = nullptr;
    uint32 bytes = 0;
    if (attributes->getBinary(presetSessionAttribute,data,bytes) != kResultOk || !data) {
        finishPreset(false);
        return kResultOk;
    }
    MemoryStream stream(const_cast<void*>(data),bytes);
    PresetSession session;
    Parameters values;
    int64 consumed = 0;
    if (readPresetSession(&stream,session,values) != SessionRead::valid ||
        stream.tell(&consumed) != kResultOk || consumed != bytes) {
        finishPreset(false);
        return kResultOk;
    }
    if (expected == PresetAction::prepareExport) {
        if (!writePresetFile(operation.path,values)) {
            finishPreset(false);
            return kResultOk;
        }
        operation.projectRevision = project;
        operation.values = values;
        awaitingPresetResult_ = false;
        sendNextPreset();
        return kResultOk;
    }
    presetSession_ = std::move(session);
    pendingLegacySession_.reset();
    awaitingLegacySession_ = false;
    finishPreset(true,false);
    if (expected == PresetAction::select) {
        setValues(values);
        if (componentHandler) componentHandler->restartComponent(kParamValuesChanged);
    }
    setDirty(true);
    sendNextPreset();
    return kResultOk;
}

tresult PLUGIN_API Controller::getParamStringByValue(ParamID id, ParamValue value, String128 text) {
    if (id >= paramCount) return kResultFalse;
    copyText(displayValue(static_cast<Param>(id),value,getParamNormalized(ottCrossover) >= .25),text);
    return kResultOk;
}

tresult PLUGIN_API Controller::setParamNormalized(ParamID id, ParamValue value) {
    if (id >= paramCount) return kInvalidArgument;
    return EditController::setParamNormalized(id,normalise(id,value));
}

tresult PLUGIN_API Controller::getMidiControllerAssignment(int32 bus, int16 channel,
        CtrlNumber controller, ParamID& id) {
    if (bus != 0 || channel < 0 || channel > 15) return kResultFalse;
    if (controller == kCtrlModWheel) id = modWheel;
    else if (controller == kCtrlSustainOnOff) id = damper;
    else if (controller == kPitchBend) id = pitchWheel;
    else return kResultFalse;
    return kResultTrue;
}

IPlugView* PLUGIN_API Controller::createView(FIDString name) {
    return name && std::strcmp(name, ViewType::kEditor) == 0 ? createEditor(*this) : nullptr;
}

void Controller::sendPresetGestures(std::span<const ParamID> ids) {
    if (ids.empty()) return;
    const auto message = owned(allocateMessage());
    if (!message || !message->getAttributes()) return;
    MemoryStream stream;
    IBStreamer writer(&stream,kLittleEndian);
    if (!writePresetKey(writer,presetSession_.activeKey) || !writeGestures(writer,ids,editorChanges_)) return;
    message->setMessageID(presetGestureMessage);
    if (message->getAttributes()->setBinary(presetSessionAttribute,stream.getData(),
            static_cast<uint32>(stream.getSize())) == kResultOk)
        sendMessage(message);
}

void Controller::edit(Param id, double value) {
    if (!canEditParameters()) return;
    const auto rounded = normalise(id, value);
    const auto processed = requestProcessorPatch();
    const auto before = currentValues();
    setParamNormalized(id, rounded);
    if (hasRackMacros(before) && std::ranges::find(rackMacroSources,id) != rackMacroSources.end()) {
        auto values = before;
        values[id] = rounded;
        applyRackMacro(values,id,[this](Param target,float mapped) {
            EditController::setParamNormalized(target,mapped);
        });
    }
    const auto after = currentValues();
    const auto issued = gestureClock();
    std::array<ParamID,paramCount> changedIds;
    std::size_t count = 0;
    for (ParamID changed = 0; changed < paramCount; ++changed) {
        if (before[changed] == after[changed]) continue;
        auto& edit = editorChanges_[changed];
        const auto baseline = processed ? (*processed)[changed] : before[changed];
        if (!edit || edit->value != before[changed] ||
            (processed && (baseline == before[changed] ||
                std::ranges::find(edit->pendingValues,baseline) == edit->pendingValues.end())))
            edit = EditorChange {{baseline},before[changed]};
        if (edit->pendingValues.back() != before[changed])
            edit->pendingValues.push_back(before[changed]);
        edit->value = after[changed];
        edit->issued = issued;
        changedIds[count++] = changed;
    }
    sendPresetGestures(std::span(changedIds).first(count));
    performEdit(id, rounded);
}

bool Controller::canEditParameters() const {
    return std::ranges::none_of(presetOperations_,[](const PresetOperation& operation) {
        return operation.path.empty();
    });
}

std::wstring displayValue(Param id, double value, bool xferOtt) {
    const auto n = normalise(id, value);
    const auto step = std::size_t(std::round(n * specs[id].steps));
    if (id >= bvBand01 && id <= bvBand32) return std::to_wstring(int(std::round(127.f*n)));
    switch (id) {
        case waveA: case waveB: return std::wstring(waveNames[step]);
        case fModeA: case fModeB: return std::wstring(filterNames[step]);
        case route: return std::wstring(routeNames[step]);
        case shaper: return std::wstring(shaperNames[step]);
        case shaperPosition: return step == 0 ? L"Before filters" : step == 1 ? L"After A" : step == 2 ? L"After filters" : L"Between filters";
        case targetA: case targetB: return std::wstring(targetNames[step]);
        case patternA: case patternB: return step ? L"Ping-pong" : L"Forward";
        case syncA: case syncB: case oneShotA: case oneShotB: case modOnA: case modOnB:
        case refOnA: case refOnB: case routeBFilter: case routeAFilter:
        case routeAShaper: case routeIntoShaper: case envInvert: case refLegato:
            return step ? L"On" : L"Off";
        case scopeA: case scopeB: case velocityScope: case wheelScope:
            return step == 0 ? L"B" : step == 1 ? L"Both" : L"A";
        case soundSource:
            if (step == 0) return L"Original";
            return ReferenceBank::get().available() ? L"Local Malström" : L"Local bank missing";
        case refWaveA: case refWaveB:
            if (const auto* table = ReferenceBank::get().table(static_cast<int>(step)))
                return std::wstring(table->name.begin(),table->name.end());
            return std::to_wstring(step + 1);
        case chorusEnabled: case chorusSync: case chorusMode: case chorus2Enabled: case chorus2Sync: case chorus2Mode:
        case phaserEnabled: case phaserSync:
        case delaySync: case delayTriplet: case rv7On: case unisonOn: case rvPlateGate: case rvPlateEq:
        case mCompKnee: case mCompAdapt: case ottEnabled: case stereoSwapOn:
        case screamDamageOn: case screamCut: case screamBody:
        case riffMacroEnabled: case sweeperDryOn:
            return step ? L"On" : L"Off";
        case screamType: {
            constexpr std::array types {L"Overdrive",L"Distortion",L"Fuzz",L"Tube",L"Tape",
                L"Feedback",L"Modulation",L"Warp",L"Digital",L"Scream"};
            return types[step];
        }
        case screamEnabled: {
            constexpr std::array modes {L"Bypass",L"Off",L"On"};
            return modes[step];
        }
        case eqEnabled: case eqHighpass: case eqHighShelf: case limiterEnabled: case limiterDetector:
        case limiterSoftClip: case imagerEnabled:
            return step ? L"On" : L"Off";
        case imagerMonitor: return step == 0 ? L"Both" : step == 1 ? L"Low" : L"High";
        case limiterAttack: case limiterRelease:
            return step == 0 ? L"Fast" : step == 1 ? L"Slow" : id == limiterRelease ? L"Auto" : L"Slower";
        case screamBodyType: return std::wstring(1,static_cast<wchar_t>(L'A'+step));
        case delayTime: return std::to_wstring(1 + int(std::round(n * 1999.f))) + L" ms";
        case ottTime: {
            wchar_t text[32];
            if (xferOtt) {
                std::swprintf(text,std::size(text),L"%.0f %%",ThreeBandDynamics::xferTimePercent(n));
                return text;
            }
            const auto time = ThreeBandDynamics::timeMs(n);
            std::swprintf(text,std::size(text),time < 100.f ? L"%.1f ms" : L"%.0f ms", time);
            return text;
        }
        case ottGain: case ottInput: case ottLowGain: case ottMidGain: case ottHighGain: {
            if (n == 0) return L"-inf dB";
            wchar_t text[32];
            const auto gain = id == ottGain ? (xferOtt ? ThreeBandDynamics::inputGain(n) : ThreeBandDynamics::outputGain(n)) :
                id == ottInput ? ThreeBandDynamics::inputGain(n) : ThreeBandDynamics::gainByBand(n);
            std::swprintf(text,std::size(text),L"%+.1f dB",20.f * std::log10(gain));
            return text;
        }
        case ottLowThreshold: case ottMidThreshold: case ottHighThreshold: {
            wchar_t text[32];
            std::swprintf(text,std::size(text),L"%+.1f dB",ThreeBandDynamics::thresholdOffset(n,xferOtt));
            return text;
        }
        case ottLowUp: case ottMidUp: case ottHighUp:
        case ottLowDown: case ottMidDown: case ottHighDown:
            return step ? L"On" : L"Off";
        case ottCrossover: {
            constexpr std::array modes {L"Shrub",L"Xfer Classic",L"Xfer Clean"};
            return modes[step];
        }
        case bvBands: return std::to_wstring(4 << step) + L" bands";
        case bvVocoder: return step ? L"Vocoder" : L"Equalizer";
        case bvFft: return step ? L"FFT" : L"Filter bank";
        case bvCenter: return step ? L"Centered" : L"Left only";
        case bvFreeze: return step ? L"Hold" : L"Live";
        case phaserMonoInput: return step ? L"Left mono" : L"Stereo";
        case quartetStereo: return step ? L"Stereo" : L"Mono sum";
        case bvShift: return std::to_wstring(int(std::round((n*2.f-1.f)*(n >= .5f ? 63.f : 64.f))));
        case audiomaticMode: return step ? L"Hi-Fi" : L"Tape";
        case delayEnabled: case rvPlateMode: case mCompMode: case bvEnabled: case d11Enabled: case comp01Mode:
        case roomMode: case convolutionMode: case quartetMode: case echoMode: case audiomaticPower: {
            constexpr std::array modes {L"Bypass",L"On",L"Off"};
            return modes[step];
        }
        case roomShape: return std::to_wstring(step + 1);
        case convolutionVariant: {
            constexpr std::array responses {L"MM05",L"MM07",L"MM08 / MM09"};
            return responses[step];
        }
        case convolutionHighEq: {
            const auto centered = n * 2.f - 1.f;
            return std::to_wstring(std::lround(centered * (centered >= 0.f ? 63.f : 64.f)));
        }
        case sweeperFlanger: return step == 2 ? L"Flanger" : step == 1 ? L"Phaser" : L"Dry gain";
        case sweeperLfoWave: return step ? L"Triangle" : L"Sine";
        case sweeperPhaserStages: return std::to_wstring(step);
        case sweeperFreqCvSource: case echoFilterCvSource: case echoTriggerCvSource:
        case echoRollCvSource: case echoDelayCvSource: {
            constexpr std::array sources {L"Unplugged",L"Mod A",L"Mod B",L"Filter envelope"};
            return sources[step];
        }
        case echoRightFeedback: case echoRightTime: case echoEnvelope: case echoPingPongPan:
            return std::to_wstring(step - 64);
        case echoInputMode: {
            constexpr std::array modes {L"Normal",L"Triggered",L"Roll"};
            return modes[step];
        }
        case echoTrigger: return step ? L"Pressed" : L"Released";
        case echoDiffuse: case echoFilter: case echoSync: case echoKeepPitch: case echoPingPong:
            return step ? L"On" : L"Off";
        case echoTubeDrive: return step ? L"Tube" : L"Limiter";
        case echoDriveType: {
            constexpr std::array choices {L"Saved type",L"Tube",L"Distortion",L"Overdrive",L"Limiter"};
            return choices[step];
        }
        case sweeperPolarity: return step ? L"Inverted" : L"Normal";
        case sweeperStereo: return step ? L"Independent" : L"Summed";
        case rv7Algorithm: {
            constexpr std::array modes {L"Hall",L"Large Hall",L"Hall 2",L"Large Room",L"Medium Room",
                L"Small Room",L"Gated",L"Low Density",L"Stereo Echoes",L"Pan Room"};
            return modes[step];
        }
        case delaySteps: case voices: return std::to_wstring(1 + step);
        case octaveA: case octaveB: return std::to_wstring(static_cast<int>(step) - 4) + L" oct";
        case subOctave: return std::to_wstring(static_cast<int>(step) - 2) + L" oct";
        case shapeA: case shapeB: return std::wstring(lfoNames[step]);
        case coarseA: case coarseB: return std::to_wstring(int(step) - 12) + L" st";
        case refBendRange: return std::to_wstring(step) + L" st";
        case fineA: case fineB: return std::to_wstring(int(step) - 50) + L" ct";
        case shiftA: case shiftB: return std::to_wstring(int(std::round((n - 0.5f) * 72))) + L" st";
        default: break;
    }
    return std::to_wstring(int(std::round(specs[id].bipolar ? (n * 200 - 100) : n * 100))) + L"%";
}
} // namespace relay
