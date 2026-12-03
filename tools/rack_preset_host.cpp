#include "rhythm_rack.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/vstpresetfile.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace rhythm;
namespace fs = std::filesystem;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Rack {
public:
    explicit Rack(const fs::path& path) {
        std::string error;
        module = VST3::Hosting::Module::create(fs::absolute(path).u8string(),error);
        require(bool(module),error.c_str());
        const auto& factory = module->getFactory();
        factory.setHostContext(host);
        component = factory.createInstance<IComponent>(VST3::UID::fromTUID(processorUid.toTUID()));
        controller = factory.createInstance<IEditController>(VST3::UID::fromTUID(controllerUid.toTUID()));
        require(component && component->initialize(host) == kResultOk,"initialize Rack processor");
        require(controller && controller->initialize(host) == kResultOk,"initialize Rack controller");
    }

    ~Rack() {
        controller->terminate();
        component->terminate();
    }

    void dump(const fs::path& destination) {
        MemoryStream state;
        require(component->getState(&state) == kResultOk,"get default component state");
        constexpr std::size_t header = 12;
        require(state.getSize() >= header,"read default state header");
        const auto parameterCount = (state.getSize()-header)/sizeof(float);
        std::ofstream file(destination,std::ios::binary);
        require(bool(file.write(state.getData(),state.getSize())),"save default component state");

        // Parameter detents are read from the live controller. Module membership
        // uses the same catalogue that drives the native and WebView editors.
        char uid[33]{};
        processorUid.toString(uid);
        std::cout << "class\t" << uid << '\n';
        for (int32 i = 0; i < controller->getParameterCount(); ++i) {
            ParameterInfo info{};
            require(controller->getParameterInfo(i,info) == kResultOk,"get registered parameter");
            std::cout << "param\t" << info.id << '\t' << info.stepCount << '\n';
        }
        for (const auto& item : fixedModules) {
            std::cout << "module\t" << item.power << '\t' << item.order;
            for (const auto& range : item.knobs) {
                if (range.first && range.last < parameterCount) std::cout << '\t' << range.first << '\t' << range.last;
            }
            std::cout << '\n';
        }
        for (int i = 0; i < macroCount; ++i) std::cout << "macro\t" << macroParam(i) << '\n';
    }

    void check(const fs::path& path) {
        std::ifstream input(path,std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(input)),{});
        require(bytes.size() >= 48,"read preset file");
        MemoryStream stream(bytes.data(),bytes.size());
        PresetFile preset(&stream);
        require(preset.readChunkList() && preset.getClassID() == processorUid,"read Rack preset container");
        const auto* entry = preset.getEntry(kComponentState);
        require(entry && entry->offset >= 48 && entry->size >= 12 &&
                entry->offset <= static_cast<TSize>(bytes.size()) &&
                entry->size <= static_cast<TSize>(bytes.size()) - entry->offset,"find Rack component chunk");
        require(stream.seek(0,IBStream::kIBSeekSet,nullptr) == kResultOk,"rewind preset");
        require(PresetFile::loadPreset(&stream,processorUid,component,controller),"restore Rack preset via VST3 SDK");

        MemoryStream saved;
        require(component->getState(&saved) == kResultOk,"save restored Rack state");
        const char* expectedData = bytes.data()+entry->offset;
        constexpr std::size_t header = 12;
        require(saved.getSize() >= header,"read restored Rack state header");
        const bool migratedUtility = entry->size == header + version4ParamCount*sizeof(float) &&
            saved.getSize() == header + rackParamCount*sizeof(float) && expectedData[4] == 4 && saved.getData()[4] == 5;
        require(saved.getSize() == entry->size || migratedUtility,"unexpected restored Rack state size");
        if (migratedUtility) {
            float response{};
            std::memcpy(&response,saved.getData()+header+utilityFilterResponse*sizeof(float),sizeof(response));
            require(response == 0.f,"previous preset migrates to Legacy Utility response");
        }
        const auto prefix = migratedUtility ? header : 0;
        const auto mismatch = std::mismatch(expectedData+prefix,expectedData+entry->size,saved.getData()+prefix);
        if (mismatch.first != expectedData+entry->size)
            throw std::runtime_error("Rack state differs at byte " + std::to_string(mismatch.first-expectedData));

        for (int32 i = 0; i < controller->getParameterCount(); ++i) {
            ParameterInfo info{};
            require(controller->getParameterInfo(i,info) == kResultOk,"read restored controller parameter");
            require(info.id < (saved.getSize()-header)/sizeof(float),"parameter missing from saved Rack state");
            float expected{};
            std::memcpy(&expected,saved.getData()+header+sizeof(float)*info.id,sizeof(expected));
            require(std::abs(controller->getParamNormalized(info.id)-expected) < 1.e-7,
                    "restored Rack controller disagrees with component state");
        }
    }

private:
    VST3::Hosting::Module::Ptr module;
    IPtr<HostApplication> host = owned(new HostApplication);
    IPtr<IComponent> component;
    IPtr<IEditController> controller;
};
}

int wmain(int argc,wchar_t** argv) {
    try {
        require(argc == 4,"usage: RackPresetHost (dump BUNDLE DEFAULTS | check BUNDLE PRESET_DIRECTORY)");
        Rack rack(argv[2]);
        const std::wstring_view mode(argv[1]);
        if (mode == L"dump") {
            rack.dump(argv[3]);
        } else if (mode == L"check") {
            std::vector<fs::path> paths;
            for (const auto& entry : fs::recursive_directory_iterator(argv[3])) {
                if (entry.is_regular_file() && entry.path().extension() == L".vstpreset") paths.push_back(entry.path());
            }
            std::sort(paths.begin(),paths.end());
            require(!paths.empty(),"no presets to check");
            for (const auto& path : paths) {
                std::cout << path.u8string() << std::endl;
                rack.check(path);
            }
            std::cout << "PASS " << paths.size() << " presets restored through real processor and controller\n";
        } else {
            throw std::runtime_error("unknown command");
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
