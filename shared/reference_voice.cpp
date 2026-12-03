#include "engine.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace relay {
namespace {
float signedAmount(float n) { return 2.f*n - 1.f; }
float signedSquare(float n) { return n * std::abs(n); }
float cube(float n) { return n*n*n; }
float signedPull(float x, float depth) { return depth * (depth > 0.f ? x-1.f : x); }
constexpr std::array<std::array<Param,5>,2> referenceLfoIds {{
    {shapeA,rateA,oneShotA,syncA,modOnA}, {shapeB,rateB,oneShotB,syncB,modOnB}
}};
constexpr std::array<std::array<Param,14>,2> referenceOscillatorIds {{
    {refWaveA,refOnA,octaveA,coarseA,fineA,indexA,motionA,shiftA,levelA,
     attackA,decayA,sustainA,releaseA,refVelocityA},
    {refWaveB,refOnB,octaveB,coarseB,fineB,indexB,motionB,shiftB,levelB,
     attackB,decayB,sustainB,releaseB,refVelocityB}
}};

float bipolarDetent(float normalized) {
    return std::round(signedAmount(normalized) * (normalized > .5f ? 63.f : 64.f));
}

float unitBipolarDetent(float normalized) {
    return bipolarDetent(normalized) * (normalized > .5f ? (1.f / 63.f) : (1.f / 64.f));
}

float unitDetent(float normalized) {
    return modulation_reference::envelopeIndex(normalized) * (1.f / 127.f);
}

float levelDetentDb(float normalized) {
    return modulation_reference::envelopeIndex(normalized) * (84.f / 127.f) - 60.f;
}

float referenceLfoRate(const Parameters& p, std::size_t side) {
    return side == 1 && p[riffMacroEnabled] >= .5f ?
        std::lerp(p[riffMacroMin],p[riffMacroMax],p[riffMacro]) : p[referenceLfoIds[side][1]];
}

} // namespace

void Engine::ReferenceControl::setTarget(float value) {
    if (value != target) {
        retention = std::clamp(1.f - (std::abs(current - value) * .4f) / span, .75f, .9999f);
        target = value;
    }
}

void Engine::ReferenceControl::tick() {
    if (current != target) {
        current = (1.f - retention) * target + retention * current;
        if (std::abs(current - target) < span * 1.e-5f)
            current = target;
    }
}

Engine::VoiceTargets Engine::voiceTargets(const Parameters& p) {
    return {
        .index = {p[indexA],p[indexB]},
        .shift = {p[shiftA],p[shiftB]},
        .motion = {p[motionA],p[motionB]},
        .cutoff = {p[cutoffA],p[cutoffB]},
        .decay = {p[decayA],p[decayB]},
        .modRates = {modulation_reference::envelopeIndex(referenceLfoRate(p,0)),
                     modulation_reference::envelopeIndex(referenceLfoRate(p,1))},
        .pitch = p[modPitch],
        .modIndex = p[modIndex],
        .modShift = p[modShift],
        .modLevel = p[modLevel],
        .modCutoff = p[modCutoff],
        .modCross = p[modCross],
        .modMotion = p[modMotion],
        .drive = p[drive],
    };
}

void Engine::tickReferenceControls(const Parameters& p, bool readNewTargets, const VoiceTargets* rackTargets) {
    auto& controls = referenceControls_;
    if (readNewTargets) {
        const auto targets = rackTargets ? *rackTargets : voiceTargets(p);
        for (std::size_t side = 0; side < controls.voice.size(); ++side) {
            auto& control = controls.voice[side];
            const auto& ids = referenceOscillatorIds[side];
            const float shift = bipolarDetent(targets.shift[side]);
            control.index.setTarget(unitDetent(targets.index[side]));
            control.shift.setTarget(shift * (shift > 0.f ? .0476190522f : .046875f));
            control.levelDb.setTarget(levelDetentDb(p[ids[8]]));
            control.cutoff.setTarget(modulation_reference::envelopeIndex(targets.cutoff[side]) * .0625f - 3.f);
            control.resonance.setTarget(unitDetent(p[side == 0 ? resA : resB]));
        }
        controls.drive.setTarget(unitDetent(targets.drive));
        controls.filterEnvelope.setTarget(modulation_reference::envelopeIndex(p[refEnvAmount]) * (8.f / 127.f));
        controls.master.setTarget(levelDetentDb(p[gain]));
        controls.spread.setTarget(modulation_reference::envelopeIndex(p[spread]) * -.28346455097198486f);
    }
    for (auto& control : controls.voice) {
        control.index.tick();
        control.shift.tick();
        control.levelDb.tick();
        control.cutoff.tick();
        control.resonance.tick();
    }
    controls.drive.tick();
    controls.filterEnvelope.tick();
    controls.master.tick();
    controls.spread.tick();
    const float masterDb = controls.master.current;
    const float spreadDb = controls.spread.current;
    controls.masterGain.begin(masterDb < -59.9900016784668f ? 0.f : .1f * referenceGain(masterDb));
    controls.crossfeed.begin(spreadDb < -35.900001525878906f ? 0.f : referenceGain(spreadDb));
    controls.mono = controls.crossfeed.value >= .99f && controls.crossfeed.target >= .99f;
}

float Engine::referenceGain(float db) const {
    const int index = static_cast<int>(((std::clamp(db,-96.f,96.f) + 96.f) * 10.f) + .49998998641967773f);
    return referenceGainTable_[static_cast<std::size_t>(index)];
}
void Engine::FactoryOscillator::begin(const ReferenceBank::Table& wave, const ReferenceOscillatorTables& tables,
    float note, int octave, float index, float motion, float shift, float initialGain, float newGain,
    float noteStartMotion) {
    gain = targetGain;
    if (table != &wave) {
        // A new note builds its two initial grains before applying voice modulation.
        const float resetMotion = table ? motion : noteStartMotion;
        table = &wave;
        dsp.reset(wave.wave,tables,note,index,resetMotion,shift,octave);
        gain = initialGain;
    }
    targetGain = newGain;
    gainStep = (targetGain - gain) / static_cast<float>(output.size() / 2);
    hasSignal = std::max(gain,targetGain) >= modulation_reference::envelopeFloor;
    if (hasSignal)
        dsp.render(note,index,motion,shift,output,octave);
    else
        output.fill(0.f);
}

Engine::ReferenceGainRamp Engine::FactoryOscillator::scaledGain(float startScale, float endScale) const {
    const float start = gain * startScale;
    const float end = targetGain * endScale;
    ReferenceGainRamp ramp;
    ramp.target = start >= 1.e-8f ? start : 0.f;
    ramp.begin(end >= 1.e-8f ? end : 0.f);
    return ramp;
}

float Engine::FactoryOscillator::sample(std::size_t index) {
    const float value = output[index] * gain;
    if (index % 2 != 0)
        gain += gainStep;
    return value;
}

void Engine::triggerReferenceCv(const Parameters& p) {
    using namespace modulation_reference;
    cvLfo_ = {};
    if (!referenceRackTempo_) {
        for (std::size_t side = 0; side < cvShapes_.size(); ++side)
            cvShapes_[side] = refBank_ ? refBank_->shape(choice(p,referenceLfoIds[side][0])) : nullptr;
    }
    cvReleasePending_ = false;
    const auto& attack = envelopeTable_[envelopeIndex(p[attackF])];
    const float decay = envelopeTable_[envelopeIndex(p[decayF])].decayRelease;
    const float sustain = envelopeTable_[envelopeIndex(p[sustainF])].sustain;
    cvEnvelope_.trigger(p[attackF],std::min(1.f,attack.attack * 64.f),decay,sustain);
}

void Engine::tickReferenceCv(const Parameters& p, float bpm, double beat, bool refreshShape,
                             const VoiceModulation* rackModulation) {
    using namespace modulation_reference;
    const auto modulators = rackModulation ? rackModulation->modulators : voiceModulators(p);
    std::array<float*,2> outputs {&cvOutput_.modA,&cvOutput_.modB};
    for (std::size_t side = 0; side < cvLfo_.size(); ++side) {
        const auto& modulator = modulators[side];
        auto* shape = cvShapes_[side];
        // The first MalstrÃƒÂ¶m in a rack starts with shape zero and refreshes at slot three.
        if (!referenceRackTempo_ || refreshShape)
            shape = refBank_->shape(modulator.shape);
        else if (!shape)
            shape = refBank_->shape(0);
        if (!shape) continue;
        auto& state = cvLfo_[side];
        const Curve curve {shape->knots.data(),shape->knots.size(),shape->linear};
        const bool once = modulator.oneShot;
        if (shape != cvShapes_[side]) {
            state.changeCurve(curve,once);
            cvShapes_[side] = shape;
        }
        const int detent = rackModulation ? rackModulation->targets.modRates[side] :
            envelopeIndex(referenceLfoRate(p,side));
        if (modulator.sync) {
            constexpr double ticksPerBeat = 15360.;
            const double period = beatPeriods[(15 * detent) / 127];
            const float periodTicks = static_cast<float>(period * ticksPerBeat);
            if (referenceRackTempo_) {
                const auto tick = referenceRackTempo_->absoluteTick;
                const float phase = tick && !once ? static_cast<float>(*tick) / periodTicks :
                    static_cast<float>(state.phase + referenceRackTempo_->stationaryStep / periodTicks);
                state.seek(curve,phase,once);
            } else if (playing_ && hasTransportBeat_ && !once) {
                constexpr double maxBeat = std::numeric_limits<int>::max() / ticksPerBeat;
                double position = beat;
                if (position < 0. || position > maxBeat) {
                    const double loop = period * shape->knots.back().phase;
                    position = std::fmod(position,loop);
                    if (position < 0.) position += loop;
                }
                const float ticks = static_cast<float>(std::ceil(position * ticksPerBeat - 1.e-8));
                state.seek(curve,ticks / periodTicks,false);
            } else {
                const double milliBpm = std::round(static_cast<double>(bpm) * 1000.0);
                const double ticks = (((1. / 60000.) / sampleRate_) * milliBpm) * (ticksPerBeat * 64.);
                state.seek(curve,static_cast<float>(state.phase + ticks / periodTicks),once);
            }
        } else {
            advanceFree(state,curve,detent,referenceLfoSteps_[detent],once);
        }
        // The CV port publishes the advanced phase, even while no voice is sounding.
        *outputs[side] = modulator.enabled ? state.value(curve) : 0.f;
    }

    const auto& attack = envelopeTable_[envelopeIndex(p[attackF])];
    const float decay = envelopeTable_[envelopeIndex(p[decayF])].decayRelease;
    const float release = envelopeTable_[envelopeIndex(p[releaseF])].decayRelease;
    auto& env = cvEnvelope_;
    env.sustain = envelopeTable_[envelopeIndex(p[sustainF])].sustain;
    if (cvReleasePending_) {
        env.release(release);
        cvReleasePending_ = false;
    }
    switch (env.stage) {
        case Stage::Attack: env.coefficient = std::min(1.f,attack.attack * 64.f); break;
        case Stage::Decay: env.coefficient = decay; break;
        case Stage::Sustain: env.value = env.sustain; break;
        case Stage::Release: env.coefficient = release; break;
        default: break;
    }
    env.tick(decay);
    cvOutput_.filterEnvelope = env.value;
}

Engine::VoiceModulators Engine::voiceModulators(const Parameters& p) {
    VoiceModulators result;
    for (std::size_t side = 0; side < result.size(); ++side) {
        const auto& ids = referenceLfoIds[side];
        result[side] = {choice(p,ids[0]),p[ids[2]] >= .5f,p[ids[3]] >= .5f,p[ids[4]] >= .5f};
    }
    return result;
}

std::array<float,2> Engine::beginReferenceBlock(Voice& v, const Parameters& p, float bpm, bool rackClocked) {
    using namespace modulation_reference;
    // The current slice uses the state before the portamento tick.
    v.currentNote = v.referencePitch;
    v.currentVelocity = v.referenceVelocity * (1.f / 127.f);
    if (v.held || p[refLegato] < .5f) {
        const int glideIndex = envelopeIndex(p[glide]);
        const float coefficient = referenceGlideTable_[glideIndex];
        const auto advance = [glideIndex,coefficient](float current, float target) {
            const float delta = target - current;
            if (glideIndex == 0 || std::abs(delta) < 1.e-5f) return target;
            return current + delta * coefficient;
        };
        v.referencePitch = advance(v.referencePitch,static_cast<float>(v.note));
        v.referenceVelocity = advance(v.referenceVelocity,std::round(v.velocity * 127.f));
    }
    const auto modulators = rackClocked ? referenceVoiceModulation_.modulators : voiceModulators(p);
    const auto targets = rackClocked ? referenceVoiceModulation_.targets : voiceTargets(p);
    bool modBUnipolar = false;
    const auto absoluteTick = referenceRackTempo_ ? referenceRackTempo_->absoluteTick : std::nullopt;
    for (std::size_t i = 0; i < modulators.size(); ++i) {
        const auto& modulator = modulators[i];
        const int rate = targets.modRates[i];
        const int curveIndex = rackClocked && i == 0 ? referenceVoiceModulation_.voiceShapeA : modulator.shape;
        const auto* targetShape = refBank_->shape(curveIndex);
        auto*& shape = v.referenceShapes[i];
        auto& state = v.referenceLfo[i];
        if (!shape || !rackClocked) shape = targetShape;
        Curve curve {shape->knots.data(),shape->knots.size(),shape->linear};
        if (!rackClocked) state.seek(curve,state.phase,modulator.oneShot);
        // A slice derives its modulation from the state left by the previous slice.
        v.referenceLfoOutput[i] = modulator.enabled ? state.value(curve) : 0.f;
        if (i == 1) modBUnipolar = !shape->bipolar;
        if (rackClocked && v.refreshReferenceParameters && shape != targetShape) {
            shape = targetShape;
            curve = {shape->knots.data(),shape->knots.size(),shape->linear};
            state.changeCurve(curve,modulator.oneShot);
        }
        if (modulator.sync) {
            auto tick = absoluteTick.value_or(0);
            if (tick > std::numeric_limits<int>::max()) {
                const double loop = beatPeriods[(15 * rate) / 127] * shape->knots.back().phase * 15360.;
                tick = static_cast<std::int64_t>(std::fmod(static_cast<double>(tick),loop));
            }
            // With no mapped tick, including before preroll reaches zero, phase runs from the note.
            advanceSynced(state,curve,rate,bpm,sampleRate_,absoluteTick.has_value(),
                static_cast<int>(tick),modulator.oneShot);
        } else {
            advanceFree(state,curve,rate,referenceLfoSteps_[rate],modulator.oneShot);
        }
    }

    const float vel = v.currentVelocity;
    const float wheel = p[modWheel];
    const auto advanceEnvelope = [&](std::size_t side, float attack, float decay, float sustain, float release,
                                     bool refreshDecay) {
        auto& envelope = v.referenceEnv[side];
        const auto& a = envelopeTable_[envelopeIndex(attack)];
        const float attackStep = std::min(1.f,a.attack * 64.f);
        const float decayStep = envelopeTable_[envelopeIndex(decay)].decayRelease;
        const float sustainLevel = envelopeTable_[envelopeIndex(sustain)].sustain;
        const float releaseStep = envelopeTable_[envelopeIndex(release)].decayRelease;
        if (envelope.stage == Stage::Off) {
            envelope.value = a.initial;
            envelope.trigger(attack,attackStep,decayStep,sustainLevel);
        }
        envelope.sustain = sustainLevel;
        if (!v.held && !v.sustained && envelope.stage != Stage::Finished)
            envelope.release(releaseStep);
        switch (envelope.stage) {
            case Stage::Attack: envelope.coefficient = attackStep; break;
            case Stage::Decay:
                if (refreshDecay) envelope.coefficient = decayStep;
                break;
            case Stage::Sustain: envelope.value = sustainLevel; break;
            default: break;
        }
        const float previous = envelope.value;
        envelope.tick(decayStep);
        return previous;
    };
    const float cutoffEnvelope = advanceEnvelope(2,p[attackF],p[decayF],p[sustainF],p[releaseF],true);
    const float envAmount = std::clamp(referenceControls_.filterEnvelope.current +
        8.f*vel*unitBipolarDetent(p[velocityEnv]),0.f,8.f);
    const float envFilter = (p[envInvert] >= .5f ? -1.f : 1.f) * cutoffEnvelope * envAmount;
    const float bend = signedAmount(p[pitchWheel]) * choice(p,refBendRange)/12.f;
    constexpr float semitone = 1.f / 12.f;
    constexpr float cent = 1.f / 1200.f;
    const float baseNote = (v.currentNote - 60.f) * semitone + bend;
    const float pitchAmount = unitBipolarDetent(targets.pitch);
    const float pitchDepth = (pitchAmount * pitchAmount) * (3.f * pitchAmount);
    const float indexDepth = signedSquare(unitBipolarDetent(targets.modIndex));
    const float crossDepth = unitBipolarDetent(targets.modCross);
    const float levelDepth = 60.f * signedSquare(signedAmount(targets.modLevel));
    const float cutoffDepth = cube(unitBipolarDetent(targets.modCutoff));
    const int wheelTarget = choice(p,wheelScope);
    const int velocityTarget = choice(p,velocityScope);
    const float velocityModScale = signedPull(vel,unitBipolarDetent(p[velocityMod]));
    const float wheelModScale = signedPull(wheel,unitBipolarDetent(p[wheelMod]));
    // The Modulator amounts target Mod A or B before the oscillator routing switches.
    const auto modulatorScale = [&](int modulator) {
        const float velocityScale = routesToOscillator(velocityTarget,modulator) ? 1.f + velocityModScale : 1.f;
        const float wheelScale = routesToOscillator(wheelTarget,modulator) ? 1.f + wheelModScale : 1.f;
        return std::clamp(velocityScale * wheelScale,-1.f,1.f);
    };
    const float scaleA = modulatorScale(0);
    const float scaleB = modulatorScale(1);
    std::array<float,2> filterCutoffs;
    for (int side = 0; side < 2; ++side) {
        const auto& id = referenceOscillatorIds[side];
        const auto& control = referenceControls_.voice[side];
        const float w = routesToOscillator(wheelTarget,side) ? wheel : 0.f;
        const float sideVel = routesToOscillator(velocityTarget,side) ? vel : 0.f;
        const float b = v.referenceLfoOutput[1];
        const auto bDepth = [&](float d) {
            const float shifted = b + (d > 0.f ? -1.f : modBUnipolar ? 0.f : 1.f);
            return scaleB * d * shifted;
        };
        const auto cross = modulators[1].enabled ? bDepth(crossDepth) : 0.f;
        const float a = v.referenceLfoOutput[0] * std::clamp(scaleA*(1.f+cross),-1.f,1.f) *
            float(routesToOscillator(choice(p,scopeA),side));
        const bool useB = modulators[1].enabled && routesToOscillator(choice(p,scopeB),side);
        const float bMod = useB ? b * scaleB : 0.f;
        const float levelDb = useB ? bDepth(levelDepth) *
            (modBUnipolar ? 1.f : .5f) : 0.f;
        const float baseDb = control.levelDb.current;
        const float attack = std::clamp(p[id[9]] + vel*signedAmount(p[velocityAttack]),0.f,1.f);
        // Active voices refresh their decay coefficient on their own control slot.
        const float previous = advanceEnvelope(side,attack,targets.decay[side],p[id[11]],p[id[12]],
                                               !rackClocked || v.refreshReferenceParameters);
        const float envelope = v.referenceEnv[side].value;
        if (side == 0) {
            v.referenceSubLevel = v.referenceOsc[0].table ? v.referenceSubTarget : previous;
            v.referenceSubTarget = envelope;
            v.referenceSubStep = (envelope - v.referenceSubLevel) / 32.f;
        }
        const auto* table = refBank_->table(choice(p,id[0]));
        // The native pitch lookup rounds to a cent after these binary32 additions.
        const float note = ((baseNote + a * pitchDepth) + float(choice(p,id[4])-50) * cent) +
            float(choice(p,id[3])-12) * semitone;
        const int octave = choice(p,id[2])-4;
        const float index = control.index.current + a*indexDepth + w*signedAmount(p[wheelIndex]);
        const float baseMotion = 6.f*signedAmount(targets.motion[side]);
        const float motion = baseMotion + 12.f*bMod*signedAmount(targets.modMotion);
        const float shift = control.shift.current + 3.f*(a*signedAmount(targets.modShift) +
            w*signedAmount(p[wheelShift]) + sideVel*signedAmount(p[velocityShift]));
        const float velocityDb = 48.f*signedPull(vel,signedAmount(p[id[13]]));
        const float amplitude = p[id[1]] >= .5f && baseDb >= -59.99f ?
            referenceGain((baseDb + velocityDb) + levelDb) : 0.f;
        v.referenceOsc[side].begin(*table,referenceTables_,note,octave,index,motion,shift,
            (amplitude * previous) * table->gain,(amplitude * envelope) * table->gain,baseMotion);
        const bool first = side == 0;
        const float cutoffOffset = (v.currentNote - 60.f) * p[first ? trackA : trackB] * semitone +
            (p[first ? envA : envB] >= .5f ? envFilter : 0.f) +
            8.f*(bMod*cutoffDepth + w*signedAmount(p[wheelFilter]));
        // The filter adds the voice's completed modulation offset to its smoothed cutoff.
        const float cutoff = control.cutoff.current + cutoffOffset;
        filterCutoffs[side] = cutoff;
    }
    v.referenceShaper.set(static_cast<ShapeMode>(choice(p,shaper)),referenceControls_.drive.current);
    return filterCutoffs;
}

void Engine::mixReferenceVoice(Voice& v, const Parameters& p, float bpm, Stereo& out,
                               bool& busActive, bool rackClocked) {
    const bool intoFilterB = p[routeBFilter] >= .5f;
    const bool aToFilterB = p[routeAFilter] >= .5f;
    const bool aToShaper = p[routeAShaper] >= .5f;
    const bool bToShaper = p[routeIntoShaper] >= .5f;
    const auto sampleIndex = v.referenceSample;
    const auto filterCutoffs = sampleIndex == 0 ? beginReferenceBlock(v,p,bpm,rackClocked) :
        std::array<float,2>{};
    auto& shaper = v.referenceShaper;
    const bool shaperBypassed = shaper.isBypassed();
    const bool activeA = v.referenceOsc[0].hasSignal;
    const bool activeB = v.referenceOsc[1].hasSignal;
    const bool aFeedsFilterB = aToFilterB && activeA;
    const bool bFeedsFilterB = intoFilterB && activeB;
    const int singleFilterBSource = aFeedsFilterB == bFeedsFilterB ? -1 : (aFeedsFilterB ? 0 : 1);
    const bool fading = v.referenceFadeTarget < 1.f;
    if (sampleIndex == 0) {
        if (fading) {
            // A direct route ramps between the products of oscillator gain and voice fade.
            for (std::size_t side = 0; side < v.referenceOsc.size(); ++side)
                v.referenceDirectGain[side] = v.referenceOsc[side].scaledGain(v.referenceFade,v.referenceFadeTarget);
        }
        v.referenceFilterRuns[1] = v.filter[1].beginNativeSlice(
            static_cast<FilterMode>(choice(p,fModeB)),filterCutoffs[1],
            referenceControls_.voice[1].resonance.current,aFeedsFilterB || bFeedsFilterB);
        const bool filterBConsumesGainRamp = v.filter[1].isComb() || v.filter[1].isTwoPole();
        v.filterBScaledSource = filterBConsumesGainRamp ? singleFilterBSource : -1;
        // A single source carries its gain ramp into the next device. A sum of
        // two active sources has already applied their ramps to the samples.
        if (v.filterBScaledSource >= 0)
            v.filterBInputGain = v.referenceOsc[v.filterBScaledSource].scaledGain(v.filter[1].inputTrim());
        const bool shaperInputFromB = bToShaper && v.referenceFilterRuns[1];
        v.referenceShaperHasInput = (aToShaper && activeA) || shaperInputFromB;
        v.referenceFilterRuns[0] = v.filter[0].beginNativeSlice(
            static_cast<FilterMode>(choice(p,fModeA)),filterCutoffs[0],
            referenceControls_.voice[0].resonance.current,v.referenceShaperHasInput);
        const bool filterACanCombineGain = v.filter[0].isComb()
            ? shaperBypassed || shaper.isClipOrSaturate()
            : v.filter[0].isTwoPole() && shaper.isClipOrSaturate();
        v.combineShaperAndFilterGain = aToShaper && activeA && !shaperInputFromB && filterACanCombineGain;
        if (v.combineShaperAndFilterGain) {
            const float filterTrim = v.filter[0].inputTrim();
            // Apply the shaper drive to the oscillator ramp, then merge its output trim with the filter trim.
            v.shaperInputGain = v.referenceOsc[0].scaledGain(shaperBypassed ? filterTrim : shaper.driveGain());
            v.shaperAndFilterGain = shaperBypassed ? 1.f : shaper.outputGain() * filterTrim;
        }
    }
    const bool directAActive = !aToFilterB && !aToShaper && activeA;
    const bool directBActive = !intoFilterB && activeB;
    const bool filterBActive = !bToShaper && v.referenceFilterRuns[1];
    const bool filterReturnsStartBus = !busActive && !directAActive && !directBActive &&
        filterBActive && v.referenceFilterRuns[0];
    // The source descriptor stays active for a routed filter tail, even when its samples are tiny.
    busActive |= directAActive || directBActive || v.referenceFilterRuns[0] || filterBActive;
    const std::array signal {v.referenceOsc[0].sample(sampleIndex), v.referenceOsc[1].sample(sampleIndex)};
    // Routing edits can arrive between the ends of a slice. Fall back to the
    // mixed samples whenever the current route differs from its ramp's route.
    const bool filterBInputScaled = singleFilterBSource >= 0 && singleFilterBSource == v.filterBScaledSource;
    const float filterBInput = filterBInputScaled ?
        v.referenceOsc[singleFilterBSource].output[sampleIndex] * v.filterBInputGain.value :
        (intoFilterB ? signal[1] : 0.f) + (aToFilterB ? signal[0] : 0.f);
    const float processedB = v.referenceFilterRuns[1] ?
        v.filter[1].process(filterBInput, /*detectCombInput=*/false, filterBInputScaled) : 0.f;
    float processedA = 0.f;
    if (v.referenceFilterRuns[0]) {
        const bool shaperUsesOscillatorRamp = v.combineShaperAndFilterGain && aToShaper &&
                                             !(bToShaper && v.referenceFilterRuns[1]);
        // Clip and Saturate pass their output gain separately to the filter.
        const bool mergeFilterTrim = (v.filter[0].isTwoPole() || v.filter[0].isComb()) && shaper.isClipOrSaturate();
        const float shaperInput = shaperUsesOscillatorRamp ? v.referenceOsc[0].output[sampleIndex] * v.shaperInputGain.value :
            (aToShaper ? signal[0] : 0.f) + (bToShaper ? processedB : 0.f);
        // Empty input slices bypass waveshaping while the filter can still have a tail.
        const float shaped = !v.referenceShaperHasInput ? 0.f :
            shaperUsesOscillatorRamp && !shaperBypassed ? shaper.shapeDriven(shaperInput) * v.shaperAndFilterGain :
            mergeFilterTrim ? shaper.shapeDriven(shaper.driveGain() * shaperInput) *
                (shaper.outputGain() * v.filter[0].inputTrim()) :
            shaper.process(shaperInput);
        processedA = v.filter[0].process(shaped, /*detectCombInput=*/false, shaperUsesOscillatorRamp || mergeFilterTrim);
    }
    if (sampleIndex % 2 != 0) {
        if (v.filterBScaledSource >= 0) v.filterBInputGain.value += v.filterBInputGain.step;
        if (v.combineShaperAndFilterGain) v.shaperInputGain.value += v.shaperInputGain.step;
    }
    auto direct = signal;
    if (fading) {
        for (std::size_t side = 0; side < direct.size(); ++side) {
            auto& ramp = v.referenceDirectGain[side];
            direct[side] = v.referenceOsc[side].output[sampleIndex] * ramp.value;
            if (sampleIndex % 2 != 0)
                ramp.value += ramp.step;
        }
    }
    const float directA = !aToFilterB && !aToShaper ? direct[0] : 0.f;
    const float directB = !intoFilterB ? direct[1] : 0.f;
    const float filterB = !bToShaper ? processedB : 0.f;
    if (referenceControls_.mono) {
        if (filterReturnsStartBus && v.referenceDeselected) {
            // Equal gain ramps share the initial bus descriptor. The filter
            // samples are added before their common voice fade is applied.
            out.left += (filterB + processedA) * v.referenceFade;
        } else {
            // The mono bus receives the two direct routes first, then the filter returns.
            out.left += directB;
            out.left += directA;
            out.left += filterB * v.referenceFade;
            out.left += processedA * v.referenceFade;
        }
    } else if (fading) {
        out.left += directA + processedA * v.referenceFade;
        out.right += directB + filterB * v.referenceFade;
    } else {
        out.left += (directA + processedA) * v.referenceFade;
        out.right += (directB + filterB) * v.referenceFade;
    }
    v.referenceSample = (v.referenceSample + 1) % 64;
    if (v.referenceSample == 0 && !v.referenceDeselected && !v.held && !v.sustained &&
        v.referenceEnv[0].stage == modulation_reference::Stage::Finished &&
        v.referenceEnv[1].stage == modulation_reference::Stage::Finished &&
        v.filter[0].tailSilent() && v.filter[1].tailSilent()) {
        v.referenceDeselected = true;
        v.age = ++age_;
    }
}
} // namespace relay
