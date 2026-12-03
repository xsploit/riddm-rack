// Offline comparison helper. "dump" writes the installed effect's empty
// component state. "render" loads a fixture state and processes stereo f32.
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

static void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

int main(int argc, char** argv) {
    try {
        require(argc == 4 || argc == 8, "usage: serum2_native_probe dump DLL STATE | render DLL STATE INPUT.f32 OUTPUT.f32 RATE BPM");
        const bool dump = std::string_view(argv[1]) == "dump";
        require(dump ? argc == 4 : argc == 8 && std::string_view(argv[1]) == "render", "invalid operation");
        std::string error;
        const auto module = VST3::Hosting::Module::create(argv[2], error);
        require(bool(module), error.c_str());
        const auto& factory = module->getFactory();
        IPtr<HostApplication> application = owned(new HostApplication);
        factory.setHostContext(application);
        IPtr<IComponent> component;
        for (const auto& info : factory.classInfos()) {
            if (info.category() == kVstAudioEffectClass && info.name() == "Serum 2 FX")
                component = factory.createInstance<IComponent>(info.ID());
        }
        require(component && component->initialize(application) == kResultOk, "initialize Serum 2 FX");
        if (dump) {
            MemoryStream state;
            require(component->getState(&state) == kResultOk, "read component state");
            std::ofstream out(argv[3], std::ios::binary);
            require(bool(out.write(static_cast<const char*>(state.getData()), state.getSize())), "write state file");
        } else {
            std::ifstream stateFile(argv[3], std::ios::binary);
            std::vector<char> blob((std::istreambuf_iterator<char>(stateFile)), {});
            require(!blob.empty(), "read fixture state");
            MemoryStream state(blob.data(), static_cast<TSize>(blob.size()));
            require(component->setState(&state) == kResultOk, "load fixture state");
            FUnknownPtr<IAudioProcessor> processor(component);
            SpeakerArrangement stereo = SpeakerArr::kStereo;
            require(processor && processor->setBusArrangements(&stereo, 1, &stereo, 1) == kResultOk, "set stereo buses");
            require(component->activateBus(kAudio, kInput, 0, true) == kResultOk, "activate stereo input");
            require(component->activateBus(kAudio, kOutput, 0, true) == kResultOk, "activate stereo output");
            constexpr int block = 128;
            const double rate = std::stod(argv[6]), bpm = std::stod(argv[7]);
            require(std::isfinite(rate) && rate >= 8000. && rate <= 384000. && std::isfinite(bpm) && bpm > 0., "invalid rate or BPM");
            ProcessSetup setup {kRealtime, kSample32, block, rate};
            require(processor->setupProcessing(setup) == kResultOk && component->setActive(true) == kResultOk, "activate processor");
            const auto started = processor->setProcessing(true);
            require(started == kResultOk || started == kNotImplemented, "start processing");
            std::ifstream in(argv[4], std::ios::binary);
            std::ofstream out(argv[5], std::ios::binary);
            require(in && out, "open audio files");
            std::array<float, 2 * block> interleaved;
            std::array<std::array<float, block>, 4> channels {};
            std::array<float*, 2> inPtr {channels[0].data(), channels[1].data()};
            std::array<float*, 2> outPtr {channels[2].data(), channels[3].data()};
            AudioBusBuffers ins {}, outs {};
            ins.numChannels = outs.numChannels = 2;
            ins.channelBuffers32 = inPtr.data(); outs.channelBuffers32 = outPtr.data();
            ProcessContext context {};
            context.state = ProcessContext::kPlaying | ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
            context.sampleRate = rate; context.tempo = bpm;
            while (in.read(reinterpret_cast<char*>(interleaved.data()), sizeof(interleaved)) || in.gcount()) {
                const auto bytes = in.gcount();
                require(bytes % (2 * sizeof(float)) == 0, "truncated stereo frame");
                const auto frames = static_cast<int32>(bytes / (2 * sizeof(float)));
                for (int n = 0; n < frames; ++n) {
                    channels[0][n] = interleaved[2 * n]; channels[1][n] = interleaved[2 * n + 1];
                }
                ProcessData data {};
                data.numInputs = data.numOutputs = 1; data.inputs = &ins; data.outputs = &outs;
                data.numSamples = frames; data.symbolicSampleSize = kSample32;
                data.processMode = kRealtime; data.processContext = &context;
                outs.silenceFlags = 0;
                require(processor->process(data) == kResultOk, "render audio");
                for (int n = 0; n < frames; ++n) {
                    interleaved[2 * n] = channels[2][n]; interleaved[2 * n + 1] = channels[3][n];
                }
                require(bool(out.write(reinterpret_cast<char*>(interleaved.data()), bytes)), "write audio");
                context.projectTimeSamples += frames;
                context.projectTimeMusic = context.projectTimeSamples * bpm / (rate * 60.);
            }
            processor->setProcessing(false);
            component->setActive(false);
        }
        component->terminate();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
