#include "performance.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace rhythm {
namespace {
constexpr float unit(float value) { return std::clamp(value,0.f,1.f); }
float midi(float value) { return std::isfinite(value) ? unit(value) : 0.f; }
int choice(float value,int count) { return static_cast<int>(std::lround(value*count)); }
float randomValue(std::uint32_t& state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<float>(state >> 8) / 16777215.f;
}
float curve(float value,float control) {
    return control == .5f ? value : std::pow(value,std::exp2((.5f-control)*4.f));
}
float bipolar(float value) { return 2.f*value-1.f; }
float basicWave(int shape,double phase) {
    switch (shape) {
        case 1: return static_cast<float>(1. - 2.*std::abs(phase-.5));
        case 2: return static_cast<float>(phase);
        case 3: return static_cast<float>(1.-phase);
        case 4: return phase < .5 ? 1.f : 0.f;
        default: return static_cast<float>(.5 + .5*std::sin(2.*std::numbers::pi * phase));
    }
}
}

void Performance::Oscillator::trigger() {
    if (mode != 0) {
        phase = 0.;
        seconds = 0.;
        interval = -1.;
        x = .1;
        y = .02;
        z = .1;
    }
    triggered = true;
}

void Performance::Oscillator::tick(double beat,bool basePhase,bool gate) {
    active = mode == 0 || triggered || basePhase;
    if (!active) return;
    const bool repeating = loop && gate;
    seconds += samplePeriod;
    const double hostPhase = beat / division;
    double position = mode == 0 && sync ? hostPhase : phase;
    if (basePhase) {
        if (mode == 2 && repeating && baseCycle >= 1.) {
            position = loopStart+std::fmod(baseCycle-1.,1.-loopStart);
        } else if (mode == 2) {
            position = std::min(baseCycle,1.);
        } else {
            position = sync ? hostPhase : baseCycle;
        }
    }
    const double cycle = std::floor(position);
    double positionInCycle = position-cycle;
    if (mode == 2 && !repeating && position >= 1.) positionInCycle = 1.;
    if (direction == 1 || (direction == 2 && std::fmod(std::abs(cycle),2.) >= 1.))
        positionInCycle = 1.-positionInCycle;
    const double shifted = positionInCycle + startPhase;
    positionInCycle = shifted > 1. || (mode != 2 && shifted >= 1.) ? shifted-std::floor(shifted) : shifted;
    float primary{}, secondary{};
    switch (kind) {
        case 1:
            if (interval != cycle) {
                interval = cycle;
                held = randomValue(rng);
            }
            primary = held;
            break;
        case 2: case 3: {
            const auto dt = std::min(.004,increment*2.);
            const double dx = kind == 2 ? 10.*(y-x) : -y-z;
            const double dy = kind == 2 ? x*(28.-z)-y : x+.2*y;
            const double dz = kind == 2 ? x*y-(8./3.)*z : .2+z*(x-5.7);
            x += dt*dx;
            y += dt*dy;
            z += dt*dz;
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
                x = .1;
                y = .02;
                z = .1;
            }
            primary = unit(static_cast<float>(.5+x/(kind == 2 ? 44. : 26.)));
            secondary = unit(static_cast<float>(.5+y/(kind == 2 ? 52. : 26.)));
            break;
        }
        case 4: case 5: {
            const double at = positionInCycle*(lfoPointCount-1);
            const auto i = std::min(static_cast<int>(at),lfoPointCount-2);
            const auto fraction = static_cast<float>(at-i);
            primary = std::lerp(points[0][i],points[0][i+1],fraction);
            secondary = std::lerp(points[1][i],points[1][i+1],fraction);
            break;
        }
        default: primary = basicWave(shape,positionInCycle); break;
    }
    const auto age = basePhase ? baseSeconds + samplePeriod : seconds;
    const auto fade = age <= delay ? 0.f : rise <= 0. ? 1.f : unit(static_cast<float>((age-delay)/rise));
    output += smoothing*(primary*fade-output);
    second += smoothing*(secondary*fade-second);
    if (anchor) {
        baseSeconds += samplePeriod;
        baseCycle += increment;
        if (baseCycle >= 1048576.) baseCycle -= 1048576.;
    }
    if (mode == 2) {
        phase = std::min(phase+increment,1.+increment);
        if (repeating && phase >= 1.) phase = loopStart+std::fmod(phase-1.,1.-loopStart);
        else phase = std::min(phase,1.);
    } else {
        phase += increment;
        if (phase >= 1048576.) phase -= 1048576.;
    }
}

void Performance::Envelope::trigger() {
    start = stage == Stage::idle ? startLevel : level;
    phase = 0.;
    stage = Stage::attack;
}

void Performance::Envelope::release() {
    start = level;
    phase = 0.;
    stage = Stage::release;
}

void Performance::Envelope::tick() {
    const auto advance = [&](double step) {
        phase = std::min(1.,phase+step);
        return static_cast<float>(phase);
    };
    switch (stage) {
        case Stage::attack:
            level = std::lerp(start,1.f,curve(advance(attackStep),attackCurve));
            if (phase == 1.) {
                stage = holdStep >= 1. ? Stage::decay : Stage::hold;
                phase = 0.;
            }
            break;
        case Stage::hold:
            if (advance(holdStep) == 1.f) {
                stage = Stage::decay;
                phase = 0.;
            }
            break;
        case Stage::decay:
            level = std::lerp(1.f,sustain,curve(advance(decayStep),decayCurve));
            if (phase == 1.) stage = Stage::sustain;
            break;
        case Stage::sustain: level = sustain; break;
        case Stage::release:
            level = std::lerp(start,endLevel,curve(advance(releaseStep),releaseCurve));
            if (phase == 1.) stage = Stage::idle;
            break;
        case Stage::idle: level = endLevel; break;
    }
}

void Performance::configure(const State& state,const ModOffsets& previous,double sampleRate,double beatDelta) {
    samplePeriod_ = 1./sampleRate;
    const auto setting = [&](ParamID id) { return unit(state[id]+previous[id]); };
    for (int i=0; i<lfoCount; ++i) {
        auto& lfo = lfos_[i];
        const auto start = lfoStarts[i];
        const auto option = [&](LfoOption key) { return state[lfoOption(i,key)]; };
        const auto seconds = [&](LfoOption key) { return .001*(std::exp2(12.*option(key))-1.); };
        lfo.mode = choice(state[start],2);
        lfo.shape = choice(state[start+1],4);
        lfo.sync = state[start+2] >= .5f;
        lfo.division = lfoDivisions[choice(state[start+4],static_cast<int>(lfoDivisions.size()-1))];
        lfo.startPhase = setting(start+5);
        lfo.samplePeriod = samplePeriod_;
        lfo.kind = choice(option(LfoOption::kind),5);
        lfo.direction = choice(option(LfoOption::direction),2);
        lfo.delay = seconds(LfoOption::delay);
        lfo.rise = seconds(LfoOption::rise);
        const auto smooth = seconds(LfoOption::smooth);
        lfo.smoothing = smooth > 0. ? static_cast<float>(-std::expm1(-1./(smooth*sampleRate))) : 1.f;
        lfo.loop = option(LfoOption::loop) >= .5f;
        lfo.anchor = option(LfoOption::anchor) >= .5f;
        lfo.loopStart = std::min(.9375f,option(LfoOption::loopStart));
        const auto hz = option(LfoOption::rateRange) >= .5f ?
            .25*std::exp2(12.*setting(start+3)) : .05*std::exp2(9.*setting(start+3));
        lfo.increment = lfo.sync ? beatDelta/lfo.division : hz/sampleRate;
        if (lfo.kind >= 4)
            for (int axis=0; axis<2; ++axis)
                for (int point=0; point<lfoPointCount; ++point)
                    lfo.points[axis][point] = state[lfoPoint(i,point,axis)];
    }
    for (int i=0; i<envelopeCount; ++i) {
        auto& envelope = envelopes_[i];
        const auto id = envelopeStarts[i];
        const auto option = [&](EnvOption key) { return state[envOption(i,key)]; };
        const double speed = option(EnvOption::sync) >= .5f ? beatDelta*500. : 1000./sampleRate;
        envelope.attackStep = speed/std::exp2(13.*setting(id));
        envelope.decayStep = speed/std::exp2(13.*setting(id+1));
        envelope.sustain = setting(id+2);
        envelope.releaseStep = speed/std::exp2(13.*setting(id+3));
        if (i > 0) {
            envelope.startLevel = state[envelopeLevel(i,false)];
            envelope.endLevel = state[envelopeLevel(i,true)];
        }
        const auto hold = std::exp2(13.*option(EnvOption::hold))-1.;
        envelope.holdStep = hold > 0. ? speed/hold : 1.;
        envelope.attackCurve = option(EnvOption::attackCurve);
        envelope.decayCurve = option(EnvOption::decayCurve);
        envelope.releaseCurve = option(EnvOption::releaseCurve);
        envelope.legato = option(EnvOption::legato) >= .5f;
    }
    for (int i=0; i<macroCount; ++i)
        signals_[firstMacro+i] = {setting(macroParam(i)),true};
}

void Performance::trigger(bool wasHeld) {
    for (auto& lfo : lfos_) lfo.trigger();
    for (auto& envelope : envelopes_)
        if (!wasHeld || !envelope.legato) envelope.trigger();
    alternate_ = !alternate_;
    signals_[noteRandom1] = {randomValue(rng_),true};
    signals_[noteRandom2] = {randomValue(rng_),true};
    signals_[noteAlt1] = {alternate_ ? 1.f : 0.f,true};
    signals_[noteAlt2] = {alternate_ ? 0.f : 1.f,true};
}

void Performance::note(const Event& event) {
    if (event.type == Event::kPolyPressureEvent) {
        const auto& pressure = event.polyPressure;
        for (std::size_t i=0; i<held_; ++i) {
            auto& note = notes_[i];
            if (note.channel != pressure.channel || note.pitch != pressure.pitch ||
                (pressure.noteId >= 0 && note.id >= 0 && note.id != pressure.noteId)) continue;
            note.pressure = midi(pressure.pressure);
            if (note.order == currentNote_) polyPressure_ = note.pressure;
        }
        return;
    }
    if (event.type != Event::kNoteOnEvent && event.type != Event::kNoteOffEvent) return;
    const bool isNoteOn = event.type == Event::kNoteOnEvent;
    const auto channel = isNoteOn ? event.noteOn.channel : event.noteOff.channel;
    const auto pitch = isNoteOn ? event.noteOn.pitch : event.noteOff.pitch;
    const auto id = isNoteOn ? event.noteOn.noteId : event.noteOff.noteId;
    if (channel < 0 || channel >= 16 || pitch < 0 || pitch >= 128) return;
    if (isNoteOn && event.noteOn.velocity > 0.f) {
        if (held_ == notes_.size()) return;
        physicalNoteSeen_ = true;
        const bool wasHeld = held_ != 0 || latched_;
        auto& note = notes_[held_++];
        note.channel = channel;
        note.pitch = pitch;
        note.id = id;
        note.velocity = midi(event.noteOn.velocity);
        note.pressure = 0.f;
        note.order = currentNote_ = ++noteOrder_;
        note.startedAt = midiClockSeconds_;
        for (int i=0; i<lfoCount; ++i) note.startedCycles[i] = lfos_[i].clockCycles;
        lastChannel_ = channel;
        lastPitch_ = pitch;
        velocity_ = note.velocity;
        polyPressure_ = 0.f;
        hasNote_ = true;
        trigger(wasHeld);
    } else {
        const auto end = notes_.begin()+held_;
        auto matching = end;
        auto unidentified = end;
        for (auto it=notes_.begin(); it!=end; ++it) {
            if (it->channel != channel || it->pitch != pitch) continue;
            if (id < 0 || it->id == id) {
                if (matching == end || it->order > matching->order) matching = it;
            } else if (it->id < 0 && (unidentified == end || it->order > unidentified->order)) {
                unidentified = it;
            }
        }
        if (matching == end) matching = unidentified;
        if (matching == end) return;
        const bool wasCurrent = matching->order == currentNote_;
        *matching = notes_[--held_];
        releaseVelocity_ = isNoteOn ? 0.f : midi(event.noteOff.velocity);
        signals_[releaseVelocity] = {releaseVelocity_,true};
        if (wasCurrent) {
            if (held_ != 0) selectLastNote();
            else polyPressure_ = 0.f;
        }
    }
}

void Performance::selectLastNote() {
    const auto& note = *std::max_element(notes_.begin(),notes_.begin()+held_,
        [](const HeldNote& a,const HeldNote& b) { return a.order < b.order; });
    currentNote_ = note.order;
    lastChannel_ = note.channel;
    lastPitch_ = note.pitch;
    velocity_ = note.velocity;
    polyPressure_ = note.pressure;
    for (int i=0; i<lfoCount; ++i) {
        auto& lfo = lfos_[i];
        // Deterministic waves can resume the previous note's elapsed phase.
        if (lfo.mode != 1 || (lfo.kind != 0 && lfo.kind < 4)) continue;
        lfo.phase = std::fmod(lfo.clockCycles-note.startedCycles[i],1048576.);
        lfo.seconds = midiClockSeconds_-note.startedAt;
    }
}

void Performance::stopMidi() {
    held_ = 0;
    currentNote_ = 0;
    polyPressure_ = 0.f;
    physicalNoteSeen_ = false;
}

void Performance::reset() {
    stopMidi();
    lfos_ = {};
    envelopes_ = {};
    signals_ = {};
    midiClockSeconds_ = 0.;
    samplePeriod_ = 0.;
    noteOrder_ = 0;
    rng_ = 0xdabc5287u;
    lastPitch_ = 60;
    lastChannel_ = 0;
    velocity_ = releaseVelocity_ = 0.f;
    latched_ = previousGate_ = hasNote_ = alternate_ = false;
}

void Performance::tick(const State& state,double beat,double peak,double externalPeak) {
    const bool latch = state[noteLatch] >= .5f;
    if (latch && !latched_) {
        if (held_ == 0) {
            lastPitch_ = 60;
            velocity_ = 1.f;
            hasNote_ = true;
        }
        trigger(held_ > 0);
    }
    latched_ = latch;
    const bool gate = held_ > 0 || latched_ || (previousGate_ && state[midiSustain] >= .5f);
    if (!gate && previousGate_)
        for (auto& envelope : envelopes_) envelope.release();
    previousGate_ = gate;
    for (int i=0; i<lfoCount; ++i) {
        auto& lfo = lfos_[i];
        const bool basePhase = lfo.anchor && lfo.mode != 0 && held_ == 0 && (latched_ || !physicalNoteSeen_);
        if (lfo.anchor || lfo.mode != 1 || gate || !lfo.active) lfo.tick(beat,basePhase,gate);
        lfo.clockCycles += lfo.increment;
        signals_[firstLfo+i] = {lfo.output,lfo.active};
        signals_[firstLfoY+i] = {lfo.second,lfo.active && (lfo.kind == 2 || lfo.kind == 3 || lfo.kind == 5)};
    }
    for (int i=0; i<envelopeCount; ++i) {
        envelopes_[i].tick();
        signals_[firstEnvelope+i] = {envelopes_[i].level,true};
    }
    signals_[noteNumber] = {static_cast<float>(lastPitch_)/127.f,hasNote_};
    signals_[noteVelocity] = {velocity_,hasNote_};
    signals_[noteGate] = {gate ? 1.f : 0.f,true};
    signals_[modWheelSource] = {state[midiWheel],true};
    signals_[pitchBendSource] = {state[midiBend],true};
    signals_[pressureSource] = {std::max(polyPressure_,state[midiPressure]),true};
    signals_[breathSource] = {state[midiBreath],true};
    signals_[expressionSource] = {state[midiExpression],true};
    const auto follow = [&](ModSource source,double incoming) {
        const float target = static_cast<float>(std::clamp(incoming,0.,1.));
        const float previous = signals_[source].value;
        signals_[source] = {std::lerp(previous,target,target > previous ? .025f : .002f),true};
    };
    follow(inputLevel,peak);
    follow(sidechainLevel,externalPeak);
    midiClockSeconds_ += samplePeriod_;
}

Engine::ModulationCv Performance::cv(const State& state) const {
    const auto lfo = [&](int i) {
        const auto& signal = signals_[firstLfo+i];
        return signal.active ? bipolar(signal.value)*bipolar(state[lfoStarts[i]+6]) : 0.f;
    };
    return {lfo(0),lfo(1),signals_[firstEnvelope].value*bipolar(state[envAmount])};
}

void Performance::route(const State& state,ModOffsets& offsets) const {
    offsets.fill(0.f);
    const auto add = [&](float target,float amount) {
        if (target <= 0.f || amount == 0.f) return;
        const auto id = modulationDestination(target);
        if (id < offsets.size()) offsets[id] += amount;
    };
    for (int i=0; i<lfoCount; ++i) {
        const auto base = lfoStarts[i];
        const auto signal = signals_[firstLfo+i];
        if (signal.active) add(state[base+7],bipolar(signal.value)*bipolar(state[base+6]));
    }
    for (int i=0; i<envelopeCount; ++i) {
        const auto base = envelopeStarts[i];
        add(state[base+5],signals_[firstEnvelope+i].value*bipolar(state[base+4]));
    }
    for (int row=0; row<matrixRows; ++row) {
        const auto value = [&](MatrixField field) { return state[matrixParam(row,field)]; };
        if (value(MatrixField::bypass) >= .5f) continue;
        const auto source = choice(value(MatrixField::source),modSourceCount-1);
        const auto& signal = signals_[source];
        if (!signal.active) continue;
        const auto aux = choice(value(MatrixField::aux),modSourceCount-1);
        if (aux != noSource && !signals_[aux].active) continue;
        const auto input = curve(signal.value,value(MatrixField::curve));
        const auto factor = value(MatrixField::bipolar) >= .5f ? bipolar(input) : input;
        const auto aug = aux == noSource ? 1.f : curve(value(MatrixField::invert) >= .5f ?
            1.f-signals_[aux].value : signals_[aux].value,value(MatrixField::auxCurve));
        add(value(MatrixField::destination),factor*aug*bipolar(value(MatrixField::amount))*value(MatrixField::output));
    }
}
}
