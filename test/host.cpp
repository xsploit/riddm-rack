#include "rhythm_rack.h"

#include "base/source/fstreamer.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace {
using namespace rhythm;
using ModulePtr = VST3::Hosting::Module::Ptr;
using Frame = std::array<double, 2>;
using Audio = std::vector<Frame>;
constexpr double rate = 48000.;
constexpr int callback = 97;

void require(bool ok, const char* operation) {
    if (!ok) throw std::runtime_error(operation);
}

void rewind(MemoryStream& stream) {
    require(stream.seek(0, IBStream::kIBSeekSet, nullptr) == kResultOk, "rewind project state");
}

struct Control {
    ParamID id;
    double value;
};

void addPoint(ParameterChanges& changes, Control control, int32 offset = 0) {
    int32 index{};
    auto* queue = changes.addParameterData(control.id, index);
    require(queue && queue->addPoint(offset, control.value, index) == kResultOk, "queue automation point");
}

struct Note {
    int frame;
    int16 pitch;
    bool down;
    int32 id = -1;
    float velocity = down ? 1.f : 0.f;
    bool polyPressure = false;
};

class Host {
public:
    explicit Host(const ModulePtr& module) {
        const auto& factory = module->getFactory();
        factory.setHostContext(application_);
        for (const auto& info : factory.classInfos()) {
            if (info.category() == kVstAudioEffectClass && (info.name() == "Rhythm Rack" || info.name() == "Riddm Rack")) {
                require(info.ID() == VST3::UID::fromTUID(processorUid.toTUID()), "preserve original processor class ID");
                component = factory.createInstance<IComponent>(info.ID());
            }
        }
        require(component && component->initialize(application_) == kResultOk, "initialize Rhythm Rack factory effect");
        TUID controllerId{};
        require(component->getControllerClassId(controllerId) == kResultOk, "get editor controller class ID");
        require(VST3::UID::fromTUID(controllerId) == VST3::UID::fromTUID(controllerUid.toTUID()),
                "preserve original controller class ID");
        controller = factory.createInstance<IEditController>(VST3::UID::fromTUID(controllerId));
        require(controller && controller->initialize(application_) == kResultOk, "initialize controller");
        processor = FUnknownPtr<IAudioProcessor>(component);
        processorLink_ = FUnknownPtr<IConnectionPoint>(component);
        controllerLink_ = FUnknownPtr<IConnectionPoint>(controller);
        require(processor && processorLink_ && controllerLink_ &&
                processorLink_->connect(controllerLink_) == kResultOk &&
                controllerLink_->connect(processorLink_) == kResultOk, "connect controller and audio processor");
        require(component->getBusCount(kAudio, kInput) == 2 && component->getBusCount(kAudio, kOutput) == 1,
                "declare stereo input, auxiliary input, and stereo output");
        BusInfo aux{};
        require(component->getBusInfo(kAudio, kInput, 1, aux) == kResultOk && aux.busType == kAux,
                "declare vocoder input as an auxiliary bus");
    }

    ~Host() {
        if (started_) {
            processor->setProcessing(false);
            component->setActive(false);
        }
        controllerLink_->disconnect(processorLink_);
        processorLink_->disconnect(controllerLink_);
        controller->terminate();
        component->terminate();
    }

    void start(int32 format = kSample32, int sidechainChannels = 0, double sampleRate = rate, int blockSize = callback) {
        require(blockSize > 0 && blockSize <= 512, "valid test callback size");
        SpeakerArrangement inputs[]{SpeakerArr::kStereo, sidechainChannels == 1 ? SpeakerArr::kMono : SpeakerArr::kStereo};
        auto output = SpeakerArr::kStereo;
        require(processor->setBusArrangements(inputs, 2, &output, 1) == kResultOk, "negotiate audio arrangements");
        require(component->activateBus(kAudio, kInput, 0, true) == kResultOk &&
                component->activateBus(kAudio, kInput, 1, sidechainChannels != 0) == kResultOk &&
                component->activateBus(kAudio, kOutput, 0, true) == kResultOk, "activate audio buses");
        if (component->getBusCount(kEvent, kInput) > 0)
            require(component->activateBus(kEvent, kInput, 0, true) == kResultOk, "activate note input");
        ProcessSetup setup {kOffline, format, blockSize, sampleRate};
        require(processor->canProcessSampleSize(format) == kResultTrue, "support requested sample size");
        require(processor->setupProcessing(setup) == kResultOk, "set up offline audio processing");
        require(component->setActive(true) == kResultOk, "activate audio component");
        const auto processing = processor->setProcessing(true);
        require(processing == kResultOk || processing == kNotImplemented, "start audio processing");
        started_ = true;
        auxChannels_ = sidechainChannels;
        sampleRate_ = sampleRate;
        blockSize_ = blockSize;
    }

    void automate(std::span<const Control> controls) {
        ParameterChanges changes;
        for (const auto control : controls) addPoint(changes, control);
        ProcessData data;
        data.inputParameterChanges = &changes;
        require(processor->process(data) == kResultOk, "flush parameter automation");
    }

    void save(MemoryStream& state) {
        require(component->getState(&state) == kResultOk, "save project state");
    }

    void load(MemoryStream& state) {
        rewind(state);
        require(component->setState(&state) == kResultOk, "load project processor state");
        rewind(state);
        require(controller->setComponentState(&state) == kResultOk, "load project controller state");
    }

    template<class Sample = float>
    Audio render(const Audio& input, const Audio& modulator = {}, std::span<const Note> notes = {}, bool inPlace = false) {
        require(modulator.empty() || modulator.size() == input.size(), "match sidechain and carrier frame counts");
        using Lane = std::array<Sample, 512>;
        std::array<Lane, 2> main{}, aux{}, output{};
        Sample* mainChannels[]{main[0].data(), main[1].data()};
        Sample* auxChannels[]{aux[0].data(), aux[1].data()};
        Sample* outputChannels[]{output[0].data(), output[1].data()};
        AudioBusBuffers inputs[2], out;
        inputs[0].numChannels = out.numChannels = 2;
        inputs[1].numChannels = auxChannels_;
        if constexpr (std::is_same_v<Sample, double>) {
            inputs[0].channelBuffers64 = mainChannels;
            inputs[1].channelBuffers64 = auxChannels;
            out.channelBuffers64 = inPlace ? mainChannels : outputChannels;
        } else {
            inputs[0].channelBuffers32 = mainChannels;
            inputs[1].channelBuffers32 = auxChannels;
            out.channelBuffers32 = inPlace ? mainChannels : outputChannels;
        }

        Audio result(input.size());
        for (int start = 0; start < static_cast<int>(input.size()); start += blockSize_) {
            const int count = std::min(blockSize_, static_cast<int>(input.size()) - start);
            inputs[0].silenceFlags = inputs[1].silenceFlags = 3;
            for (int i = 0; i < count; ++i) {
                for (int lane = 0; lane < 2; ++lane) {
                    main[lane][i] = static_cast<Sample>(input[start + i][lane]);
                    aux[lane][i] = modulator.empty() ? Sample{} : static_cast<Sample>(modulator[start + i][lane]);
                    if (main[lane][i] != 0.) inputs[0].silenceFlags &= ~(uint64{1} << lane);
                    if (aux[lane][i] != 0.) inputs[1].silenceFlags &= ~(uint64{1} << lane);
                    output[lane][i] = std::numeric_limits<Sample>::quiet_NaN();
                }
            }

            EventList events;
            while (!notes.empty() && notes.front().frame < start + count) {
                const auto note = notes.front();
                const bool isDown = note.down;
                Event event{};
                event.sampleOffset = note.frame - start;
                require(event.sampleOffset >= 0, "note timeline is ordered");
                if (note.polyPressure) {
                    event.type = Event::kPolyPressureEvent;
                    event.polyPressure = {0, note.pitch, note.velocity, note.id};
                } else if (isDown) {
                    event.type = Event::kNoteOnEvent;
                    event.noteOn = {0, note.pitch, 0.f, note.velocity, 0, note.id};
                } else {
                    event.type = Event::kNoteOffEvent;
                    event.noteOff = {0, note.pitch, note.velocity, note.id, 0.f};
                }
                require(events.addEvent(event) == kResultOk, "queue MIDI note");
                notes = notes.subspan(1);
            }

            ProcessContext context{};
            context.state = ProcessContext::kPlaying | ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
            context.sampleRate = sampleRate_;
            context.tempo = 120.;
            context.projectTimeSamples = position_ + start;
            context.projectTimeMusic = (position_ + start) * 2. / sampleRate_;
            ProcessData data;
            data.processMode = kOffline;
            data.symbolicSampleSize = std::is_same_v<Sample, double> ? kSample64 : kSample32;
            data.numSamples = count;
            data.numInputs = auxChannels_ ? 2 : 1;
            data.inputs = inputs;
            data.numOutputs = 1;
            data.outputs = &out;
            data.inputEvents = events.getEventCount() ? &events : nullptr;
            data.processContext = &context;
            require(processor->process(data) == kResultOk, "process stereo callback");

            const auto& rendered = inPlace ? main : output;
            uint64 silent = 3;
            for (int i = 0; i < count; ++i) {
                for (int lane = 0; lane < 2; ++lane) {
                    auto sample = rendered[lane][i];
                    require(std::isfinite(sample), "renderer writes finite stereo output");
                    if (sample != 0.) silent &= ~(uint64{1} << lane);
                    result[start + i][lane] = sample;
                }
            }
            require(out.silenceFlags == silent, "output silence flags describe rendered channels");
        }
        position_ += static_cast<int64>(input.size());
        return result;
    }

    IPtr<IComponent> component;
    FUnknownPtr<IAudioProcessor> processor;
    IPtr<IEditController> controller;

private:
    IPtr<HostApplication> application_{owned(new HostApplication)};
    FUnknownPtr<IConnectionPoint> processorLink_, controllerLink_;
    bool started_ = false;
    double sampleRate_ = rate;
    int blockSize_ = callback;
    int auxChannels_ = 0;
    int64 position_ = 0;
};

constexpr auto delayControls = std::array{Control{delayEnabled, .5}, Control{delaySync, 0.},
    Control{delayTime, 39. / 1999.}, Control{delayFeedback, .5}, Control{delayPan, 0.}, Control{delayMix, 1.}};
constexpr int impulseAt = 327;
constexpr int firstEcho = 1920;

Audio stereoImpulses() {
    Audio input(7500);
    input[impulseAt][0] = .25;
    input[impulseAt + 1024][1] = -.375;
    return input;
}

void requireDelayedDry(const Audio& input, const Audio& output, std::size_t latency, double tolerance) {
    for (std::size_t i = 0; i < input.size(); ++i) {
        const Frame expected = i < latency ? Frame{} : input[i - latency];
        require(std::abs(output[i][0] - expected[0]) <= tolerance &&
                std::abs(output[i][1] - expected[1]) <= tolerance, "stereo dry path respects reported latency and channel order");
    }
}

void checkPassThrough(const ModulePtr& module) {
    const auto input = stereoImpulses();
    Host host(module);
    host.start();
    const auto latency = host.processor->getLatencySamples();
    require(latency == InsertEffects::blockSize, "latency covers one DSP slice");
    requireDelayedDry(input, host.render(input), latency, 0.);

    Host bypass(module);
    bypass.start(kSample64);
    bypass.automate(delayControls);
    bypass.automate(std::array{Control{rackBypass, 1.}});
    requireDelayedDry(input, bypass.render<double>(input, {}, {}, true), latency, 1.e-12);
    std::cout << "PASS stereo dry path, " << latency << " samples of latency, 32-bit separate and 64-bit in-place bypass\n";
}

void requireEcho(const Audio& audio, uint32 latency, int channel) {
    const auto first = impulseAt + latency + firstEcho;
    const auto second = first + firstEcho;
    require(std::abs(audio[impulseAt + latency][channel]) < 1.e-6, "100% wet removes the dry transient");
    if (audio[first][channel] <= .49 || std::abs(audio[first][1 - channel]) >= .001) {
        const auto strongest = std::max_element(audio.begin(), audio.end(), [](const Frame& a, const Frame& b) {
            return std::max(std::abs(a[0]), std::abs(a[1])) < std::max(std::abs(b[0]), std::abs(b[1]));
        });
        std::cerr << "Expected echo on channel " << channel << " at frame " << first << " has "
                  << audio[first][0] << ", " << audio[first][1] << ". Largest frame "
                  << (strongest - audio.begin()) << " has " << (*strongest)[0] << ", " << (*strongest)[1] << '\n';
    }
    require(audio[first][channel] > .49 && std::abs(audio[first][1 - channel]) < .001, "40 ms delay lands on the panned channel");
    require(audio[second][channel] > .23 && audio[second][channel] < .27, "delay feeds back at approximately half gain");
}

void checkScreamModes(const ModulePtr& module) {
    Audio input(8192);
    for (std::size_t i=0; i<input.size(); ++i)
        input[i] = {.24*std::sin(i*.18),.17*std::cos(i*.24)};
    const auto render = [&](double power, double type) {
        Host host(module);
        host.start();
        host.automate(std::array{Control{screamEnabled,power},Control{screamDamageOn,1.},
            Control{screamType,type},Control{screamP1,.67},Control{screamP2,.41}});
        return host.render(input);
    };
    const auto bypass = render(0.,0.);
    const auto off = render(.5,0.);
    requireDelayedDry(input,bypass,InsertEffects::blockSize,1.e-7);
    require(std::ranges::all_of(off,[](const Frame& frame) {
        return std::abs(frame[0]) <= 1.e-7 && std::abs(frame[1]) <= 1.e-7;
    }),"Scream Off mutes to the rack's silence floor");
    auto previous = std::vector{bypass,off};
    for (int mode=0; mode<=specs[screamType].steps; ++mode) {
        auto active = render(1.,static_cast<double>(mode)/specs[screamType].steps);
        require(std::ranges::all_of(active,[](const Frame& frame) {
            return std::isfinite(frame[0]) && std::isfinite(frame[1]);
        }),"Scream Damage mode produces finite audio");
        require(std::ranges::find(previous,active) == previous.end(),"Scream Damage mode has a distinct response");
        previous.push_back(std::move(active));
    }
    std::cout << "PASS Scream Bypass, Off and all ten Damage modes\n";
}

void checkDelayAndRecall(const ModulePtr& module) {
    const auto input = stereoImpulses();
    Host ordered(module);
    ordered.start();
    ordered.automate(delayControls);
    ordered.automate(std::array{Control{stereoSwapOn, 1.}, Control{orderDelay, 0.},
        Control{stereoSwapOrder, 1.}, Control{pumpDepth, .3125}});
    const auto latency = ordered.processor->getLatencySamples();
    const auto before = ordered.render(input);
    requireEcho(before, latency, 1);

    MemoryStream saved;
    ordered.save(saved);
    Host restored(module);
    restored.start();
    restored.load(saved);
    for (const auto control : std::array{Control{delayEnabled, .5}, Control{delayMix, 1.},
         Control{stereoSwapOn, 1.}, Control{orderDelay, 0.}, Control{stereoSwapOrder, 1.}, Control{pumpDepth, .3125}})
        require(std::abs(restored.controller->getParamNormalized(control.id) - control.value) < 1.e-7,
                "restored controller retains insert power, order, and knob values");
    require(restored.render(input) == before, "recalled audio matches the original order and settings");

    Host reversed(module);
    reversed.start();
    reversed.load(saved);
    reversed.automate(std::array{Control{orderDelay, 1.}, Control{stereoSwapOrder, 0.}});
    requireEcho(reversed.render(input), latency, 0);
    std::cout << "PASS 40 ms delay, feedback, audible insert reordering, exact project recall\n";
}

void checkFeedbackCeiling(const ModulePtr& module) {
    Audio input(48000);
    for (std::size_t i = 0; i < 12000; ++i) {
        const auto sample = .65 * std::sin(2. * std::numbers::pi * 200. * static_cast<double>(i) / rate);
        input[i] = {sample, sample};
    }
    Host host(module);
    host.start();
    host.automate(delayControls);
    host.automate(std::array{Control{delayFeedback, 1.}});
    const auto output = host.render(input);
    double wetPeak = 0.;
    for (std::size_t i = 15000; i < output.size(); ++i)
        wetPeak = std::max({wetPeak, std::abs(output[i][0]), std::abs(output[i][1])});
    require(wetPeak > .99 && wetPeak <= 1., "maximum feedback remains bounded while the wet tail reaches the ceiling");
    std::cout << "PASS maximum delay feedback produces a finite tail within the wet output ceiling\n";
}

double rms(const Audio& audio, std::size_t first, std::size_t end) {
    double sum = 0.;
    for (std::size_t n = first; n < end; ++n)
        sum += audio[n][0] * audio[n][0];
    return std::sqrt(sum / static_cast<double>(end - first));
}

void checkVocoder(const ModulePtr& module) {
    Audio carrier(24000), modulator(carrier.size()), other(carrier.size());
    for (std::size_t i = 0; i < carrier.size(); ++i) {
        const double x = 2. * std::numbers::pi * static_cast<double>(i) / rate;
        for (auto& lane : carrier[i])
            for (int harmonic = 1; harmonic <= 30; ++harmonic)
                lane += .08 * std::sin(93 * harmonic * x) / std::sqrt(static_cast<double>(harmonic));
        carrier[i][1] *= -.4;
        modulator[i] = { .4 * std::sin(170 * x), .4 * std::sin(170 * x) };
        other[i] = { .4 * std::sin(1700 * x), .4 * std::sin(1700 * x) };
    }
    const auto run = [&](int channels, const Audio& aux, double mix = 1.) {
        Host host(module);
        host.start(kSample32, channels);
        host.automate(std::array{Control{bvEnabled, .5}, Control{bvVocoder, 1.},
            Control{bvFft, 0.}, Control{bvBands, 1.}, Control{bvCenter, 1.}, Control{bvMix, mix}});
        return host.render(carrier, aux);
    };
    const auto silent = run(2, {});
    const auto mono = run(1, modulator);
    const auto stereo = run(2, modulator);
    const auto high = run(2, other);
    const auto active = rms(stereo, 8192, stereo.size());
    require(active > .001 && active > 100. * rms(silent, 8192, silent.size()),
            "external audio drives the BV512 instead of the carrier opening its own bands");
    require(stereo == mono, "equal stereo sidechain and mono sidechain produce the same output");
    double difference = 0.;
    for (std::size_t i = 8192; i < stereo.size(); ++i) {
        require(stereo[i][0] == stereo[i][1], "centered vocoder returns the same signal on both outputs");
        difference += std::abs(stereo[i][0] - high[i][0]);
    }
    require(difference > 1., "different modulator frequencies change the carrier output");
    requireDelayedDry(carrier, run(2, modulator, 0.), InsertEffects::blockSize, 3.e-8);
    std::cout << "PASS BV512 uses auxiliary mono/stereo input, responds to spectrum, and keeps stereo at 0% mix\n";
}

void checkNoteModulation(const ModulePtr& module) {
    Audio input(32768);
    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto sample = .2 * std::sin(2. * std::numbers::pi * 3800. * static_cast<double>(i) / rate);
        input[i] = {sample, sample};
    }
    constexpr double destination = (static_cast<double>(motionFilterACutoff) + 1.) / destinationDomain;
    constexpr auto filter = std::array{Control{motionFilterAOn, 1.}, Control{motionFilterAType, 0.},
        Control{motionFilterACutoff, .35}, Control{motionFilterARes, .1}, Control{motionFilterAMix, 1.}};
    const auto run = [&](std::span<const Control> controls, std::span<const Note> notes) {
        Host host(module);
        require(host.component->getBusCount(kEvent, kInput) == 1, "MIDI modulation input is declared");
        host.start();
        host.automate(filter);
        host.automate(controls);
        return host.render(input, {}, notes);
    };

    const auto env = std::array{Control{envDestination, destination}, Control{envAmount, 1.},
        Control{envAttack, 0.}, Control{envDecay, 0.}, Control{envSustain, 1.}, Control{envRelease, 0.}};
    const auto midi = std::array{Note{2048, 48, true}, Note{10000, 48, false}};
    const auto noNote = run(env, {});
    const auto note = run(env, midi);
    auto latchControls = std::vector<Control>(env.begin(), env.end());
    latchControls.push_back({noteLatch, 1.});
    const auto latch = run(latchControls, {});
    require(rms(noNote, 4000, 8000) < .01 && rms(note, 4000, 8000) > .04,
            "MIDI held note opens Malstrom filter via envelope modulation");
    require(std::equal(note.begin(), note.begin() + midi[0].frame, noNote.begin()),
            "MIDI note does not alter audio before its offset");
    require(rms(note, 14000, 22000) < .01 && rms(latch, 14000, 22000) > .04,
            "note-off releases the envelope and Note Latch holds it open without MIDI");
    {
        Host prior(module), recalled(module);
        prior.start();
        prior.automate(filter);
        prior.automate(latchControls);
        MemoryStream state;
        prior.save(state);
        recalled.start();
        recalled.load(state);
        require(recalled.controller->getParamNormalized(noteLatch) == 1.,
                "Note Latch is recalled by the controller");
        require(recalled.render(input) == latch, "latched modulation and its destination recall exactly");
    }

    const double rateValue = std::log2(2. / .05) / 9.;
    const auto lfo = std::array{Control{lfo1Destination, destination}, Control{lfo1Amount, 1.},
        Control{lfo1Mode, .5}, Control{lfo1Shape, 1.}, Control{lfo1Rate, rateValue}, Control{lfo1Sync, 0.}};
    const auto lfoNote = run(lfo, std::array{Note{2048, 48, true}});
    require(rms(lfoNote, 4000, 8000) > .04 && rms(lfoNote, 17000, 21000) < .01 &&
            rms(lfoNote, 28000, 32000) > .04, "retriggered square LFO moves the filter cutoff at its set rate");
    std::cout << "PASS MIDI note timing, ADSR release, Note Latch, retriggered LFO, and modulation state recall\n";
}

void checkAnchoredLfo(const ModulePtr& module) {
    const Audio input(48000,{.1,.1});
    const auto midi = std::array{Note{14160,48,true},Note{30960,48,false}};
    const auto run = [&](bool latch,std::span<const Note> notes) {
        Host host(module);
        host.start();
        host.automate(std::array{Control{utilityOn,1.},Control{noteLatch,latch ? 1. : 0.},
            Control{lfo1Mode,.5},Control{lfo1Shape,.5},Control{lfo1Sync,1.},Control{lfo1Division,6./11.},
            Control{lfoOption(0,LfoOption::anchor),1.},
            Control{matrixParam(0,MatrixField::source),static_cast<double>(firstLfo)/(modSourceCount-1)},
            Control{matrixParam(0,MatrixField::destination),(static_cast<double>(utilityLevel)+1.)/destinationDomain},
            Control{matrixParam(0,MatrixField::amount),.625}});
        return host.render(input,{},notes);
    };
    const auto baseline = run(false,{});
    const auto latched = run(true,midi);
    const auto unlatched = run(false,midi);
    const auto output = [&](const Audio& audio,int position) { return audio[position+InsertEffects::blockSize][0]; };
    require(output(baseline,11000) > output(baseline,5000)+.02,
            "anchored LFO modulates even without MIDI or Note Latch");
    require(std::abs(output(baseline,18000)-output(latched,18000)) > .02,
            "a real note temporarily overrides the anchor");
    require(output(baseline,36000) == output(latched,36000) &&
            std::abs(output(baseline,36000)-output(unlatched,36000)) > .02,
            "releasing the note resumes host phase with latch and continues the retriggered phase without it");
    const auto older = run(false,std::array{Note{14160,48,true},Note{39984,48,false}});
    const auto overlap = run(false,std::array{Note{14160,48,true},Note{20400,55,true},
        Note{30960,55,false},Note{39984,48,false}});
    const auto repeatedPitch = run(false,std::array{Note{14160,48,true,10},Note{20400,48,true,11},
        Note{30960,48,false,11},Note{39984,48,false,10}});
    require(std::abs(output(older,27000)-output(overlap,27000)) > .02,
            "the newest held note owns the phase while both are held");
    require(overlap == repeatedPitch, "same-pitch and distinct-pitch overlaps restore the same timed LFO");
    for (int position=31104; position<39984; ++position)
        require(std::abs(output(older,position)-output(overlap,position)) < 1.e-7,
                "releasing the newest note restores the elapsed phase of the older held note");
    std::cout << "PASS host-anchored LFO startup, MIDI override and Note Latch phase restoration\n";
    std::cout << "PASS overlapping MIDI notes restore the older held LFO phase\n";
}

double sourceValue(int source) { return static_cast<double>(source) / (modSourceCount - 1); }
double targetValue(ParamID id) {
    const auto key = id >= compressorsStart ? compressorDestinationBase+(id-compressorsStart) : id;
    return (static_cast<double>(key)+1.)/destinationDomain;
}

void checkCompressorInstances(const ModulePtr& module) {
    using Key = CompressorParam;
    constexpr int frames = 48000;
    Audio input(frames);
    for (std::size_t i=0; i<input.size(); ++i) {
        const auto tone = .22*std::sin(2.*std::numbers::pi*500.*static_cast<double>(i)/rate);
        input[i] = {tone,.25*tone};
    }
    const auto first = [](Key field) { return compressorParam(0,field); };
    const auto second = [](Key field) { return compressorParam(1,field); };
    const std::array linear {Control{first(Key::present),1.},Control{second(Key::present),1.},
        Control{first(Key::order),.98},Control{second(Key::order),1.},
        Control{first(Key::ratio),0.},Control{second(Key::ratio),0.},
        Control{first(Key::gain),.625},Control{second(Key::gain),.5625}};
    const auto render = [&](std::span<const Control> tweaks) {
        Host host(module);
        host.start();
        host.automate(linear);
        if (!tweaks.empty()) host.automate(tweaks);
        return host.render(input);
    };
    const auto gainDb = [&](const Audio& audio, std::size_t channel = 0) {
        double sourceEnergy = 0., outputEnergy = 0.;
        for (std::size_t i=frames/2; i<input.size()-InsertEffects::blockSize; ++i) {
            const auto source = input[i][channel];
            const auto output = audio[i+InsertEffects::blockSize][channel];
            sourceEnergy += source*source;
            outputEnergy += output*output;
        }
        return 10.*std::log10(outputEnergy/sourceEnergy);
    };
    const auto combined = render({});
    const auto one = render(std::array{Control{second(Key::power),0.}});
    require(std::abs(gainDb(combined)-9.) < .01 && std::abs(gainDb(one)-6.) < .01,
            "two compressor DSP instances apply independent makeup gain and bypass");

    const double ratio4 = std::log(4.)/std::log(20.);
    const std::array orderA {Control{second(Key::ratio),ratio4},Control{second(Key::threshold),.5}};
    const std::array orderB {Control{second(Key::ratio),ratio4},Control{second(Key::threshold),.5},
        Control{first(Key::order),1.},Control{second(Key::order),.98}};
    require(std::abs(gainDb(render(orderA))-gainDb(render(orderB))) > 1.,
            "moving the gain stage across the nonlinear compressor changes actual serial DSP order");

    Host both(module), recalled(module);
    both.start();
    both.automate(linear);
    both.automate(std::array{Control{second(Key::mode),1.},Control{second(Key::below),0.},
        Control{macroParam(0),.25},Control{matrixParam(0,MatrixField::source),sourceValue(firstMacro)},
        Control{matrixParam(0,MatrixField::destination),targetValue(second(Key::mix))},
        Control{matrixParam(0,MatrixField::amount),.25}});
    MemoryStream saved;
    both.save(saved);
    const auto routed = both.render(input);
    const auto manual = render(std::array{Control{second(Key::mode),1.},Control{second(Key::below),0.},
        Control{second(Key::mix),.875}});
    require(routed == manual, "matrix route reaches only the named Multiband compressor target");
    require(std::abs(gainDb(routed)-gainDb(routed,1)) < .01,
            "compression and crossover preserve the stereo image");
    recalled.start();
    recalled.load(saved);
    require(recalled.controller->getParamNormalized(first(Key::mode)) == 0. &&
            recalled.controller->getParamNormalized(second(Key::mode)) == 1. && recalled.render(input) == routed,
            "two independent compressor modes and automation route recall sample identical audio");

    const auto reuse = [&](bool addAgain) {
        Host host(module);
        host.start();
        host.automate(std::array{Control{first(Key::present),1.},Control{first(Key::ratio),1.},
            Control{first(Key::threshold),.4},Control{first(Key::release),1.}});
        const Audio loud(12000,{.75,.75});
        host.render(loud);
        if (addAgain) {
            // Simulate a host coalescing remove and add to a final present=1.
            host.automate(std::array{Control{first(Key::present),1.},Control{first(Key::revision),1./65536.}});
        }
        const Audio quiet(2048,{.01,.01});
        return host.render(quiet);
    };
    require(std::abs(reuse(true)[256][0]-.01) < .00001 && reuse(false)[256][0] < .004,
            "coalesced slot reuse resets the previous detector history");
    std::cout << "PASS independent Single and Multiband compressor instances, order, bypass, matrix and recall\n";
}

void checkEnvelopeLevels(const ModulePtr& module) {
    Host original(module), recalled(module);
    original.start();
    const auto env = envelopeStarts[1];
    const std::array controls {Control{utilityOn,1.},Control{env,.75},Control{env+3,.5},
        Control{envelopeLevel(1,false),.375},Control{envelopeLevel(1,true),.125},
        Control{matrixParam(0,MatrixField::source),sourceValue(firstEnvelope+1)},
        Control{matrixParam(0,MatrixField::destination),targetValue(utilityLevel)},
        Control{matrixParam(0,MatrixField::amount),.625}};
    original.automate(controls);
    MemoryStream state;
    original.save(state);
    const Audio input(20000,{.125,.125});
    constexpr std::array notes {Note{4096,48,true},Note{12000,48,false}};
    const auto actual = original.render(input,{},notes);
    const auto levelAt = [&](int frame) {
        return (std::sqrt(actual[frame+InsertEffects::blockSize][0]/.125)*.5-.5)*4.;
    };
    require(std::abs(levelAt(2048)-.125) < 1.e-5, "ENV 2 rests at its configured end level");
    require(std::abs(levelAt(4096)-.375) < .001, "first envelope attack starts at its configured level");
    const double attackProgress = 4097. * 1000. / (rate * std::exp2(13. * .75));
    require(std::abs(levelAt(8192)-std::lerp(.375,1.,attackProgress)) < 1.e-5,
            "the envelope rises at the configured attack time");
    require(std::abs(levelAt(19000)-.125) < 1.e-5, "release returns to the configured end level");
    recalled.start();
    recalled.load(state);
    require(recalled.controller->getParamNormalized(envelopeLevel(1,false)) == .375 &&
            recalled.controller->getParamNormalized(envelopeLevel(1,true)) == .125,
            "envelope endpoints recall in the controller");
    require(recalled.render(input,{},notes) == actual, "envelope endpoints recall sample-identical audio");
    std::cout << "PASS Envelope 2 start and end levels, MIDI transitions, and exact audio recall\n";
}

void checkMatrix(const ModulePtr& module) {
    const auto input = stereoImpulses();
    const auto reference = [&](double mix, double delay) {
        Host host(module);
        host.start();
        host.automate(delayControls);
        host.automate(std::array{Control{rackMix, mix}, Control{delayMix, delay}});
        return host.render(input);
    };
    constexpr int last = 63;
    static_assert(matrixRows == 64);
    Host host(module);
    host.start();
    host.automate(delayControls);
    const std::array controls{
        Control{rackMix, .375}, Control{delayMix, .25}, Control{macroParam(7), .75}, Control{macroParam(6), .5},
        Control{matrixParam(last, MatrixField::source), sourceValue(firstMacro + 7)},
        Control{matrixParam(last, MatrixField::destination), targetValue(rackMix)},
        Control{matrixParam(last, MatrixField::amount), .75}, Control{matrixParam(last, MatrixField::bipolar), 1.},
        Control{matrixParam(last, MatrixField::aux), sourceValue(firstMacro + 6)},
        Control{matrixParam(3, MatrixField::source), sourceValue(firstMacro + 7)},
        Control{matrixParam(3, MatrixField::destination), targetValue(delayMix)},
        Control{matrixParam(3, MatrixField::amount), 1.}, Control{matrixParam(3, MatrixField::output), .5}
    };
    host.automate(controls);
    MemoryStream saved;
    host.save(saved);
    const auto routed = host.render(input);
    // Row 64 adds (2 * .75 - 1) * .5 aux * .5 amount. Row 4 adds .75 * .5 output.
    require(routed == reference(.5, .625), "rows 4 and 64 match both independently dialled destinations");
    require(routed != reference(.375, .625) && routed != reference(.5, .25),
            "removing either route changes the stereo render");
    Host restored(module);
    restored.start();
    restored.load(saved);
    for (const auto control : controls)
        require(std::abs(restored.controller->getParamNormalized(control.id) - control.value) < 1.e-6,
                "recall every stored matrix source, destination, depth, polarity, auxiliary, and output");
    require(restored.render(input) == routed, "two-target matrix audio recalls exactly in a fresh component");
    Host negative(module);
    negative.start();
    negative.load(saved);
    negative.automate(std::array{Control{macroParam(7), .25}, Control{macroParam(6), .25},
        Control{matrixParam(last, MatrixField::invert), 1.}, Control{matrixParam(3, MatrixField::bypass), 1.}});
    // Negative bipolar signal, inverted auxiliary and bypassed row 4.
    require(negative.render(input) == reference(.1875, .25), "negative bipolar, inverted aux and row bypass");
    std::cout << "PASS Route 64, same macro to two destinations, bipolar signs, auxiliary scaling/inversion, row bypass and exact recall\n";
}

void checkMidiMappingAndAux(const ModulePtr& module) {
    Host host(module);
    FUnknownPtr<IMidiMapping> midi(host.controller);
    require(midi != nullptr, "controller exposes VST3 IMidiMapping");
    using Assignment = std::pair<CtrlNumber, ParamID>;
    constexpr std::array assignments {Assignment{kCtrlModWheel, midiWheel}, Assignment{kPitchBend, midiBend},
        Assignment{kAfterTouch, midiPressure}, Assignment{kCtrlBreath, midiBreath},
        Assignment{kCtrlExpression, midiExpression}, Assignment{kCtrlSustainOnOff, midiSustain},
        Assignment{kCtrlAllNotesOff, midiPanic}, Assignment{kCtrlAllSoundsOff, midiPanic}};
    for (const auto [number, expected] : assignments) {
        for (int16 channel = 0; channel < 16; ++channel) {
            ParamID mapped{};
            require(midi->getMidiControllerAssignment(0, channel, number, mapped) == kResultTrue && mapped == expected,
                    "host resolves continuous controllers, sustain, bend, pressure and panic on all 16 channels");
        }
    }
    ParamID wheel{};
    require(midi->getMidiControllerAssignment(1, 0, kCtrlModWheel, wheel) == kResultFalse &&
            midi->getMidiControllerAssignment(0, 16, kCtrlModWheel, wheel) == kResultFalse,
            "unsupported MIDI bus and channel are rejected");
    require(midi->getMidiControllerAssignment(0, 15, kCtrlModWheel, wheel) == kResultTrue, "retrieve wheel ID for audio");
    host.start(kSample32, 1);
    host.automate(std::array{Control{wheel, .75}, Control{delayEnabled, 1.}, Control{rackMix, 0.},
        Control{matrixParam(63, MatrixField::source), sourceValue(modWheelSource)},
        Control{matrixParam(63, MatrixField::aux), sourceValue(sidechainLevel)},
        Control{matrixParam(63, MatrixField::destination), targetValue(rackMix)},
        Control{matrixParam(63, MatrixField::amount), 1.}});
    const Audio input(8192, {.5, .25}), sidechain(input.size(), {.5, .5});
    const auto dry = host.render(input);
    const auto driven = host.render(input, sidechain);
    // DDL in Off mutes the wet path. A .75 wheel and .5 sidechain give .375 rack mix.
    require(dry.back() == Frame{.5, .25} && std::abs(driven.back()[0] - .3125) < 1.e-5 &&
            std::abs(driven.back()[1] - .15625) < 1.e-5,
            "mapped MIDI wheel multiplies a real auxiliary bus level to modulate the stereo audio");
    MemoryStream saved;
    host.save(saved);
    Host recalled(module);
    recalled.start(kSample32, 1);
    recalled.load(saved);
    require(recalled.controller->getParamNormalized(wheel) == 0. && recalled.render(input, sidechain).back() == dry.back(),
            "restore the route while clearing the previous live MIDI controller value");
    std::cout << "PASS MIDI mapping on 16 channels, delivered wheel automation, live sidechain modulation and transient MIDI reset\n";
}

void checkPerformanceSources(const ModulePtr& module) {
    const Audio input(4096, {.5, .25}), aux(input.size(), {.375, .375});
    const auto route = [](Host& host, ModSource source) {
        host.automate(std::array{Control{delayEnabled, 1.}, Control{rackMix, 0.},
            Control{matrixParam(0, MatrixField::source), sourceValue(source)},
            Control{matrixParam(0, MatrixField::destination), targetValue(rackMix)},
            Control{matrixParam(0, MatrixField::amount), 1.}});
    };
    const auto render = [&](ModSource source, std::span<const Note> notes = {},
                            std::optional<Control> cc = {}, int blockSize = callback) {
        Host host(module);
        host.start(kSample32, source == sidechainLevel ? 1 : 0, rate, blockSize);
        route(host, source);
        if (cc) host.automate(std::span(&*cc,1));
        return host.render(input, source == sidechainLevel ? aux : Audio{}, notes);
    };
    const auto level = [](const Frame& frame, double source, const char* label) {
        require(std::abs(frame[0] - .5*(1.-source)) < 1.e-5 &&
                std::abs(frame[1] - .25*(1.-source)) < 1.e-5, label);
    };
    constexpr std::array notes {Note{113,48,true,1,.375f}, Note{2051,48,false,1,.625f}};
    level(render(noteNumber,notes).back(),48./127.,"Note number modulates actual gain");
    level(render(noteVelocity,notes).back(),.375,"Note velocity modulates actual gain");
    level(render(releaseVelocity,notes).back(),.625,"Release velocity modulates actual gain");
    const auto gate = render(noteGate,notes);
    level(gate[1024],1.,"Note gate opens with first note");
    level(gate.back(),0.,"Note gate closes with final release");

    constexpr std::array twoNotes {Note{113,48,true,1}, Note{1101,48,false,1}, Note{2113,60,true,2}};
    const auto random1 = render(noteRandom1,twoNotes);
    const auto random2 = render(noteRandom2,twoNotes);
    require(std::abs(random1[1024][0] - random1.back()[0]) > .01 &&
            std::abs(random2[1024][0] - random2.back()[0]) > .01 &&
            std::abs(random1.back()[0] - random2.back()[0]) > .01,
            "both independent Note random sources change gain on a new note");
    const auto alt1 = render(noteAlt1,twoNotes);
    const auto alt2 = render(noteAlt2,twoNotes);
    level(alt1[1024],1.,"Note alternate 1 rises on first note");
    level(alt1.back(),0.,"Note alternate 1 falls on second note");
    level(alt2[1024],0.,"Note alternate 2 starts low");
    level(alt2.back(),1.,"Note alternate 2 rises on second note");

    for (const auto [source,id] : std::array{std::pair{modWheelSource,midiWheel},
            std::pair{pitchBendSource,midiBend}, std::pair{pressureSource,midiPressure},
            std::pair{breathSource,midiBreath}, std::pair{expressionSource,midiExpression}}) {
        level(render(source,{},Control{id,.25}).back(),.25,"low mapped MIDI control affects gain");
        level(render(source,{},Control{id,.75}).back(),.75,"high mapped MIDI control affects gain");
    }
    level(render(inputLevel).back(),.5,"Input level uses main audio");
    level(render(sidechainLevel).back(),.375,"Sidechain level uses auxiliary audio");

    constexpr std::array pressureNotes {Note{113,48,true,1}, Note{307,48,true,1,.25f,true},
        Note{1113,48,true,2}, Note{1307,48,true,1,.375f,true}, Note{1807,48,true,2,.625f,true},
        Note{2407,48,false,2}, Note{3407,48,false,1}};
    const auto pressure = render(pressureSource,pressureNotes);
    level(pressure[800],.25,"poly pressure drives its assigned note");
    level(pressure[1600],0.,"same-pitch older note pressure leaves the active note alone");
    level(pressure[2200],.625,"poly pressure follows the active overlapping note");
    level(pressure[3000],.375,"release restores pressure for the previously held note");
    level(pressure.back(),0.,"all released notes clear poly pressure");
    require(pressure == render(pressureSource,pressureNotes,{},31) &&
            pressure == render(pressureSource,pressureNotes,{},512), "MIDI performance is block-size invariant");

    Host sustain(module);
    sustain.start();
    route(sustain,noteGate);
    sustain.automate(std::array{Control{midiSustain,1.}});
    level(sustain.render(input,{},notes).back(),1.,"sustain keeps the gate open after release");
    sustain.automate(std::array{Control{midiSustain,0.}});
    level(sustain.render(input).back(),0.,"releasing sustain closes the gate");
    level(sustain.render(input,{},std::array{Note{113,48,true}}).back(),1.,"physical note opens the gate");
    sustain.automate(std::array{Control{midiPanic,0.}});
    level(sustain.render(input).back(),0.,"all-notes-off closes the gate");
    std::cout << "PASS all 15 MIDI/AUX sources affect output, poly pressure tracks note ID, sustain and panic release\n";
}

double toneLevel(const Audio& audio, int lane, double hz, double sampleRate = rate) {
    std::complex<double> sum{};
    const int frames = static_cast<int>(sampleRate);
    for (int n = 0; n < frames; ++n)
        sum += audio[audio.size() - frames + n][lane] * std::polar(1., -2. * std::numbers::pi * hz * n / sampleRate);
    return 2. * std::abs(sum) / frames;
}

void checkBodeAndUtility(const ModulePtr& module) {
    Audio tone(48000);
    for (std::size_t i = 0; i < tone.size(); ++i) {
        const double value = .25 * std::sin(2. * std::numbers::pi * 1000. * i / rate);
        tone[i] = {value, value};
    }
    const auto order = [&](bool utilityFirst) {
        Host host(module);
        host.start();
        host.automate(std::array{Control{bodeOn, 1.}, Control{bodeShift, 1.}, Control{bodeRange, 1. / 3.},
            Control{bodeWidth, 1.}, Control{bodeDirection, .5}, Control{bodeMix, 1.},
            Control{utilityOn, 1.}, Control{utilityWidth, 0.}, Control{utilityMix, 1.},
            Control{utilityOrder, utilityFirst ? 0. : 1.}, Control{bodeOrder, utilityFirst ? 1. : 0.}});
        return host.render(tone);
    };
    const auto split = order(true);
    const auto combined = order(false);
    require(std::abs(toneLevel(split, 0, 900.) - .25) < .005 && toneLevel(split, 0, 1100.) < .002 &&
            std::abs(toneLevel(split, 1, 1100.) - .25) < .005 && toneLevel(split, 1, 900.) < .002,
            "Bode generates opposite 100-Hz shifts from a 1-kHz input with the native direction law");
    for (int lane = 0; lane < 2; ++lane)
        require(std::abs(toneLevel(combined, lane, 900.) - .125) < .005 &&
                std::abs(toneLevel(combined, lane, 1100.) - .125) < .005,
                "reordering Utility after Bode folds both shifted sidebands into each channel");
    Host utility(module);
    utility.start();
    utility.automate(std::array{Control{utilityOn, 1.}, Control{utilityLevel, .25},
        Control{utilityBalance, 1.}, Control{utilityMix, 1.}});
    const auto balanced = utility.render(tone);
    require(toneLevel(balanced, 0, 1000.) < 1.e-7 && std::abs(toneLevel(balanced, 1, 1000.) - .0625) < .0001,
            "Utility full right balance and quarter gain");
    std::cout << "PASS Bode sidebands, Utility gain/balance/mono width, and audible inter-module order\n";
}

void checkUtilityFilterResponse(const ModulePtr& module, const ModulePtr& legacy) {
    constexpr double cutoff = 150.;
    const auto normalized = [](double a,double b) { return std::log(cutoff/a)/std::log(b/a); };
    const auto high = Control{utilityHighpass,normalized(5.,400.)};
    const auto low = Control{utilityLowpass,normalized(50.,20000.)};
    const auto bass = Control{utilityBassFreq,normalized(20.25,400.)};
    constexpr std::array frequencies{75.,150.,300.,600.};
    for (const double sampleRate : {48000.,96000.}) {
        Audio input(static_cast<std::size_t>(sampleRate*1.25));
        for (std::size_t i = 0; i < input.size(); ++i) {
            for (std::size_t band = 0; band < frequencies.size(); ++band) {
                const auto wave = .03*std::sin(2.*std::numbers::pi*frequencies[band]*i/sampleRate);
                input[i][0] += wave;
                input[i][1] += band < 2 ? -wave : wave;
            }
        }
        const auto db = [&](const Audio& audio,std::size_t band) {
            return 20.*std::log10(toneLevel(audio,0,frequencies[band],sampleRate)/.03);
        };
        Host hp(module), lp(module), mono(module);
        hp.start(kSample32,0,sampleRate,31);
        lp.start(kSample32,0,sampleRate,97);
        mono.start(kSample32,0,sampleRate,512);
        hp.automate(std::array{Control{utilityOn,1.},high});
        lp.automate(std::array{Control{utilityOn,1.},low});
        mono.automate(std::array{Control{utilityOn,1.},Control{utilityBassMono,1.},bass});
        const auto highpass = hp.render(input);
        const auto lowpass = lp.render(input);
        const auto monosub = mono.render(input);
        require(std::abs(db(highpass,0)+24.61)<.04 && std::abs(db(highpass,1)+6.02)<.04,
                "Steep Utility high-pass matches measured 150 Hz and half-cutoff attenuation");
        require(std::abs(db(lowpass,2)+12.31)<.04 && std::abs(db(lowpass,3)+24.11)<.04,
                "Steep Utility low-pass matches measured 2x and 4x cutoff attenuation");
        require(std::abs(db(monosub,0)+24.61)<.04 && std::abs(db(monosub,1)+6.02)<.04 &&
                std::abs(db(monosub,2))<.01 && std::abs(db(monosub,3))<.01,
                "Steep Utility bass mono removes side energy while preserving mid");
        Host blend(module);
        blend.start(kSample32,0,sampleRate,97);
        blend.automate(std::array{Control{utilityOn,1.},high,Control{utilityMix,0.},Control{utilityLevel,.25}});
        const auto quiet = blend.render(input);
        require(std::abs(db(quiet,0)+12.0412)<.01 && std::abs(db(quiet,2)+12.0412)<.01,
                "Utility level follows the blend and still acts at zero wet");
        Host order(module);
        order.start(kSample32,0,sampleRate,97);
        order.automate(std::array{Control{utilityOn,1.},Control{utilityMix,.5},Control{utilityWidth,0.},
            Control{utilityInvertL,1.},Control{utilityBalance,1.}});
        const Audio rightOnly(4096,Frame{0.,.1});
        const auto ordered = order.render(rightOnly).back();
        require(std::abs(ordered[0]-.025)<1.e-6 && std::abs(ordered[1]-.1)<1.e-6,
                "balance and polarity precede stereo width with measured .75/.5 dry/wet weights");
        MemoryStream saved;
        hp.save(saved);
        Host recalled(module);
        recalled.start(kSample32,0,sampleRate,512);
        recalled.load(saved);
        require(recalled.controller->getParamNormalized(utilityFilterResponse) == 1. && recalled.render(input) == highpass,
                "Steep response saves and recalls identically at different host callback sizes");
        if (legacy) {
            Host old(legacy);
            old.start(kSample32,0,sampleRate,97);
            old.automate(std::array{Control{utilityOn,1.},high});
            MemoryStream previous;
            old.save(previous);
            rewind(previous);
            IBStreamer reader(&previous,kLittleEndian);
            int32 magic{}, version{};
            require(reader.readInt32(magic) && reader.readInt32(version), "read migration fixture version");
            if (version == 4) {
                Host migrated(module);
                migrated.start(kSample32,0,sampleRate,31);
                migrated.load(previous);
                require(migrated.controller->getParamNormalized(utilityFilterResponse) == 0. &&
                        migrated.render(input) == old.render(input), "recall v4 Utility response sample-for-sample");
            }
        }
    }
    std::cout << "PASS measured Utility filter attenuation and bass-side routing at 48/96 kHz, state and 31/97/512-sample host callbacks\n";
}

void checkLegacyRecall(const ModulePtr& module, const ModulePtr& legacy) {
    Host before(legacy ? legacy : module);
    before.start();
    before.automate(delayControls);
    before.automate(std::array{Control{pumpDepth, .3125}, Control{lfo1Destination, targetValue(motionFilterACutoff)},
        Control{lfo1Amount, .625}, Control{stereoSwapOn, 1.}, Control{orderDelay, 0.}, Control{stereoSwapOrder, 1.}});
    MemoryStream saved, synthetic;
    before.save(saved);
    rewind(saved);
    IBStreamer reader(&saved, kLittleEndian);
    int32 magic{}, version{}, count{};
    require(reader.readInt32(magic) && reader.readInt32(version) && reader.readInt32(count) &&
            magic == 0x4b525852, "read saved rack format");
    if (legacy) {
        require((version == 1 && count == legacyParamCount) || (version == 2 && count == version2ParamCount) ||
                (version == 3 && count == version3ParamCount) || (version == 4 && count == version4ParamCount),
                "previous bundle produces supported historical state");
    } else {
        require(version >= 2 && count >= legacyParamCount, "current state includes historical parameters");
        IBStreamer writer(&synthetic, kLittleEndian);
        require(writer.writeInt32(magic) && writer.writeInt32(1) && writer.writeInt32(legacyParamCount),
                "construct historical version-1 fixture header");
        for (int32 i = 0; i < legacyParamCount; ++i) {
            float value{};
            require(reader.readFloat(value) && writer.writeFloat(value), "copy historical parameter");
        }
    }
    Host after(module);
    after.start();
    after.automate(std::array{Control{macroParam(7), .875}, Control{matrixParam(63, MatrixField::source), 1.}});
    after.load(legacy ? saved : synthetic);
    require(std::abs(after.controller->getParamNormalized(lfo1Destination) - targetValue(motionFilterACutoff)) < 1.e-6 &&
            after.controller->getParamNormalized(lfo1Amount) == .625 &&
            after.controller->getParamNormalized(pumpDepth) == .3125 &&
            after.controller->getParamNormalized(envelopeLevel(1,true)) == 0. &&
            after.controller->getParamNormalized(compressorParam(0,CompressorParam::present)) == 0. &&
            after.controller->getParamNormalized(macroParam(7)) == 0. &&
            after.controller->getParamNormalized(matrixParam(63, MatrixField::source)) == 0.,
            "migrate original destinations and reset new matrix and macro parameters to defaults");
    const auto input = stereoImpulses();
    const auto rendered = after.render(input);
    requireEcho(rendered, after.processor->getLatencySamples(), 1);
    require(rendered == before.render(input), "migration keeps the rendered insert order and delay");
    std::cout << "PASS " << (legacy ? "previous bundle's" : "synthetic") << " version-"
              << (legacy ? version : 1) << " state, class IDs, new defaults and audio\n";
}

struct EditorWindow {
    IPtr<IPlugView> view;
    HWND parent{};
    bool attached = false;
    ~EditorWindow() {
        if (attached) view->removed();
        if (parent) DestroyWindow(parent);
    }
};

void checkEditor(const ModulePtr& module, const std::filesystem::path& capture, bool expectError) {
    Host host(module);
    host.start();
    host.automate(delayControls);
    MemoryStream state;
    host.save(state);
    host.load(state);
    for (int open = 0; open < 2; ++open) {
        EditorWindow editor{owned(host.controller->createView(ViewType::kEditor))};
        ViewRect rect{};
        require(editor.view && editor.view->isPlatformTypeSupported(kPlatformTypeHWND) == kResultOk &&
                editor.view->getSize(&rect) == kResultOk, "editor advertises an HWND view");
        require(rect.getWidth() > 0 && rect.getHeight() > 0, "editor has valid dimensions");
        editor.parent = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0,
            rect.getWidth(), rect.getHeight(), nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        require(editor.parent != nullptr, "create hidden editor parent");
        editor.attached = editor.view->attached(editor.parent, kPlatformTypeHWND) == kResultOk;
        require(editor.attached, "attach editor to hidden window");
        const auto child = GetWindow(editor.parent, GW_CHILD);
        require(child != nullptr, "editor creates a child window");
        require(host.controller->getParamNormalized(delayEnabled) == .5, "editor reopen retains the insert power state");
        ViewRect resized{0,0,1040,620};
        require(editor.view->canResize() == kResultTrue &&
            editor.view->checkSizeConstraint(&resized) == kResultTrue &&
            resized.getWidth() == 1040 && resized.getHeight() == 620 &&
            editor.view->onSize(&resized) == kResultOk, "apply independent editor dimensions");
        RECT client{};
        require(GetClientRect(child,&client) && client.right == 1040 && client.bottom == 620,
            "Win32 child fills resized host view");
        rect = resized;

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = rect.getWidth();
        info.bmiHeader.biHeight = -rect.getHeight();
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* raw{};
        const auto bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &raw, nullptr, 0);
        const auto dc = CreateCompatibleDC(nullptr);
        const auto previous = dc && bitmap ? SelectObject(dc, bitmap) : nullptr;
        bool painted = false, written = true;
        if (previous) {
            SendMessageW(child, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
            GdiFlush();
            const auto count = static_cast<std::size_t>(rect.getWidth()) * rect.getHeight();
            const auto* pixels = static_cast<const uint32*>(raw);
            const auto neutral = std::count_if(pixels,pixels + count,[](uint32 pixel) {
                return (pixel & 0xffffff) == 0x13171c;
            });
            painted = expectError ? neutral < count && neutral > count * 98 / 100 : neutral == count;
            if (open == 1 && painted && !capture.empty()) {
                const auto bytes = static_cast<DWORD>(count * sizeof(uint32));
                BITMAPFILEHEADER file {0x4d42, bytes + 54, 0, 0, 54};
                std::ofstream out(capture, std::ios::binary);
                out.write(reinterpret_cast<const char*>(&file), sizeof(file));
                out.write(reinterpret_cast<const char*>(&info.bmiHeader), sizeof(info.bmiHeader));
                out.write(static_cast<const char*>(raw), bytes);
                written = static_cast<bool>(out);
            }
            SelectObject(dc, previous);
        }
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
        require(painted && written, "paint the expected blank shell or error message");
        const auto before = host.controller->getParamNormalized(rackBypass);
        SendMessageW(child,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(908,32));
        require(host.controller->getParamNormalized(rackBypass) == before,
            "host shell contains no effect controls");
    }
    std::cout << "PASS " << (expectError ? "editor error message" : "blank editor shell")
              << " attach, resize, paint, click, close, and reopen\n";
}
}

int main(int argc, char** argv) {
    if (argc < 2 || argc > 4) {
        std::cerr << "Usage: RhythmRackCheck <VST3 bundle> [editor.bmp or -] [previous VST3 bundle]\n";
        return 2;
    }
    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int result = 0;
    try {
        std::string error;
        const auto module = VST3::Hosting::Module::create(argv[1], error);
        if (!module) throw std::runtime_error(error);
        ModulePtr legacy;
        if (argc == 4) {
            legacy = VST3::Hosting::Module::create(argv[3], error);
            if (!legacy) throw std::runtime_error(error);
        }
        const auto run = [&](const char* name, auto check) {
            try {
                check();
            } catch (const std::exception& failure) {
                std::cerr << "FAIL " << name << " - " << failure.what() << '\n';
                result = 1;
            }
        };
        std::cout << std::unitbuf;
        run("dry path", [&] { checkPassThrough(module); });
        run("Scream power and Damage modes", [&] { checkScreamModes(module); });
        run("delay, order and state", [&] { checkDelayAndRecall(module); });
        run("feedback bounds", [&] { checkFeedbackCeiling(module); });
        run("auxiliary input", [&] { checkVocoder(module); });
        run("note modulation", [&] { checkNoteModulation(module); });
        run("host anchor", [&] { checkAnchoredLfo(module); });
        run("envelope endpoints", [&] { checkEnvelopeLevels(module); });
        run("modulation matrix", [&] { checkMatrix(module); });
        run("MIDI mapping and sidechain modulation", [&] { checkMidiMappingAndAux(module); });
        run("MIDI and audio source signals", [&] { checkPerformanceSources(module); });
        run("Bode and Utility", [&] { checkBodeAndUtility(module); });
        run("Utility filter response", [&] { checkUtilityFilterResponse(module, legacy); });
        run("repeatable compressor inserts", [&] { checkCompressorInstances(module); });
        run("historical state migration", [&] { checkLegacyRecall(module, legacy); });
        run("editor host shell", [&] {
            checkEditor(module, argc >= 3 && std::string_view(argv[2]) != "-" ?
                std::filesystem::path(argv[2]) : std::filesystem::path{},
                !std::filesystem::exists(std::filesystem::path(argv[1]) /
                    "Contents" / "Resources" / "WebEditor" / "index.html"));
        });
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        result = 1;
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}
