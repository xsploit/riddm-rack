#include "engine.h"
#include "ModulationReference.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace relay {
namespace {
float wrap(float x) { return x - std::floor(x); }
float bipolar(float x) { return 2.f*x - 1.f; }

float crossfade(float phase) {
    const float x = phase * phase;
    return std::clamp(0.0001611412f + x*(9.86359787f + x*(-32.44407272f + x*(42.52397919f - x*26.45078659f))),0.f,1.f);
}

float clampUnit(float value) { return std::clamp(value,0.f,1.f); }

constexpr std::array<std::array<Param,7>,2> oscParams {{
    {waveA,indexA,motionA,shiftA,octaveA,levelA,patternA},
    {waveB,indexB,motionB,shiftB,octaveB,levelB,patternB}
}};
constexpr std::array<std::array<Param,4>,3> envParams {{
    {attackA,decayA,sustainA,releaseA},
    {attackB,decayB,sustainB,releaseB},
    {attackF,decayF,sustainF,releaseF}
}};
} // namespace

float Engine::Oscillator::next(const WaveBank& bank, double sampleRate, int wave, float noteHz,
                               float index, float motion, float shiftOctaves, bool pingPong) {
    const std::array inputControls {index, std::clamp(shiftOctaves,-3.f,3.f)};
    constexpr std::array ranges {1.f,6.f};
    if (!primed) controls = targetControls = inputControls;
    if (controlPhase == 0) {
        for (int i = 0; i < 2; ++i) {
            if (inputControls[i] != targetControls[i]) {
                retention[i] = std::clamp(1.f - std::abs(controls[i] - inputControls[i]) *
                                           (0.4f / ranges[i]), 0.75f, 0.9999f);
                targetControls[i] = inputControls[i];
            }
            const float error = std::abs(controls[i] - targetControls[i]);
            controls[i] = error < ranges[i] * 1e-5f ? targetControls[i]
                : (1.f - retention[i]) * targetControls[i] + retention[i] * controls[i];
        }
    }
    controlPhase = (controlPhase + 1) % 64;
    const float outerStep = std::clamp(static_cast<float>(noteHz/(2.0*sampleRate)),0.f,0.45f);
    const float shiftRatio = std::exp2(controls[1]);
    const float readStep = 2.f * outerStep * shiftRatio;
    const int band = WaveBank::bandFor(sampleRate, noteHz*shiftRatio);
    constexpr int span = (WaveBank::grainCount - 1) * 32768;
    const auto refresh = [&](Lane& target, float localPhase) {
        int position = static_cast<int>(controls[0] * span + 0.5f) + motionPosition;
        if (pingPong) {
            position %= 2 * span;
            if (position > span)
                position = 2 * span - position;
        } else if (position > span) {
            position %= span;
        }
        target.grain = static_cast<float>(position) / 32768.f;
        target.samplePhase = wrap(localPhase * 2.f * shiftRatio);
        target.readStep = readStep;
        target.band = band;
        target.wave = wave;
        target.gain = clampUnit((0.5f - readStep) * 24.f);
        const auto effectiveMotion = std::clamp(motion,-8.f,8.f);
        const int delta = effectiveMotion < -5.99f ? 0
            : static_cast<int>(std::round(32768.f * std::exp2(std::round(effectiveMotion*120.f)/120.f)));
        motionPosition = (motionPosition + delta) % (2 * span);
    };

    if (!primed) {
        refresh(lane[0],0.f);
        refresh(lane[1],-0.5f);
        primed = true;
    }
    const float a = bank.sample(lane[0].wave,lane[0].band,lane[0].grain,lane[0].samplePhase) * lane[0].gain;
    const float b = bank.sample(lane[1].wave,lane[1].band,lane[1].grain,lane[1].samplePhase) * lane[1].gain;
    const float weight = crossfade(outerPhase - 0.5f);
    const float mixed = (a-b)*weight + b;
    // A low fixed cutoff keeps bass fundamentals intact for the original graintables.
    dc += ((mixed-dc) * static_cast<float>(8.0/sampleRate));
    for (auto& grain : lane)
        grain.samplePhase = wrap(grain.samplePhase + grain.readStep);

    // The crossing sample is read before the lane is replaced.
    const auto next = outerPhase + outerStep;
    if (outerPhase < 0.5f && next >= 0.5f)
        refresh(lane[0],next-1.f);
    if (next >= 1.f)
        refresh(lane[1],next-1.5f);
    outerPhase = wrap(next);
    return mixed-dc;
}

void Engine::Voice::clear() {
    active = held = sustained = false;
    referenceNote = referenceDeselected = false;
    referenceFade = referenceFadeTarget = 1.f;
    referenceFadeStep = 0.f;
    referenceOsc = {};
    osc = {};
    lfo = {};
    referenceLfo = {};
    referenceShapes = {};
    refreshReferenceParameters = false;
    referenceLfoOutput = {};
    referenceEnv = {};
    referenceSample = 0;
    referenceSubLevel = referenceSubTarget = referenceSubStep = 0.f;
    for (auto& e : env) e.reset();
    for (auto& f : filter) f.reset();
    for (auto& shape : shaping) shape.reset();
    filterTick = quietSamples = 0;
    subPhase = 0.;
}

void Engine::Voice::triggerEnvelopes() {
    for (auto& e : env) e.trigger();
    lfo = {};
    referenceLfo = {};
    referenceLfoOutput = {};
}

void Engine::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    bank_ = &WaveBank::get();
    refBank_ = &ReferenceBank::get();
    if (refBank_->available()) referenceTables_.prepare(sampleRate);
    envelopeTable_ = Envelope::build(sampleRate);
    referenceFadeCoefficient_ = static_cast<float>(std::max(1.e-8,std::pow(251.1886437574003,-16000. / sampleRate)));
    for (std::size_t i = 0; i < referenceGainTable_.size(); ++i)
        referenceGainTable_[i] = static_cast<float>(std::exp(double(i)*0.011512925470000001 - 11.0524084512));
    for (int i = 0; i < 128; ++i) {
        const float blockStep = modulation_reference::portamentoCoefficient(i,sampleRate);
        referenceGlideTable_[i] = blockStep;
        referenceLfoSteps_[i] = modulation_reference::freeIncrement(i,sampleRate);
        glideTable_[i] = i == 0 ? 1.f : static_cast<float>(-std::expm1(std::log1p(-double(blockStep)) / 64.0));
    }
    for (auto& voice : voices_)
        for (auto& filter : voice.filter) filter.prepare(sampleRate);
    reset();
}

void Engine::reset(bool keepCvSchedule) {
    for (auto& voice : voices_) {
        voice.clear();
        // The factory noise seed belongs to the physical voice, not the note.
        voice.referenceShaper.reset(0x94941313u);
    }
    age_ = 0;
    legatoNotes_ = {};
    legatoMode_ = false;
    lastReferenceVoice_ = nullptr;
    sustainDown_ = referenceDamperDown_ = hasLastNote_ = false;
    beat_ = 0;
    bpm_ = 0;
    referenceRackTempo_.reset();
    playing_ = hasTransportBeat_ = false;
    cvLfo_ = {};
    if (!keepCvSchedule) {
        cvShapes_ = {};
        cvSample_ = 0;
        referenceControls_ = {};
        referenceVoiceModulation_ = {};
    }
    cvEnvelope_ = {};
    cvOutput_ = {};
    cvReleasePending_ = false;
    masterNormaliser_ = 1.f;
}

void Engine::beginBlock(Transport transport) {
    bpm_ = transport.bpm;
    playing_ = transport.playing;
    hasTransportBeat_ = transport.hasBeat && std::isfinite(transport.beat);
    if (transport.playing && hasTransportBeat_)
        beat_ = transport.beat;
}

Engine::Voice& Engine::allocateReferenceVoice(int note, int limit) {
    const auto slotsEnd = voices_.begin() + limit + referenceTailSlots;
    const auto isSelected = [](const Voice& voice) { return voice.active && !voice.referenceDeselected; };
    const auto deselect = [&](int incomingNote) {
        int low = incomingNote;
        int high = incomingNote;
        for (const auto& voice : voices_) {
            if (!isSelected(voice)) continue;
            low = std::min(low,voice.note);
            high = std::max(high,voice.note);
        }
        Voice* victim = nullptr;
        std::uint64_t bestScore = 0;
        for (auto& voice : voices_) {
            if (!isSelected(voice)) continue;
            const int pitchBonus = voice.note == low ? 0 : voice.note == high ? 0x10000 : 0x20000;
            const int releaseBonus = voice.sustained ? 0x100000 : !voice.held ? 0x200000 : 0;
            const auto score = (voice.note == incomingNote ? 0x1000000 : 0) + pitchBonus + releaseBonus
                + std::min<std::uint64_t>(age_ - voice.age,65535);
            if (score < bestScore) continue;
            victim = &voice;
            bestScore = score;
        }
        victim->referenceDeselected = true;
        victim->age = ++age_;
    };

    auto selected = std::count_if(voices_.begin(),voices_.end(),isSelected);
    while (selected > limit) {
        deselect(60);
        --selected;
    }
    if (selected == limit)
        deselect(note);

    const auto firstFree = std::find_if(voices_.begin(),slotsEnd,[](const Voice& voice) { return !voice.active; });
    if (firstFree != slotsEnd)
        return *firstFree;
    Voice* oldestTail = nullptr;
    for (auto slot = voices_.begin(); slot != slotsEnd; ++slot) {
        if (slot->referenceDeselected && (!oldestTail || slot->age <= oldestTail->age))
            oldestTail = &*slot;
    }
    return *oldestTail;
}

void Engine::noteOn(int note, int channel, int noteId, float intensity, const Parameters& settings) {
    if (note < 0 || note > 127 || !std::isfinite(intensity))
        return;
    if (!playing_ && std::none_of(voices_.begin(),voices_.end(),[](const auto& v) { return v.held && !v.referenceDeselected; }))
        beat_ = 0;
    const int limit = 1 + choice(settings,relay::voices);
    const bool reference = settings[soundSource] >= .5f;
    const bool legato = reference && settings[refLegato] >= .5f;
    if (legatoMode_ != legato) {
        legatoMode_ = legato;
        legatoNotes_ = {};
    }
    if (legato) {
        auto* key = &*std::min_element(legatoNotes_.begin(),legatoNotes_.end(),
            [](const HeldNote& a,const HeldNote& b) { return a.age < b.age; });
        for (auto& current : voices_) {
            if (!current.held || current.referenceDeselected || current.channel != channel) continue;
            if (current.note == note) return;
            *key = {++age_,note,channel,noteId,clampUnit(intensity)};
            current.note = note;
            current.id = noteId;
            current.velocity = lastVelocity_ = key->velocity;
            current.age = key->age;
            lastNote_ = static_cast<float>(note);
            return;
        }
        *key = {age_+1,note,channel,noteId,clampUnit(intensity)};
    }
    int occupied = 0;
    Voice* firstFree = nullptr;
    Voice* oldest = nullptr;
    if (!reference) {
        for (auto currentIt = voices_.begin(); currentIt != voices_.begin() + maxVoices; ++currentIt) {
            auto& current = *currentIt;
            if (!current.active) {
                if (!firstFree) firstFree = &current;
                continue;
            }
            ++occupied;
            if (!oldest || (!current.held && oldest->held) ||
                (current.held == oldest->held && current.age < oldest->age))
                oldest = &current;
        }
    }
    const bool glideEnabled = modulation_reference::envelopeIndex(settings[glide]) > 0;
    const bool inheritReferenceGlide = reference && !legato && glideEnabled && lastReferenceVoice_;
    const float rawVelocity = std::round(clampUnit(intensity) * 127.f);
    // Save the seed before allocation, which may reuse the preceding physical slot.
    const float referencePitch = inheritReferenceGlide ? lastReferenceVoice_->referencePitch : float(note);
    const float referenceVelocity = inheritReferenceGlide ? lastReferenceVoice_->referenceVelocity : rawVelocity;
    auto& voice = reference ? allocateReferenceVoice(note,limit) :
        *(occupied >= limit || !firstFree ? oldest : firstFree);
    voice.clear();
    voice.referenceNote = reference;
    voice.age = ++age_;
    // Keep a newly triggered voice after still-sounding voices, even in a reused slot.
    const auto slot = static_cast<std::size_t>(&voice - voices_.data());
    const auto position = std::find(referenceVoiceOrder_.begin(),referenceVoiceOrder_.end(),slot);
    std::rotate(position,position + 1,referenceVoiceOrder_.end());
    voice.note = note;
    voice.channel = channel;
    voice.id = noteId;
    voice.velocity = clampUnit(intensity);
    const bool slide = hasLastNote_ && glideEnabled;
    voice.currentNote = slide ? lastNote_ : static_cast<float>(note);
    voice.currentVelocity = slide ? lastVelocity_ : voice.velocity;
    voice.referencePitch = referencePitch;
    voice.referenceVelocity = referenceVelocity;
    if (reference) lastReferenceVoice_ = &voice;
    else if (lastReferenceVoice_ == &voice) lastReferenceVoice_ = nullptr;
    lastNote_ = static_cast<float>(note);
    lastVelocity_ = voice.velocity;
    hasLastNote_ = true;
    voice.pan = (float((voice.age * 7) % 13) / 6.f) - 1.f;
    voice.shaping[0].reset(0x12481248U ^ static_cast<unsigned>(voice.age));
    voice.shaping[1].reset(0x12481248U ^ static_cast<unsigned>(voice.age * 7));
    voice.active = voice.held = true;
    voice.triggerEnvelopes();
    if (reference) triggerReferenceCv(settings);
}

void Engine::noteOff(int note, int channel, int noteId, bool damperDown, std::optional<bool> rackDamper) {
    const auto matches = [=](int pitch, int id) { return noteId >= 0 ? id == noteId : pitch == note; };
    const HeldNote* fallback = nullptr;
    if (legatoMode_) {
        for (auto& key : legatoNotes_) {
            if (!key.age || key.channel != channel) continue;
            if (matches(key.pitch,key.id)) key.age = 0;
            else if (!fallback || key.age > fallback->age) fallback = &key;
        }
    }
    Voice* target = nullptr;
    for (auto& voice : voices_) {
        if (!voice.held || voice.referenceDeselected || voice.channel != channel) continue;
        if (matches(voice.note,voice.id) && (!target || voice.age < target->age)) target = &voice;
    }
    if (target && fallback) {
        target->note = fallback->pitch;
        target->id = fallback->id;
        target->velocity = lastVelocity_ = fallback->velocity;
        lastNote_ = static_cast<float>(fallback->pitch);
        return;
    }
    if (target) releaseVoice(*target,target->referenceNote ? rackDamper.value_or(damperDown) : damperDown);
}

void Engine::releaseVoice(Voice& voice, bool damperDown) {
    if (voice.referenceNote) {
        if (voice.held) voice.age = ++age_;
        cvReleasePending_ |= !damperDown;
    }
    voice.held = false;
    voice.sustained = damperDown;
    if (!damperDown) for (auto& envelope : voice.env) envelope.close();
}

void Engine::releaseSustainedVoices(bool reference) {
    for (auto& voice : voices_) {
        if (voice.sustained && !voice.referenceDeselected && voice.referenceNote == reference)
            releaseVoice(voice,false);
    }
}

void Engine::setReferenceDamper(bool down) {
    if (referenceDamperDown_ && !down) releaseSustainedVoices(true);
    referenceDamperDown_ = down;
}

void Engine::releaseReferenceNotes() {
    legatoNotes_ = {};
    for (auto& voice : voices_) {
        if (voice.active && voice.referenceNote && !voice.referenceDeselected && (voice.held || voice.sustained))
            releaseVoice(voice,false);
    }
}

void Engine::tickReferenceVoiceSlots(std::size_t slot) {
    std::size_t rank = 0;
    for (const auto index : referenceVoiceOrder_) {
        auto& voice = voices_[index];
        if (!voice.active) continue;
        voice.refreshReferenceParameters = slot == rank % 8;
        if (!voice.referenceDeselected || voice.referenceSample != 0 ||
            voice.referenceFadeTarget * referenceFadeCoefficient_ >= 1.e-5f)
            ++rank;
    }
}

Engine::Output Engine::process(const Parameters& p, const VoiceModulation* rackVoiceModulation) {
    Stereo out;
    if (!bank_) return {};
    const auto sr = static_cast<float>(sampleRate_);
    const auto tempo = static_cast<float>(std::isfinite(bpm_) && bpm_ >= 1.0 && bpm_ <= 999.0 ? bpm_ : 120.0);
    const double currentBeat = beat_;
    beat_ += double(tempo)/(60.0*sampleRate_);
    const bool useReference = p[soundSource] >= 0.5f;
    const auto controlSlot = cvSample_ / 64;
    const bool cvBoundary = cvSample_ % 64 == 0;
    const bool readReferenceTargets = cvSample_ == 0;
    const bool refreshCvShape = cvSample_ == 3 * 64;
    cvSample_ = (cvSample_ + 1) % (8 * 64);
    if (useReference && !refBank_->available()) return {};
    const bool pedal = p[damper] >= 0.5f;
    if (sustainDown_ && !pedal) releaseSustainedVoices(false);
    sustainDown_ = pedal;
    if (!rackVoiceModulation) setReferenceDamper(pedal);
    if (rackVoiceModulation && readReferenceTargets)
        referenceVoiceModulation_ = *rackVoiceModulation;
    if (useReference && cvBoundary) {
        const auto* rackModulation = rackVoiceModulation ? &referenceVoiceModulation_ : nullptr;
        const auto* rackTargets = rackModulation ? &rackModulation->targets : nullptr;
        if (rackVoiceModulation) tickReferenceVoiceSlots(controlSlot);
        tickReferenceControls(p,readReferenceTargets,rackTargets);
        tickReferenceCv(p,tempo,currentBeat,refreshCvShape,rackModulation);
    }
    const float glideCoefficient = glideTable_[modulation_reference::envelopeIndex(p[glide])];
    const float subGain = .5f * p[subLevel];
    const float subTune = static_cast<float>(choice(p,subOctave) - 2);
    const float subBend = bipolar(p[pitchWheel]) * (useReference ? choice(p,refBendRange) : 2) / 12.f;
    float sub = 0.f;
    const auto addSub = [&](Voice& voice, float amplitude) {
        if (subGain == 0.f)
            return;
        const auto octave = (voice.currentNote - 69.f) / 12.f + subTune + subBend;
        const double step = std::min(.45, 440. * std::exp2(octave) / sampleRate_);
        const float velocityGain = 1.f + p[velocity] * (voice.currentVelocity - 1.f);
        sub += static_cast<float>(std::sin(2. * std::numbers::pi * voice.subPhase))
            * amplitude * velocityGain;
        voice.subPhase += step;
        if (voice.subPhase >= 1.)
            voice.subPhase -= 1.;
    };
    float active = 0.f;
    bool referenceActive = false;
    bool referenceSignal = false;
    for (std::size_t index = 0; index < voices_.size(); ++index) {
        auto& voice = voices_[useReference ? referenceVoiceOrder_[index] : index];
        if (!voice.active) continue;
        if (useReference) {
            referenceActive = true;
            if (voice.referenceDeselected && voice.referenceSample == 0) {
                voice.referenceFade = voice.referenceFadeTarget;
                voice.referenceFadeTarget *= referenceFadeCoefficient_;
                voice.referenceFadeStep = (voice.referenceFadeTarget - voice.referenceFade) / 32.f;
            }
            const auto sample = voice.referenceSample;
            mixReferenceVoice(voice,p,tempo,out,referenceSignal,rackVoiceModulation != nullptr);
            addSub(voice,voice.referenceSubLevel * voice.referenceFade);
            if (sample % 2 != 0)
                voice.referenceSubLevel += voice.referenceSubStep;
            if (voice.referenceDeselected && sample % 2 != 0)
                voice.referenceFade += voice.referenceFadeStep;
            if (voice.referenceDeselected && sample == 63 && voice.referenceFadeTarget < 1.e-5f)
                voice.active = false;
            continue;
        }
        voice.currentNote += (float(voice.note) - voice.currentNote) * glideCoefficient;
        voice.currentVelocity += (voice.velocity - voice.currentVelocity) * glideCoefficient;
        std::array<float,3> env;
        for (int i = 0; i < 3; ++i) {
            const auto& ids = envParams[i];
            env[i] = voice.env[i].tick(envelopeTable_,p[ids[0]],p[ids[1]],p[ids[2]],p[ids[3]]);
        }
        const bool tail = !voice.held && !voice.sustained && voice.env[0].finished() && voice.env[1].finished();
        ++active;
        std::array<std::array<float,8>,2> mod {};
        const int destinationA = choice(p,targetA);
        const int destinationB = choice(p,targetB);
        const float da = bipolar(p[depthA]);
        const float db = bipolar(p[depthB]);
        const float a = voice.lfo[0].tick(choice(p,shapeA),p[rateA],p[syncA] >= 0.5f,p[oneShotA] >= 0.5f,tempo,sampleRate_,playing_,currentBeat);
        const float b = voice.lfo[1].tick(choice(p,shapeB),p[rateB],p[syncB] >= 0.5f,p[oneShotB] >= 0.5f,tempo,sampleRate_,playing_,currentBeat);
        const auto levelDelta = [](float curve, float depth) {
            return (curve - std::copysign(1.f,depth))*depth;
        };
        const auto amount = [&](int target, float curve, float depth) {
            switch (target) {
                case 0: return curve * 3.f * depth*depth*depth;
                case 1: return curve * depth * std::abs(depth);
                case 4: return 0.5f * levelDelta(curve, depth * std::abs(depth));
                case 5: return curve * depth*depth*depth;
                default: return curve * depth;
            }
        };
        const float scaleA = destinationB == 7 ? 1.f + levelDelta(b,db) : 1.f;
        const auto aDepth = amount(destinationA,a,da) * std::clamp(scaleA,-1.f,1.f);
        const float scaleB = destinationA == 7 && destinationB != 7 ? 1.f + levelDelta(a,da) : 1.f;
        const auto bDepth = amount(destinationB,b,db) * std::clamp(scaleB,-1.f,1.f);
        const int aScope = choice(p,scopeA);
        const int bScope = choice(p,scopeB);
        for (int i = 0; i < 2; ++i) {
            if (routesToOscillator(aScope,i)) mod[i][destinationA] += aDepth;
            if (routesToOscillator(bScope,i)) mod[i][destinationB] += bDepth;
        }
        const float wheel = p[modWheel] * p[wheelDepth];
        const float noteGain = 1.f + p[velocity]*(voice.currentVelocity-1.f);
        const float noteOctave = (voice.currentNote - 69.f) / 12.f;
        std::array<float,2> signal;
        for (int i = 0; i < 2; ++i) {
            const auto& ids = oscParams[i];
            const auto& m = mod[i];
            const float bend = bipolar(p[pitchWheel])/6.f + m[0];
            const float levelMod = clampUnit(1.f + m[4]);
            const float hz = 440.f * std::exp2(noteOctave + float(choice(p,ids[4])-4) + bend);
            signal[i] = voice.osc[i].next(*bank_, sampleRate_,choice(p,ids[0]),hz,
                clampUnit(p[ids[1]] + m[1] + wheel*0.26f),
                bipolar(p[ids[2]])*6.f + m[3]*12.f,
                bipolar(p[ids[3]])*3.f + m[2]*3.f + wheel*0.55f, p[ids[6]] >= 0.5f)
                * p[ids[5]] * env[i] * levelMod * noteGain;
        }

        const auto cutoff = [&](Param cutoffId, Param envId, Param trackId, int side) {
            const float tracking = (voice.currentNote - 60.f) * p[trackId]/12.f;
            return MotionFilter::cutoffOctaves(p[cutoffId]) + tracking +
                bipolar(p[envId])*env[2]*8.f + mod[side][5]*8.f + wheel;
        };
        const std::array modes {static_cast<FilterMode>(choice(p,fModeA)),
                                static_cast<FilterMode>(choice(p,fModeB))};
        for (int i = 0; i < 2; ++i) {
            if (voice.filterTick == 0 || modes[i] != voice.filterMode[i]) {
                const bool first = i == 0;
                voice.filter[i].set(modes[i], cutoff(first ? cutoffA : cutoffB,
                    first ? envA : envB, first ? trackA : trackB,i), p[first ? resA : resB]);
                voice.filterMode[i] = modes[i];
            }
        }
        voice.filterTick = (voice.filterTick + 1) % 64;
        const auto filterA = [&](float x) { return voice.filter[0].process(x); };
        const auto filterB = [&](float x) { return voice.filter[1].process(x); };
        const auto mode = static_cast<ShapeMode>(choice(p,shaper));
        for (auto& s : voice.shaping) s.set(mode,p[drive]);
        const auto waveshape = [&](float x, int channel = 0) { return voice.shaping[channel].process(x); };
        const int shapePosition = choice(p,shaperPosition);
        if (shapePosition == 0) {
            signal[0] = waveshape(signal[0]);
            signal[1] = waveshape(signal[1],1);
        }
        const auto afterA = [&](float x) { return shapePosition == 1 ? waveshape(x) : x; };
        const float sum = (signal[0]+signal[1])*0.5f;
        switch (choice(p,route)) {
            case 0: signal = {afterA(filterA(signal[0])),filterB(signal[1])}; break;
            case 1: {
                const float first = filterA(sum);
                const auto value = filterB(shapePosition == 3 ? waveshape(first) : afterA(first));
                signal = {value,value};
                break;
            }
            case 2: {
                const float first = filterB(sum);
                const auto value = afterA(filterA(shapePosition == 3 ? waveshape(first) : first));
                signal = {value,value};
                break;
            }
            case 3: signal = {afterA(filterA(sum)),filterB(sum)}; break;
            default: {
                const float filteredB = filterB(signal[1]);
                const float feed = signal[0] + filteredB;
                signal = {afterA(filterA(shapePosition == 3 ? waveshape(feed) : feed)),filteredB};
                break;
            }
        }
        if (shapePosition == 2) {
            signal[0] = waveshape(signal[0]);
            signal[1] = waveshape(signal[1],1);
        }
        if (tail && std::max(std::abs(signal[0]),std::abs(signal[1])) < 2e-5f)
            ++voice.quietSamples;
        else
            voice.quietSamples = 0;
        if (voice.quietSamples >= static_cast<int>(0.10f * sr)) {
            voice.active = false;
            --active;
            continue;
        }
        const float width = p[spread];
        const float pan = std::clamp(voice.pan*width*0.32f + (mod[0][6]+mod[1][6])*0.275f,-0.8f,0.8f);
        const float cross = 0.5f*(1.f-width);
        out.left += (signal[0]*(1.f-cross) + signal[1]*cross)*(1.f-pan);
        out.right += (signal[1]*(1.f-cross) + signal[0]*cross)*(1.f+pan);
        addSub(voice,voice.env[0].value());
    }
    if (useReference) {
        auto& controls = referenceControls_;
        const float cross = controls.crossfeed.value;
        const float master = controls.masterGain.value;
        const bool outputGainActive = std::max(master,controls.masterGain.target) >= 1.e-8f;
        // Native output gain and crossfeed advance after each stereo sample pair.
        if (cvSample_ % 2 == 0) {
            controls.crossfeed.value += controls.crossfeed.step;
            controls.masterGain.value += controls.masterGain.step;
        }
        const Stereo signal = controls.mono ? Stereo{master*out.left,master*out.left} :
            Stereo{master*(out.left + cross*out.right),master*(out.right + cross*out.left)};
        return {signal,
            sub * subGain * master * 10.f,cvOutput_,referenceActive,referenceSignal && outputGainActive};
    }
    const float normaliser = 1.f / std::sqrt(std::max(1.f,active));
    masterNormaliser_ += (normaliser - masterNormaliser_) * std::min(1.f,250.f/sr);
    const float scale = 1.38f * p[gain]*p[gain] * masterNormaliser_;
    out.left = std::tanh(out.left*scale);
    out.right = std::tanh(out.right*scale);
    return {out, sub * subGain * scale,{},active > 0.f};
}
} // namespace relay
