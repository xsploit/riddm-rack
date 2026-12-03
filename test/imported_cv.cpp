// Build twice. GRAIN_CV_ORACLE emits reference values from Grain Relay's
// actual Engine. The Rack build compares its imported CV lane against them.
#ifdef GRAIN_CV_ORACLE
#include "engine.h"
#else
#include "imported_cv.h"
#endif

#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace relay;

constexpr int slices = 384;
constexpr std::array rates{44100.,48000.,96000.};
using Results = std::array<float,2 * slices * 4 * rates.size()>;

void require(bool ok,const char* description) {
    if (!ok) throw std::runtime_error(description);
}

Results trace(const std::filesystem::path& asset) {
    Results output {};
    std::size_t index = 0;
    for (double sampleRate : rates) {
        for (int variant=0; variant<4; ++variant) {
            auto p = initialParameters();
            p[soundSource] = p[modOnA] = p[modOnB] = 1.f;
            p[refOnA] = p[refOnB] = p[refLegato] = 0.f;
            p[shapeA] = variant % 2 ? 20.f / 31.f : 0.f;
            p[shapeB] = 20.f / 31.f;
            p[rateA] = variant == 0 ? 0.f : 64.f / 127.f;
            p[rateB] = 110.f / 127.f;
            p[syncA] = variant >= 2 ? 1.f : 0.f;
            p[syncB] = variant != 0 ? 1.f : 0.f;
            p[oneShotA] = p[oneShotB] = variant == 3 ? 1.f : 0.f;
            p[riffMacroEnabled] = variant % 2 ? 1.f : 0.f;
            p[riffMacroMin] = .55f;
            p[riffMacroMax] = .94f;
            p[riffMacro] = .5f;
#ifdef GRAIN_CV_ORACLE
            (void)asset;
            Engine cv;
            cv.prepare(sampleRate);
#else
            rhythm::ImportedCv cv;
            require(cv.prepare(sampleRate,asset),"read measured modulation asset");
            rhythm::State state{};
#endif
            const double advance = ((1. / 60000.) / sampleRate) * 120000. * (15360. * 64.);
            for (int slice=0; slice<slices; ++slice) {
                if (slice == 9) p[shapeA] = 20.f / 31.f;
                if (slice == 17) p[rateA] = p[riffMacro] = 1.f;
                if (slice == 73) p[modOnB] = 0.f;
                if (slice == 88) p[modOnB] = 1.f;
                const bool anchored = variant >= 2 && slice >= 13 && slice < 143;
                PhaserTempoFrame tempo {{},advance};
                if (anchored) tempo.absoluteTick = 7680 + std::lround(advance * slice);
                const bool trigger = slice == 2 || slice == 47 || slice == 173;
                Engine::ModulationCv value;
#ifdef GRAIN_CV_ORACLE
                cv.setReferenceRackTempo(tempo);
                if (trigger) cv.noteOn(36,0,slice,.8f,p);
                const Engine::VoiceModulation controls {Engine::voiceModulators(p),Engine::voiceTargets(p)};
                value = cv.process(p,&controls).cv;
                for (int sample=1; sample<64; ++sample) cv.process(p,&controls);
#else
                if (trigger) cv.noteOn();
                std::copy(p.begin(),p.end(),state.begin());
                value = cv.tick(state,tempo);
#endif
                output[index++] = value.modA;
                output[index++] = value.modB;
            }
        }
    }
    return output;
}
}

int main(int argc,char** argv) {
    try {
#ifdef GRAIN_CV_ORACLE
        require(argc == 2,"usage: GrainCvOracle <output reference file>");
        const auto expected = trace({});
        std::ofstream file(argv[1],std::ios::binary);
        require(bool(file.write(reinterpret_cast<const char*>(expected.data()),sizeof(expected))),"write Grain Relay CV reference");
        require(std::ranges::any_of(expected,[](float value) { return value != 0.f; }),"Grain Relay reference bank was loaded");
#else
        require(argc == 3,"usage: ImportedCvCheck <ImportedCv.grc> <reference file>");
        const auto actual = trace(argv[1]);
        Results expected;
        std::ifstream file(argv[2],std::ios::binary);
        require(bool(file.read(reinterpret_cast<char*>(expected.data()),sizeof(expected))) &&
                file.peek() == std::char_traits<char>::eof(),"read complete Grain Relay CV reference");
        for (std::size_t i=0; i<actual.size(); ++i) {
            if (std::bit_cast<std::uint32_t>(actual[i]) != std::bit_cast<std::uint32_t>(expected[i])) {
                std::cerr << "CV mismatch at " << i << " actual " << actual[i] << " expected " << expected[i] << '\n';
                return 1;
            }
        }
        rhythm::ImportedCv missing;
        require(!missing.prepare(48000.,std::filesystem::path(argv[1]).concat(L".missing")) && !missing.available(),
                "a missing curve bank cleanly disables the imported lane");
        std::cout << "PASS " << actual.size() << " bit-identical Grain Relay CV values at 44.1, 48 and 96 kHz.\n";
#endif
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
