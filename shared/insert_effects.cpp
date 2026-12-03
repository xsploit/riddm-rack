#include "insert_effects.h"

#include <windows.h>
#include <bit>
#include <fstream>
#include <utility>

namespace relay {
namespace {
bool on(const Parameters& p, Param id) { return p[id] >= .5f; }
int raw(const Parameters& p, Param id) { return static_cast<int>(std::round(p[id] * 127.f)); }
int signedRaw(const Parameters& p, Param id) {
    const float centered = p[id] * 2.f - 1.f;
    return static_cast<int>(std::round(centered * (centered >= 0.f ? 63.f : 64.f)));
}

constexpr std::array mClassEqOrders {mEq1Order,mEq2Order,mEq3Order,mEq4Order,mEq5Order};
constexpr std::array mixedReturnOrders {paramCount,roomOrder,sweeperDryOrder,
    mEq1Order,mEq2Order,mEq3Order,mEq4Order,mEq5Order};
constexpr float rackSilence = 1.e-8f;
bool hasRackAudio(const std::array<float,InsertEffects::blockSize>& channel) {
    return std::ranges::any_of(channel,[](float sample) { return std::abs(sample) > rackSilence; });
}
constexpr std::array chorusControls {
    std::array{chorusEnabled,chorusDelay,chorusFeedback,chorusRate,chorusDepth,chorusMode,chorusSync},
    std::array{chorus2Enabled,chorus2Delay,chorus2Feedback,chorus2Rate,chorus2Depth,chorus2Mode,chorus2Sync}
};

constexpr std::array theatrePresets {L"MM05",L"MM07",L"MM08"};

void prepareTheatreStartupOmission(rv7000_reference::TheatreRear& effect,
                                  const std::filesystem::path& directory) {
    constexpr std::size_t frames = 4608;
    std::array<float,2 * frames> taps;
    std::ifstream input(directory / L"Theatre-MM08-48000-Omitted.f32",std::ios::binary | std::ios::ate);
    if (!input || input.tellg() != static_cast<std::streamoff>(sizeof(taps))) return;
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(taps.data()),sizeof(taps)) ||
        !std::ranges::all_of(taps,[](float tap) { return std::isfinite(tap) && std::abs(tap) <= 1.f; })) return;
    const auto left = std::span(taps).first(frames);
    const auto right = std::span(taps).last(frames);
    const auto nonzero = [](float tap) { return tap != 0.f; };
    if (std::ranges::any_of(left.first(256),nonzero) || std::ranges::any_of(right.first(256),nonzero) ||
        std::ranges::none_of(taps,nonzero)) return;
    effect.prepareStartupOmission(left,right);
}

std::filesystem::path theatreDirectory() {
    HMODULE module = nullptr;
    std::array<wchar_t,32768> path {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<const wchar_t*>(&theatreDirectory),&module)) return {};
    const DWORD length = GetModuleFileNameW(module,path.data(),static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    return std::filesystem::path(path.data()).parent_path().parent_path() / L"Resources" / L"Theatre Rear";
}

bool prepareTheatre(rv7000_reference::TheatreRear& effect, const std::filesystem::path& directory,
                    int rate, std::size_t variant) {
    const auto name = std::wstring(L"Theatre-") + theatrePresets[variant] + L"-" + std::to_wstring(rate) + L".fir";
    std::ifstream input(directory / name,std::ios::binary | std::ios::ate);
    if (!input) return false;
    const auto length = input.tellg();
    input.seekg(0);
    std::array<char,4> signature {};
    std::array<std::uint32_t,4> layout {};
    if (!input.read(signature.data(),signature.size()) || signature != std::array {'T','R','I','R'} ||
        !input.read(reinterpret_cast<char*>(layout.data()),sizeof(layout))) return false;
    const auto [storedRate,partition,frames,phases] = layout;
    const auto expectedPartition = rate == 96000 ? 512u : 256u;
    if (storedRate != static_cast<unsigned>(rate) || partition != expectedPartition ||
        phases != (rate == 96000 ? 2u : 1u) || frames <= partition || frames > storedRate * 5 / 4) return false;
    const auto samples = static_cast<std::size_t>(2 * phases) * frames;
    if (length != static_cast<std::streamoff>(signature.size() + sizeof(layout) + samples * sizeof(float))) return false;
    std::vector<float> taps(samples);
    if (!input.read(reinterpret_cast<char*>(taps.data()),static_cast<std::streamsize>(samples * sizeof(float))) ||
        !std::ranges::all_of(taps,[](float value) { return std::isfinite(value) && std::abs(value) <= 1.f; }))
        return false;
    const auto response = [&](std::size_t plane) -> std::span<const float> {
        if (plane >= 2 * phases) return {};
        return {taps.data() + plane * frames, frames};
    };
    for (std::size_t plane = 0; plane < 2 * phases; ++plane)
        if (std::ranges::any_of(response(plane).first(partition),[](float value) { return value != 0.f; })) return false;
    if (std::ranges::all_of(taps,[](float value) { return value == 0.f; })) return false;
    effect.prepare(partition,response(0),response(1),127,response(2),response(3));
    if (rate == 48000 && variant == 2) prepareTheatreStartupOmission(effect,directory);
    return true;
}

void prepareEditableTheatre(rv7000_reference::TheatreRear& effect,
                            const std::filesystem::path& directory, int hostRate) {
    const bool doubleRate = hostRate == 96000;
    const int rate = doubleRate ? hostRate / 2 : hostRate;
    const auto name = L"Theatre-Neutral-" + std::to_wstring(rate) + L".fir";
    std::ifstream input(directory / name,std::ios::binary | std::ios::ate);
    if (!input) return;
    const auto bytes = input.tellg();
    input.seekg(0);
    std::array<char,4> signature {};
    std::array<int,4> fields {};
    if (!input.read(signature.data(),signature.size()) || signature != std::array {'T','R','N','E'} ||
        !input.read(reinterpret_cast<char*>(fields.data()),sizeof(fields))) return;
    const auto [storedRate,predelay,available,start] = fields;
    if (storedRate != rate || predelay != rate / 100 || available <= 0 ||
        available > rate * 5 / 4 || start < predelay || start >= predelay + available) return;
    const auto frames = static_cast<std::size_t>(predelay + available);
    if (frames > rv7000_reference::EditableTheatre::neutralFrameLimit) return;
    std::vector<rv7000_reference::Sample> neutral(frames);
    static_assert(sizeof(rv7000_reference::Sample) == 2 * sizeof(float));
    const auto payload = static_cast<std::streamsize>(neutral.size() * sizeof(neutral[0]));
    if (bytes != static_cast<std::streamoff>(signature.size() + sizeof(fields)) + payload ||
        !input.read(reinterpret_cast<char*>(neutral.data()),payload) ||
        !std::ranges::all_of(neutral,[](const auto& frame) {
            return std::abs(frame.left) <= 1.f && std::abs(frame.right) <= 1.f;
        }) ||
        std::ranges::all_of(neutral,[](const auto& frame) {
            return frame.left == 0.f && frame.right == 0.f;
        }) ||
        std::ranges::any_of(std::span(neutral).first(256),[](const auto& frame) {
            return frame.left != 0.f || frame.right != 0.f;
        })) return;
    effect.enableResponseEdits(std::move(neutral),{rate,predelay,available,start},hostRate);
}

void applyMaster(std::span<float,64> audio, float start, float end) {
    const float increment = (end - start) * .03125f;
    for (std::size_t i = 0; i < audio.size(); i += 2) {
        audio[i] *= start;
        audio[i+1] *= start;
        start += increment;
    }
}
} // namespace

void InsertEffects::prepare(double sampleRate, const std::filesystem::path& theatreAssets) {
    sampleRate_ = sampleRate;
    for (auto& filter : motionFilters_)
        for (auto& lane : filter) lane.prepare(sampleRate);
    phaser_.prepare(sampleRate_);
    body_.prepare(sampleRate_);
    imager_.prepare(sampleRate_);
    hall_.prepare(static_cast<int>(sampleRate_));
    delay_.prepare(sampleRate_);
    plate_.prepare(static_cast<unsigned>(sampleRate_),{});
    room_.prepare(static_cast<unsigned>(sampleRate_),{});
    theatreLoaded_ = {};
    if (sampleRate == 44100. || sampleRate == 48000. || sampleRate == 96000.) {
        const auto directory = theatreAssets.empty() ? theatreDirectory() : theatreAssets;
        if (!directory.empty()) {
            for (std::size_t i = 0; i < theatre_.size(); ++i)
                theatreLoaded_[i] = prepareTheatre(theatre_[i],directory,static_cast<int>(sampleRate),i);
            if (theatreLoaded_[1])
                prepareEditableTheatre(theatre_[1],directory,static_cast<int>(sampleRate));
        }
    }
    compressor_.prepare(static_cast<unsigned>(sampleRate_),{});
    ott_.prepare(sampleRate_);
    bv_.prepare(static_cast<int>(sampleRate_));
    vocoder_.prepare(static_cast<int>(sampleRate_));
    for (auto& channel : bvFft_)
        channel.prepare(static_cast<int>(sampleRate_));
    d11_.prepare(static_cast<int>(sampleRate_));
    comp01_.prepare(static_cast<int>(sampleRate_));
    sweeper_.prepare(static_cast<float>(sampleRate_));
    sweeperPhaser_.prepare(static_cast<float>(sampleRate_));
    sweeperModulation_.prepare(static_cast<float>(sampleRate_));
    echo_.prepare(static_cast<float>(sampleRate_), true);
    audiomatic_.prepare(static_cast<float>(sampleRate_));
    synchronousDelay_.prepare(static_cast<int>(sampleRate_));
    synchronousFilterVerb_.prepare(static_cast<int>(sampleRate_));
    for (auto& slot : mClassEq_)
        slot.filter.prepareRack(static_cast<unsigned>(sampleRate_));
    reset();
}

void InsertEffects::reset() {
    for (auto& filter : motionFilters_)
        for (auto& lane : filter) lane.reset();
    motionShaper_[0].reset();
    motionShaper_[1].reset();
    for (auto& chorus : chorus_)
        chorus.reset(static_cast<float>(sampleRate_));
    bv_.reset();
    vocoder_.reset();
    for (auto& channel : bvFft_)
        channel.reset();
    bvMode_ = BvMode::eq;
    bvVocoderStarted_ = false;
    bvPower_.reset();
    echo_.reset();
    audiomatic_.reset();
    sweeperWarmup_ = 0;
    sweeperGain_ = 0.f;
    sweeperVolume_ = 0.f;
    d11_.reset();
    comp01_.reset();
    quartet_.prepare(sampleRate_);
    sweeper_.reset();
    sweeperFlangerGate_.prepare(sampleRate_);
    sweeperFlangerRan_ = false;
    sweeperPhaser_.reset();
    sweeperModulation_.reset();
    sweeperPhaserGate_.prepare(sampleRate_);
    synchronousDelay_.reset();
    synchronousDelayActive_ = false;
    synchronousFilterVerb_.reset();
    synchronousFilterVerbActive_ = false;
    eq_.reset(static_cast<float>(sampleRate_));
    channelEqTransition_ = {};
    max_.prepare(static_cast<unsigned>(sampleRate_));
    mClassEqStartup_ = 5;
    for (auto& slot : mClassEq_) {
        slot.filter.resetRack();
        slot.polled = {};
        slot.transition = {};
        slot.active = true;
        slot.rackEnabled = false;
        slot.renderedAudio = false;
        slot.outputAwake = {true,true};
    }
    phaser_.resetRack();
    phaserTransition_ = {};
    phaserPolled_.reset();
    phaserSlice_ = 0;
    phaserColdEnabled_ = false;
    phaserSleeping_ = true;
    body_.reset();
    imager_.reset();
    hall_.reset();
    unison_.prepare(sampleRate_);
    delay_.reset();
    cut_ = {};
    cutBands_ = {};
    input_ = {};
    output_ = {};
    resetScreamDamageHistory();
    cutControls_ = {};
    damageGain_ = {};
    damageP1_ = {};
    damageP2_ = {};
    screamLevel_ = {};
    damageCoefficients_ = {};
    screamSelectedMode_ = 9;
    screamModeTransition_ = 0;
    rackControlSlice_ = 0;
    screamInitialPoll_ = true;
    screamPower_ = ScreamPower::bypass;
    screamSleeping_ = true;
    screamCheckTail_ = false;
    screamTailPeak_ = 0.f;
    screamTailHistory_ = 0.f;
    hallActive_ = false;
    plateInitialized_ = false;
    roomInitialized_ = false;
    theatrePlaying_ = -1;
    rackStarting_ = true;
    compressorActive_ = false;
    ott_.reset();
    mixedReturnGain_ = 0.f;
    bpm_ = 120.;
    echoRackTempo_ = {};
    beat_ = 0.;
}

void InsertEffects::processBlock(std::span<const Engine::Output, blockSize> instrument,
    std::span<Stereo, blockSize> output, const Parameters& p, double bpm, double beat,
    std::optional<rv7000_reference::TheatrePower> convolutionOutputPower, const PhaserTempoFrame* phaserTempo,
    const Parameters* rackSliceControls, RackCableReset cableReset,
    std::span<const float> vocoderModulator, std::span<const ExtraInsert> extraInserts) {
    bpm_ = std::isfinite(bpm) && bpm > 1. ? bpm : 120.;
    echoRackTempo_.advance(bpm);
    if (std::isfinite(beat)) beat_ = beat;
    modulationCv_ = instrument.front().cv;
    for (std::size_t i = 0; i < instrument.size(); ++i) {
        input_[0][i] = instrument[i].main.left;
        input_[1][i] = instrument[i].main.right;
    }
    const bool instrumentActive = std::ranges::any_of(instrument,[](const Engine::Output& frame) { return frame.mainActive; });
    std::optional<bool> referenceSignal;
    // A sound-source automation point can mix engines inside one rack slice.
    if (std::ranges::all_of(instrument,[](const Engine::Output& frame) { return frame.referenceSignal.has_value(); }))
        referenceSignal = std::ranges::any_of(instrument,[](const Engine::Output& frame) { return frame.referenceSignal.value_or(false); });
    render(p,instrumentActive,referenceSignal,convolutionOutputPower,phaserTempo,rackSliceControls,cableReset,
           vocoderModulator,extraInserts);
    rackStarting_ = false;
    rackControlSlice_ = (rackControlSlice_ + 1) & 7;
    for (std::size_t i = 0; i < instrument.size(); ++i) {
        const float sub = instrument[i].directSub;
        output[i] = {output_[0][i] + sub,output_[1][i] + sub};
    }
    beat_ += blockSize * bpm_ / (60. * sampleRate_);
}

void InsertEffects::ScreamControl::setTarget(float next, float scale, float response) {
    if (next != target) {
        target = next;
        retention = std::clamp(1.f - (std::abs(current - target) * response) / scale,.75f,.9999f);
    }
}

void InsertEffects::ScreamControl::tick(float scale) {
    if (current != target) {
        current = (1.f - retention) * target + retention * current;
        if (std::abs(current - target) < scale * 1.e-5f) current = target;
    }
}

void InsertEffects::resetScreamDamageHistory() {
    drive_ = {};
    tape_ = {};
    feedbackDamage_ = {};
    modulationDamage_ = {};
    warp_ = {};
    digital_ = {};
    resonant_ = {};
}

void InsertEffects::updateScreamDamage(const Parameters& p, bool modeChanged, float fs, float ratio) {
    // An unpatched native CV input still contributes the rack silence floor.
    const auto knob = [&](Param id) {
        return std::min(static_cast<float>(raw(p,id)) * (1.f / 127.f) + rackSilence,1.f);
    };
    damageGain_.setTarget(std::exp(knob(screamDamage) * 6.931469917297363f),2.f,.4f);
    const float n1 = knob(screamP1);
    const float n2 = knob(screamP2);
    const int mode = screamSelectedMode_;
    float p1 = n1, p2 = n2;
    switch (mode) {
        case 0: {
            const auto tone = overdriveControls(n1,n2,fs);
            p1 = tone[0];
            p2 = tone[1];
            break;
        }
        case 1: {
            const auto tone = distortionControls(n1,n2,fs);
            p1 = tone[0];
            p2 = tone[1];
            break;
        }
        case 2: {
            const auto tone = saturationControls(n1,n2,fs);
            p1 = tone[0];
            p2 = tone[1];
            break;
        }
        case 3: {
            const auto tone = tubeControls(n1,n2,fs);
            p1 = tone[0];
            p2 = tone[1];
            break;
        }
        case 4:
            p1 = std::min(2.f,(std::exp(n1 * 1.3860000371932983f) * .39500001072883606f) * ratio);
            damageCoefficients_ = screamDamageFilterCoefficients(p1);
            break;
        case 5:
            p1 = (n1 * 163.83999633789062f + 1.6383999586105347f) / ratio;
            p2 = (ratio * std::exp(n2 * 4.f)) * .004999999888241291f;
            break;
        case 6:
            p1 = .20000000298023224f - n1 * .1899999976158142f;
            p2 = (std::exp(n2 * 3.799999952316284f) * .00800000037997961f) * ratio;
            break;
        case 7:
            p1 = (n1 * .30000001192092896f + .01f) * ratio;
            p2 = -n2;
            break;
        case 8:
            p1 = std::exp(n1 * 11.f);
            p2 = (std::exp(n2 * 4.599999904632568f) * 327.67999267578125f) * ratio;
            if (p2 > 30000.f) p2 = 65536.f;
            break;
        case 9:
            p2 = (std::exp(n2 * 3.799999952316284f) * .00800000037997961f) * ratio;
            p1 = std::min(2.f,(std::exp(n1 * 2.299999952316284f) * .20000000298023224f) * ratio);
            damageCoefficients_ = screamDamageFilterCoefficients(p1);
            break;
        default:
            break;
    }

    if (modeChanged) {
        resetScreamDamageHistory();
        damageP1_.current = damageP1_.target = p1;
        damageP2_.current = damageP2_.target = p2;
    } else {
        damageP1_.setTarget(p1,2.f,.4f);
        damageP2_.setTarget(p2,2.f,.4f);
    }
}

std::optional<bool> InsertEffects::renderScream(const Parameters& p, std::optional<bool> upstreamActivity) {
    // Damage Type switches midway through ten control polls. The master stays
    // muted until the final poll. A sleeping device advances it only on polls.
    const bool controlPoll = rackControlSlice_ == screamPowerPoll;
    const bool initialPoll = screamInitialPoll_;
    const bool updateControls = initialPoll || controlPoll;
    const float fs = static_cast<float>(sampleRate_);
    const float ratio = std::min(44100.f / fs,3.f);
    const auto blendLane = [](Block& wet, const Block& dry, float target, float& mix) {
        // The device shares the mix state between lanes and steps once per pair of samples.
        const float step = ((.9f * mix + .1f * target) - mix) * (2.f / blockSize);
        float dryGain = 1.f - mix;
        for (std::size_t i = 0; i < wet.size(); i += 2) {
            wet[i] = wet[i] * mix + dry[i] * dryGain;
            wet[i+1] = wet[i+1] * mix + dry[i+1] * dryGain;
            mix += step;
            dryGain -= step;
        }
    };
    const auto advanceCut = [&](bool initialise) {
        constexpr std::array frequencies {.017999999225139618f,.14000000059604645f,1.399999976158142f};
        for (std::size_t i = 0; i < cutControls_.size(); ++i) {
            auto& control = cutControls_[i];
            const float previousControl = control.current;
            control.tick(2.f);
            const float previousGain = cutBands_[i].gain;
            if (initialise || control.current != previousControl)
                cutBands_[i] = cutBand(frequencies[i] * ratio,control.current);
            cutBands_[i].previousGain = previousGain;
        }
    };
    if (updateControls) {
        const auto power = static_cast<ScreamPower>(choice(p,screamEnabled));
        if (power != screamPower_) {
            resetScreamDamageHistory();
            cut_ = {};
            body_.clearHistory();
            screamTailHistory_ = 0.f;
            screamTailPeak_ = 0.f;
            screamPower_ = power;
        }
        screamDamageTarget_ = on(p,screamDamageOn) ? 1.f : 0.f;
        screamCutTarget_ = on(p,screamCut) ? 1.f : 0.f;
        const ScreamBodyControls bodyControls {raw(p,screamRes),raw(p,screamScale),raw(p,screamAuto),
            choice(p,screamBodyType),on(p,screamBody)};
        if (initialPoll) body_.loadControls(bodyControls);
        else body_.configure(bodyControls);
        constexpr std::array cutKnobs {screamLow,screamMid,screamHigh};
        for (std::size_t i = 0; i < cutKnobs.size(); ++i) {
            const float logGain = static_cast<float>(signedRaw(p,cutKnobs[i])) * screamCutLogGainStep;
            cutControls_[i].setTarget(std::exp(logGain) - 1.f,2.f,.4f);
        }
        screamInitialPoll_ = false;
        const int requested = choice(p,screamType);
        if (requested != screamSelectedMode_ && screamModeTransition_ == 0)
            screamModeTransition_ = 10;
        const bool modeChanged = screamModeTransition_ > 0 && --screamModeTransition_ == 5;
        if (modeChanged) screamSelectedMode_ = requested;
        updateScreamDamage(p,modeChanged,fs,ratio);
        const float m = static_cast<float>(raw(p,screamMaster));
        const float level = ((m * m) * (m * 4.881899258180056e-7f)) * 2.f + 1.e-8f;
        screamLevel_.setTarget(screamModeTransition_ > 0 ? 0.f : level,1.f,2.f);
        if (screamSleeping_) {
            screamDamageMix_ = screamDamageTarget_;
            screamCutMix_ = screamCutTarget_;
            damageGain_.tick(2.f);
            damageP1_.tick(2.f);
            damageP2_.tick(2.f);
            screamLevel_.tick(1.f);
            advanceCut(initialPoll);
            body_.advanceControls();
        }
    }

    // Audio at or below the rack's denormal bias can leave the device asleep.
    constexpr float silence = 1.e-8f;
    const auto hasSignal = [](const Block& channel) {
        return std::ranges::any_of(channel,[](float sample) { return std::abs(sample) > silence; });
    };
    const bool live = upstreamActivity ? *upstreamActivity : hasSignal(input_[0]) || hasSignal(input_[1]);
    if (!screamSleeping_) screamCheckTail_ = !live;
    if (live) {
        screamSleeping_ = false;
        screamTailPeak_ = .1f;
    }
    // Bypass still follows input activity. The damage ramp pauses if the
    // input woke the device while bypassed and resumes when enabled.
    if (screamPower_ == ScreamPower::bypass) return upstreamActivity;
    if (screamPower_ == ScreamPower::off) {
        for (auto& side : input_) side.fill(silence);
        return false;
    }
    if (screamSleeping_) {
        for (auto& side : input_) side.fill(0.f);
        return false;
    }
    // The rack supplies the silence buffer only when the connected port is idle.
    if (upstreamActivity && !live)
        for (auto& side : input_) side.fill(silence);

    const auto dry = input_;
    const int mode = screamSelectedMode_;
    auto c = damageCoefficients_;
    c.driveStart = damageGain_.current;
    damageGain_.tick(2.f);
    damageP1_.tick(2.f);
    damageP2_.tick(2.f);
    c.driveEnd = damageGain_.current;
    if (screamDamageTarget_ + screamDamageMix_ > .01f) {
        auto drive = screamDriveCoefficients(fs);
        if (mode == 2) configureSaturationDamping(drive,damageP1_.target);
        drive.driveStart = c.driveStart;
        drive.driveEnd = c.driveEnd;
        drive.p1 = damageP1_.current;
        drive.p2 = damageP2_.current;
        c.envelopeAmount = drive.p2;
        for (int side = 0; side < 2; ++side) {
            const float enableSum = screamDamageTarget_ + screamDamageMix_;
            if (enableSum <= .01f) break;
            auto& block = input_[side];
            switch (mode) {
                case 0: drive_[side].processOverdrive(block,drive); break;
                case 1: drive_[side].processDistortion(block,drive); break;
                case 2: drive_[side].processSaturation(block,drive); break;
                case 3: drive_[side].processTube(block,drive); break;
                case 4: tape_[side].process(block,c); break;
                case 5: feedbackDamage_[side].process(block,c,drive.p1,drive.p2,ratio); break;
                case 6: modulationDamage_[side].process(block,c,drive.p1,drive.p2); break;
                case 7: warp_[side].process(block,c,drive.p1,drive.p2,ratio); break;
                case 8: digital_[side].process(block,c,drive.p1,drive.p2,ratio); break;
                case 9: resonant_[side].process(block,c,drive.p2,ratio); break;
                default: break;
            }
            if (enableSum < 1.99f)
                blendLane(block,dry[side],screamDamageTarget_,screamDamageMix_);
        }
    }

    if (screamCutTarget_ + screamCutMix_ > .01f) {
        advanceCut(false);
        for (int side = 0; side < 2; ++side) {
            auto& block = input_[side];
            const float enableSum = screamCutTarget_ + screamCutMix_;
            if (enableSum > 1.99f) {
                cut_[side].process(block,cutBands_);
            } else if (enableSum > .01f) {
                const auto unfiltered = block;
                cut_[side].process(block,cutBands_);
                blendLane(block,unfiltered,screamCutTarget_,screamCutMix_);
            }
        }
    }

    body_.processBlock(dry[0],dry[1],input_[0],input_[1]);
    if (screamCheckTail_) {
        // The pre-master tail detector shares one history across the two channels.
        for (const auto& side : input_) {
            for (float sample : side) {
                const float next = .001f * screamTailHistory_ + sample;
                screamTailPeak_ = std::max(std::abs(next - screamTailHistory_),screamTailPeak_);
                screamTailHistory_ = next;
            }
            screamTailPeak_ *= .5f;
            if (screamTailPeak_ < .0001f) screamSleeping_ = true;
        }
    }
    const float start = screamLevel_.current;
    screamLevel_.tick(1.f);
    for (auto& side : input_) applyMaster(side,start,screamLevel_.current);
    return true;
}

std::optional<bool> InsertEffects::renderPlate(const Parameters& p, std::optional<bool> upstreamActivity) {
    using Power = rv7000_reference::PlateEffect::Power;
    constexpr std::array modes {Power::bypass,Power::on,Power::off};
    const Power power = modes[choice(p,rvPlateMode)];
    if (power == Power::bypass && (!on(p,soundSource) || !plateInitialized_))
        return std::nullopt;
    const rv7000_reference::PlateEffect::Settings settings {
        .mix = raw(p,rvPlateMix),
        .decay = raw(p,rvPlateDecay),
        .highDamp = raw(p,rvPlateDamp),
        .highEq = signedRaw(p,rvPlateHighEq),
        .lowDamp = raw(p,rvPlateLowDamp),
        .predelay = raw(p,rvPlatePredelay),
        .gateOn = on(p,rvPlateGate),
        .eqOn = on(p,rvPlateEq),
        .gateThreshold = raw(p,rvPlateGateThreshold),
        .gateDecayMod = raw(p,rvPlateGateDecay),
        .gateExternal = on(p,rvPlateGateExternal),
        .gateHighPass = raw(p,rvPlateGateHighPass),
        .gateAttack = raw(p,rvPlateGateAttack),
        .gateHold = raw(p,rvPlateGateHold),
        .gateRelease = raw(p,rvPlateGateRelease),
        .eqLowGain = signedRaw(p,rvPlateEqLowGain),
        .eqLowFrequency = raw(p,rvPlateEqLowFreq),
        .eqParamGain = signedRaw(p,rvPlateEqParamGain),
        .eqParamFrequency = raw(p,rvPlateEqParamFreq),
        .eqParamQ = raw(p,rvPlateEqParamQ),
    };
    if (!plateInitialized_) {
        plate_.resetRack(settings);
        plateInitialized_ = true;
    }
    const bool silent = upstreamActivity ? !*upstreamActivity : !hasRackAudio(input_[0]) && !hasRackAudio(input_[1]);
    const bool active = plate_.processRackBlock(settings,power,silent,input_[0].data(),input_[1].data(),
                                               input_[0].data(),input_[1].data());
    return power == Power::on ? std::optional{active} : std::nullopt;
}

bool InsertEffects::renderRoom(const Parameters& p, std::optional<bool> inputActivity) {
    using Room = rv7000_reference::Room;
    const auto power = static_cast<Room::Power>(choice(p,roomMode));
    if (power == Room::Power::bypass &&
        (!on(p,soundSource) || (!roomInitialized_ && p[roomOrder] == specs[roomOrder].initial)))
        return std::ranges::any_of(input_,hasRackAudio);
    const Room::Settings settings {
        raw(p,roomMix),raw(p,roomDecay),raw(p,roomDamp),signedRaw(p,roomHighEq),
        raw(p,roomSize),raw(p,roomDiffusion),choice(p,roomShape),raw(p,roomErToLate),
        raw(p,roomErLevel),raw(p,roomPredelay),raw(p,roomModAmount)
    };
    if (!roomInitialized_) {
        room_.resetRack(settings);
        roomInitialized_ = true;
    }
    const bool silent = inputActivity ? !*inputActivity : !std::ranges::any_of(input_,hasRackAudio);
    return room_.processRackBlock(input_[0],input_[1],settings,power,silent);
}

void InsertEffects::renderConvolution(const Parameters& p, std::optional<rv7000_reference::TheatrePower> outputPower,
                                     std::optional<bool> upstreamActivity) {
    using rv7000_reference::TheatrePower;
    const auto mode = static_cast<TheatrePower>(choice(p,convolutionMode));
    const int variant = choice(p,convolutionVariant);
    auto& effect = theatre_[variant];
    if (!theatreLoaded_[variant] || (mode != TheatrePower::on && !effect.hasResponseEdits())) {
        theatrePlaying_ = -1;
        if (mode == TheatrePower::off) input_ = {};
        return;
    }

    const int wet = raw(p,convolutionMix);
    const int previous = theatrePlaying_;
    const bool blend = previous >= 0 && previous != variant && mode != TheatrePower::off;
    StereoBlock outgoing;
    if (previous != variant) {
        theatreUsesRackClock_ = rackStarting_ && on(p,soundSource);
        if (theatreUsesRackClock_)
            effect.resetRack(wet,mode,static_cast<float>(sampleRate_));
        else
            effect.reset(wet,mode);
        theatrePlaying_ = variant;
        if (blend) {
            auto& tail = theatre_[previous];
            tail.process(input_[0],input_[1],outgoing[0],outgoing[1]);
        }
    }
    const bool fixedMixPoll = !on(p,soundSource) || rackControlSlice_ == 3;
    effect.configure(wet,fixedMixPoll);
    effect.configurePower(theatreUsesRackClock_ ? mode : outputPower.value_or(mode));
    effect.configureResponse(raw(p,convolutionDecay),signedRaw(p,convolutionHighEq));
    const bool inputActive = !theatreUsesRackClock_ || !effect.hasResponseEdits() ||
        (upstreamActivity ? *upstreamActivity : std::ranges::any_of(input_,hasRackAudio));
    effect.process(input_[0],input_[1],input_[0],input_[1],inputActive);
    if (blend) {
        for (std::size_t channel = 0; channel < input_.size(); ++channel)
            for (int frame = 0; frame < blockSize; ++frame) {
                const float weight = static_cast<float>(frame) / (blockSize - 1);
                input_[channel][frame] = outgoing[channel][frame] * (1.f - weight) + input_[channel][frame] * weight;
            }
    }
}

std::optional<bool> InsertEffects::renderBv512(const Parameters& p, std::array<bool, 2> inputActive,
                                              std::optional<bool> plateActivity, bool knownActivity,
                                              std::optional<std::array<bool, 2>>& fftOutputActivity,
                                              std::span<const float> vocoderModulator) {
    // Recall applies the saved state on the first slice. Live edits are
    // sampled once per eight slices by the BV512 device.
    if (!bvPower_ || rackControlSlice_ == bv512PowerPoll) {
        const auto previousPower = bvPower_;
        const bool previousFft = bvUseFft_;
        bvPower_ = bv512Mode(p[bvEnabled]);
        bvMix_ = raw(p,bvMix);
        bvBands_ = choice(p,bvBands);
        bvUseFft_ = on(p,bvFft);
        bvUseVocoder_ = on(p,bvVocoder);
        if (previousPower && *previousPower != *bvPower_) {
            for (auto& channel : bvFft_) channel.reset();
        } else if (previousFft && !bvUseFft_) {
            // Reason pauses the FFT rings in time-domain mode. Switching
            // band formats clears the envelope while retaining overlap audio.
            bvFft_[0].clearBandEnvelope();
        }
    }
    const int mode = *bvPower_;
    const bool vocoding = mode == 1 && bvUseVocoder_;
    const bool fft = mode == 1 && bvUseFft_;
    const auto selected = fft ? (vocoding ? BvMode::fftVocoder : BvMode::fftEq)
                              : (vocoding ? BvMode::vocoder : BvMode::eq);
    if (selected != bvMode_) {
        switch (selected) {
            case BvMode::eq: bv_.reset(); break;
            case BvMode::vocoder: vocoder_.reset(); break;
            case BvMode::fftEq:
            case BvMode::fftVocoder: break;
        }
        bvMode_ = selected;
        bvVocoderStarted_ = false;
    }

    const int bands = bvBands_;
    const int shift = signedRaw(p,bvShift);
    std::optional<StereoBlock> dryCarrier;
    if (vocoding && vocoderModulator.size() == blockSize) {
        dryCarrier = input_;
        // A mixer sidechain is a modulator, while the stereo rack signal supplies the carrier.
        for (std::size_t n = 0; n < input_[0].size(); ++n) {
            input_[0][n] = .5f * (input_[0][n] + input_[1][n]);
            input_[1][n] = vocoderModulator[n];
        }
        inputActive = {hasRackAudio(input_[0]),hasRackAudio(input_[1])};
        plateActivity.reset();
    }
    if (fft || vocoding) {
        grainrelay::Bv512VocoderReference::Controls controls {raw(p,bvEmphasis),shift,
            raw(p,bvAttack),raw(p,bvDecay),on(p,bvFreeze),dryCarrier ? 127 : bvMix_};
        controls.bands = bands;
        for (std::size_t b = 0; b < controls.levels.size(); ++b)
            controls.levels[b] = raw(p,static_cast<Param>(bvBand01+b));
        const auto fftInput = plateActivity ? std::array{*plateActivity,*plateActivity} : inputActive;
        const bool trackFftOutput = knownActivity || plateActivity.has_value();
        if (selected == BvMode::fftEq) {
            static constexpr Block silence {};
            std::array<bool, 2> active {};
            for (std::size_t channel = 0; channel < input_.size(); ++channel) {
                bvFft_[channel].configure(controls,true);
                bvFft_[channel].analyzeBlock(silence);
                active[channel] = bvFft_[channel].renderBlock(input_[channel],silence,{},fftInput[channel]);
            }
            if (trackFftOutput) fftOutputActivity = active;
            return std::nullopt;
        }
        const auto connectBands = [&](const auto& outputs, int ports) {
            grainrelay::Bv512VocoderReference::BandCvInput bandCv;
            for (int port = 0; port < ports; ++port) {
                const auto source = choice(p,static_cast<Param>(bvCvInput01 + port));
                if (source == 0) continue;
                bandCv.connected |= 1u << port;
                bandCv.values[port] = outputs[source - 1];
            }
            return bandCv;
        };
        if (fft) {
            auto& effect = bvFft_[0];
            effect.configure(controls);
            effect.analyzeBlock(input_[1],fftInput[1],
                                !fftInput[1] && vocoder_.analysisHasEnergy(grainrelay::Bv512FftReference::idleThreshold));
            const auto bandCv = connectBands(effect.bandCvOutputs(),16);
            const bool active = effect.renderBlock(input_[0],input_[1],bandCv,fftInput[0]);
            if (trackFftOutput) fftOutputActivity = std::array{active,active && on(p,bvCenter)};
        } else if (bvVocoderStarted_ || plateActivity.value_or(true)) {
            vocoder_.configure(controls);
            vocoder_.analyzeBlock(input_[1]);
            const auto bandCv = connectBands(vocoder_.bandCvOutputs(),std::min(4 << bands,16));
            vocoder_.renderBlock(input_[0],input_[1],bandCv);
            bvVocoderStarted_ = true;
        } else {
            // Both connected Plate buses are idle before the vocoder first wakes.
            input_[0].fill(rackSilence);
        }
        if (on(p,bvCenter)) input_[1] = input_[0];
        else input_[1].fill(0.f);
        if (dryCarrier) {
            const float mix = static_cast<float>(bvMix_) / 127.f;
            for (std::size_t lane = 0; lane < input_.size(); ++lane)
                for (std::size_t n = 0; n < input_[lane].size(); ++n)
                    input_[lane][n] = std::lerp((*dryCarrier)[lane][n],input_[lane][n],mix);
        }
        return std::nullopt;
    }
    grainrelay::Bv512EqReference::Controls controls {mode,bands,shift};
    for (std::size_t b = 0; b < controls.levels.size(); ++b)
        controls.levels[b] = raw(p,static_cast<Param>(bvBand01+b));
    // The time-domain EQ still reads band CV, but its own outputs publish zero.
    for (int port = 0; port < std::min(4 << bands,16); ++port)
        if (choice(p,static_cast<Param>(bvCvInput01 + port)) != 0)
            controls.mutedCvPorts |= 1u << port;
    bv_.configure(controls);
    return bv_.processRackBlock(input_[0],input_[1],inputActive);
}

void InsertEffects::renderQuartet(const Parameters& p, std::optional<bool> upstreamActivity) {
    const int mode = choice(p,quartetMode);
    if (mode != 1) {
        quartet_.deactivate();
        if (mode == 2) input_ = {};
        return;
    }
    // Resolve the connected source's idle descriptor before processing Chorus history.
    if (!upstreamActivity.value_or(true))
        for (auto& lane : input_) lane.fill(rackSilence);
    quartet_.process(input_[0],input_[1],{p[quartetDelay],p[quartetDepth],p[quartetRate],p[quartetFeedback],
        p[quartetWidth],p[quartetMix],on(p,quartetStereo)});
}

std::optional<bool> InsertEffects::renderEcho(const Parameters& p, std::optional<bool> upstreamActivity) {
    constexpr std::array modes{2, 1, 0};
    const std::array cv {0.f,modulationCv_.modA,modulationCv_.modB,modulationCv_.filterEnvelope};
    using Drive = grainrelay::EchoGentleReference::Drive;
    using InputMode = grainrelay::EchoGentleReference::InputMode;
    const auto driveChoice = choice(p,echoDriveType);
    const auto legacyDrive = on(p,echoTubeDrive) ? Drive::tube : Drive::limiter;
    const grainrelay::EchoGentleReference::Controls controls {
        .enabled = modes[choice(p,echoMode)],
        .wet = raw(p,echoWet),
        .delayTime = raw(p,echoTime),
        .rightTimeOffset = raw(p,echoRightTime) - 64,
        .sync = on(p,echoSync),
        .keepPitch = on(p,echoKeepPitch),
        .pingPong = on(p,echoPingPong),
        .pingPongPan = raw(p,echoPingPongPan) - 64,
        .tempo = echoRackTempo_.bpm(),
        .feedback = raw(p,echoFeedback),
        .rightFeedbackOffset = raw(p,echoRightFeedback) - 64,
        .diffuse = on(p,echoDiffuse),
        .diffuseSpread = raw(p,echoDiffuseSpread),
        .diffuseAmount = raw(p,echoDiffuseAmount),
        .drive = raw(p,echoDrive),
        .driveType = driveChoice == 0 ? legacyDrive : static_cast<Drive>(driveChoice - 1),
        .filter = on(p,echoFilter),
        .frequency = raw(p,echoFrequency),
        .resonance = raw(p,echoResonance),
        .ducking = raw(p,echoDucking),
        .envelope = raw(p,echoEnvelope) - 64,
        .wobble = raw(p,echoWobble),
        .lfoRate = raw(p,echoLfoRate),
        .lfoAmount = raw(p,echoLfoAmount),
        .filterCv = cv[choice(p,echoFilterCvSource)],
        .filterCvTrim = raw(p,echoFilterCvAmount),
        .timeCv = cv[choice(p,echoDelayCvSource)],
        .timeCvTrim = raw(p,echoDelayCvAmount),
        .inputMode = static_cast<InputMode>(choice(p,echoInputMode)),
        .trigger = on(p,echoTrigger),
        .triggerCv = cv[choice(p,echoTriggerCvSource)],
        .roll = raw(p,echoRoll),
        .rollCv = cv[choice(p,echoRollCvSource)]
    };
    if (upstreamActivity && !*upstreamActivity && controls.enabled == modes[0])
        for (auto& side : input_) side.fill(rackSilence);
    const auto output = echo_.process(input_[0],input_[1],controls,upstreamActivity.has_value());
    if (output && !*output)
        for (auto& side : input_) side.fill(rackSilence);
    return output;
}

std::array<bool,2> InsertEffects::renderSweeper(const Parameters& p, bool mixedReturn) {
    const bool contiguous = std::exchange(sweeperFlangerRan_,false);
    if (!on(p,sweeperDryOn)) {
        const bool active = std::ranges::any_of(input_,hasRackAudio);
        return {active,active};
    }
    const int mode = choice(p,sweeperFlanger);
    const auto cv = [&] {
        const std::array sources {0.f,modulationCv_.modA,modulationCv_.modB,modulationCv_.filterEnvelope};
        return sources[choice(p,sweeperFreqCvSource)];
    };
    if (mode == 2) {
        const grainrelay::SweeperFlangerReference::Controls settings {
            p[sweeperFreq],p[sweeperFreqCv],p[sweeperSpread],p[sweeperFeedback],p[sweeperWet],
            p[sweeperDryVolume],on(p,sweeperPolarity),on(p,sweeperMuteDry),on(p,sweeperStereo)
        };
        sweeperFlangerGate_.process(input_[0],input_[1],[&] {
            sweeper_.processActive(input_[0],input_[1],settings,cv(),!contiguous);
            sweeperFlangerRan_ = true;
        });
        std::array<bool,2> active {};
        for (std::size_t channel = 0; channel < input_.size(); ++channel) {
            active[channel] = sweeperFlangerRan_ && sweeperFlangerGate_.laneActive(channel);
            if (!active[channel] && mixedReturn) input_[channel].fill(rackSilence);
        }
        return active;
    }
    if (mode == 1) {
        std::array<std::uint32_t,5> curve {};
        for (std::size_t i = 0; i < curve.size(); ++i)
            curve[i] = std::min(0xFFFFFFu,static_cast<unsigned>(p[sweeperCurvePoint1 + i] * 16777216.f));
        if (curve != sweeperCurve_) {
            sweeperCurve_ = curve;
            std::array<std::uint8_t,15> bytes {};
            for (std::size_t i = 0; i < curve.size(); ++i) {
                bytes[3*i] = static_cast<std::uint8_t>(curve[i] >> 16);
                bytes[3*i + 1] = static_cast<std::uint8_t>(curve[i] >> 8);
                bytes[3*i + 2] = static_cast<std::uint8_t>(curve[i]);
            }
            sweeperModulation_.setCurve(bytes);
        }
        grainrelay::SweeperPhaserControls::Knobs knobs;
        knobs.frequency = p[sweeperFreq];
        knobs.frequencyCvAmount = p[sweeperFreqCv];
        knobs.spread = p[sweeperSpread];
        knobs.bandwidth = p[sweeperBandwidth];
        knobs.feedback = p[sweeperFeedback];
        knobs.stages = choice(p,sweeperPhaserStages);
        knobs.muteDry = on(p,sweeperMuteDry);
        knobs.invert = on(p,sweeperPolarity);
        knobs.independentStereo = on(p,sweeperStereo);
        knobs.wet = p[sweeperWet];
        knobs.volume = p[sweeperDryVolume];
        knobs.lfoWave = choice(p,sweeperLfoWave);
        knobs.lfoRate = p[sweeperLfoRate];
        knobs.lfoFrequencyDepth = p[sweeperLfoDepth];
        knobs.envelopeRate = p[sweeperEnvelopeRate];
        knobs.envelopeFrequencyDepth = p[sweeperEnvelopeDepth];
        sweeperPhaserGate_.process(input_[0],input_[1],[&] {
            sweeperPhaser_.processActive(input_[0],input_[1],sweeperModulation_.advanceActive(knobs,{cv()}));
        });
        const bool active = std::ranges::any_of(input_,hasRackAudio);
        return {active,active};
    }
    if (sweeperWarmup_ < 16) {
        ++sweeperWarmup_;
        input_ = {};
        return {};
    }
    const float volume = p[sweeperDryVolume];
    const float twice = volume + volume;
    const float increment = volume == sweeperVolume_ ? 0.f : (twice * twice - sweeperGain_) / blockSize;
    for (int i = 0; i < blockSize; ++i) {
        input_[0][i] *= sweeperGain_;
        input_[1][i] *= sweeperGain_;
        sweeperGain_ += increment;
    }
    sweeperVolume_ = volume;
    return {true,true};
}

void InsertEffects::renderMixedReturn(const std::array<bool,2>& active) {
    constexpr float target = std::bit_cast<float>(0x3f80000bu);
    if (!active[0] && !active[1]) {
        for (auto& lane : input_) lane.fill(rackSilence);
        mixedReturnGain_ = target;
        return;
    }

    const float increment = (target - mixedReturnGain_) * (1.f / 64.f);
    for (int sample = 0; sample < blockSize; sample += 2) {
        for (std::size_t channel = 0; channel < input_.size(); ++channel) {
            for (int frame = sample; frame < sample + 2; ++frame) {
                float& value = input_[channel][frame];
                value = active[channel] ? (rackSilence + value) * mixedReturnGain_ : rackSilence;
            }
        }
        mixedReturnGain_ += increment;
    }
}

void InsertEffects::renderCompressor(const Parameters& p) {
    const int mode = choice(p,mCompMode);
    if (mode != 1) {
        compressorActive_ = false;
        if (mode == 2)
            input_ = {};
        return;
    }
    if (!compressorActive_) {
        compressor_.reset();
        compressorActive_ = true;
    }
    compressor_.configure({raw(p,mCompInput),raw(p,mCompThreshold),on(p,mCompKnee),
        raw(p,mCompRatio),on(p,mCompSolo),raw(p,mCompAttack),raw(p,mCompRelease),on(p,mCompAdapt),
        raw(p,mCompOutput)});
    compressor_.processBlock(input_[0].data(),input_[1].data(),input_[0].data(),input_[1].data());
}

template<class Controls, class LargeChange, class Render>
void InsertEffects::runFilter(FilterTransition<Controls>& transition, const Controls& desired,
                              LargeChange isLargeChange, Render render) {
    const int half = blockSize * static_cast<int>(std::ceil(.004 * sampleRate_ / blockSize));
    auto& [applied,remaining,initialized] = transition;
    if (remaining == 0) {
        if (initialized && isLargeChange(applied,desired))
            remaining = 2 * half;
        else
            applied = desired;
    }
    initialized = true;
    if (remaining == 0) {
        render(applied,false,input_);
        return;
    }

    // Fade to dry before replacing the state. Ordinary parameter moves use the native ramps.
    const bool switchNow = remaining == half;
    if (switchNow)
        applied = desired;
    output_ = input_;
    render(applied,switchNow,output_);
    for (int frame = 0; frame < blockSize; ++frame, --remaining) {
        const int wetFrames = remaining > half ? remaining - half - 1 : half - remaining;
        const float wet = static_cast<float>(wetFrames) / (half - 1);
        for (std::size_t channel = 0; channel < input_.size(); ++channel)
            input_[channel][frame] = std::lerp(input_[channel][frame],output_[channel][frame],wet);
    }
}

bool InsertEffects::renderAudiomatic(const Parameters& p) {
    using Audiomatic = grainrelay::AudiomaticReference;
    constexpr std::array powers {Audiomatic::Power::bypass, Audiomatic::Power::on, Audiomatic::Power::off};
    return audiomatic_.render(input_, {choice(p,audiomaticMode) == 0 ? Audiomatic::Mode::tape : Audiomatic::Mode::hiFi,
                    p[audiomaticTransform],p[audiomaticInput],p[audiomaticOutput],p[audiomaticMix]},
                    powers[choice(p,audiomaticPower)]);
}

void InsertEffects::renderSynchronousDelay(const Parameters& p) {
    if (!on(p,synchronousDelayEnabled)) {
        synchronousDelayActive_ = false;
        return;
    }
    if (!synchronousDelayActive_) {
        synchronousDelay_.reset();
        synchronousDelayActive_ = true;
    }
    grainrelay::SynchronousDelayReference::Controls controls;
    controls.tempo = static_cast<float>(bpm_);
    controls.amount = p[synchronousDelayAmount];
    controls.feedback = p[synchronousDelayFeedback];
    controls.division = choice(p,synchronousDelayDivision);
    controls.masterLevel = p[synchronousDelayMaster];
    synchronousDelay_.configure(controls);
    for (int frame = 0; frame < blockSize; ++frame)
        synchronousDelay_.process(input_[0][frame],input_[1][frame]);
}

void InsertEffects::renderSynchronousFilterVerb(const Parameters& p, std::optional<std::int64_t> rackTick) {
    if (!on(p,synchronousFilterVerbEnabled)) {
        synchronousFilterVerbActive_ = false;
        return;
    }
    if (!synchronousFilterVerbActive_) {
        synchronousFilterVerb_.reset();
        synchronousFilterVerbActive_ = true;
    }
    grainrelay::SynchronousFilterVerbReference::Controls controls;
    controls.dryWet = p[synchronousFilterVerbMix];
    controls.amount = p[synchronousFilterVerbAmount];
    controls.decay = p[synchronousFilterVerbDecay];
    for (std::size_t point = 0; point < controls.resonanceCurve.size(); ++point) {
        const auto id = static_cast<Param>(synchronousResonanceStep01 + point);
        controls.resonanceCurve[point] = static_cast<std::uint8_t>(choice(p,id));
    }
    const auto ticks = rackTick.value_or(static_cast<std::int64_t>(std::floor(std::fmod(beat_,8.) * 15360.)));
    synchronousFilterVerb_.processRackBlock(input_[0],input_[1],controls,ticks,rackSilence);
}

std::array<bool,2> InsertEffects::MClassEqSlot::trackActivity(const std::array<bool,2>& inputActive) {
    std::array<bool,2> outputActive {};
    for (std::size_t channel = 0; channel < outputActive.size(); ++channel) {
        outputActive[channel] = inputActive[channel] || outputAwake[channel];
        outputAwake[channel] = inputActive[channel] || (outputActive[channel] && !filter.tailQuiet(channel));
    }
    return outputActive;
}

std::array<bool,2> InsertEffects::renderPhaser(const Parameters& p, const PhaserTempoFrame* tempo,
                                              const std::optional<std::array<bool,2>>& upstreamActivity) {
    const bool enabled = phaserPolled_ ? phaserPolled_->enabled : on(p,phaserEnabled);
    const bool splitMono = on(p,phaserMonoInput) && (enabled || on(p,soundSource));
    if (splitMono)
        input_[1] = input_[0];
    std::array outputActive {hasRackAudio(input_[0]),hasRackAudio(input_[1])};
    const bool inputActive = enabled && upstreamActivity
        ? (*upstreamActivity)[0] || (!splitMono && (*upstreamActivity)[1])
        : outputActive[0] || outputActive[1];
    if (inputActive) phaserSleeping_ = false;
    const auto render = [&](const PhaserControls& controls, bool restart, StereoBlock& block) {
        phaser_.configure(controls);
        if (restart) phaser_.restartAudioAtTarget();
        if (splitMono)
            phaser_.processSplitMono(block[0],block[0],block[1],bpm_,beat_,tempo);
        else
            phaser_.processBlock(block[0],block[1],block[0],block[1],bpm_,beat_,tempo);
    };
    if (!phaserPolled_) {
        // A bypassed insert preserves the dry route while the rack powers up.
        if (phaserSlice_ == 0)
            phaserColdEnabled_ = on(p,phaserEnabled);
        phaser_.advanceWithoutAudio(bpm_,beat_);
        if (phaserColdEnabled_) {
            input_ = {};
            outputActive = {};
        }
    } else if (!phaserPolled_->enabled) {
        phaserTransition_ = {};
        render(*phaserPolled_,false,input_);
    } else if (phaserSleeping_) {
        phaser_.configure(*phaserPolled_);
        phaser_.advanceWithoutAudio(bpm_,beat_,tempo);
        input_ = {};
        outputActive = {};
    } else {
        if (!inputActive)
            for (auto& side : input_) side.fill(rackSilence);
        const bool factory = on(p,soundSource);
        runFilter(phaserTransition_,*phaserPolled_,[factory](const auto& from, const auto& to) {
            // The rack phaser keeps its filter history during even the largest Frequency moves.
            return (!factory && std::abs(from.frequency - to.frequency) >= 32) ||
                   std::abs(from.width - to.width) >= 48 ||
                   std::abs(from.split - to.split) >= 48;
        },render);
        if (phaserSlice_ == 4 && !inputActive && phaser_.tailQuiet()) phaserSleeping_ = true;
        outputActive = {true,true};
    }

    // The native rack reads PH-90 controls after rendering selector 4 of 8.
    if (phaserSlice_ == 4)
        phaserPolled_ = PhaserControls {raw(p,phaserFreq),raw(p,phaserWidth),raw(p,phaserSplit),
            raw(p,phaserRate),raw(p,phaserAmount),raw(p,phaserFeedback),on(p,phaserSync),on(p,phaserEnabled)};
    phaserSlice_ = (phaserSlice_ + 1) % 8;
    return outputActive;
}

void InsertEffects::render(const Parameters& p, bool instrumentActive, std::optional<bool> referenceSignal,
                           std::optional<rv7000_reference::TheatrePower> convolutionOutputPower,
                           const PhaserTempoFrame* phaserTempo, const Parameters* rackSliceControls,
                           RackCableReset cableReset, std::span<const float> vocoderModulator,
                           std::span<const ExtraInsert> extraInserts) {
    const bool mClassEqStarting = mClassEqStartup_ > 0;
    if (mClassEqStarting)
        --mClassEqStartup_;
    bool chorusInputActive = instrumentActive;
    std::optional<bool> chorusSourceActivity;
    bool audiomaticStartupActive = false;
    bool directInstrument = true;
    std::array<bool,2> phaserOutputActive {};
    std::optional<std::array<bool,2>> eqActivity;
    std::optional<std::array<bool,2>> fftActivity;
    std::optional<bool> bvOutputActivity;
    std::optional<bool> plateVocoderActivity;
    std::optional<bool> plateOutputActivity;
    std::optional<bool> echoOutputActivity;
    bool quartetOutputPending = false;
    const Param returnOrder = mixedReturnOrders[choice(p,mixedReturnSource)];
    std::array<bool,2> returnActive {};
    Param previousSlot = paramCount;
    const auto processExternal = [&] {
        const auto& stage = extraInserts.front();
        stage.render(stage.context,input_[0],input_[1]);
        extraInserts = extraInserts.subspan(1);
        chorusInputActive = hasRackAudio(input_[0]) || hasRackAudio(input_[1]);
        chorusSourceActivity.reset();
        plateOutputActivity.reset();
        echoOutputActivity.reset();
        bvOutputActivity.reset();
        fftActivity.reset();
        plateVocoderActivity.reset();
        eqActivity.reset();
        quartetOutputPending = false;
        directInstrument = false;
        previousSlot = paramCount;
    };
    for (Param slot : orderedInserts(p)) {
        while (!extraInserts.empty() && extraInserts.front().position < p[slot]) processExternal();
        const auto upstreamChorusActivity = std::exchange(chorusSourceActivity,std::nullopt);
        const auto upstreamPlateActivity = std::exchange(plateOutputActivity,std::nullopt);
        const auto upstreamEchoActivity = std::exchange(echoOutputActivity,std::nullopt);
        const auto upstreamBvActivity = std::exchange(bvOutputActivity,std::nullopt);
        const auto upstreamFftActivity = std::exchange(fftActivity,std::nullopt);
        const auto upstreamPlateVocoderActivity = std::exchange(plateVocoderActivity,std::nullopt);
        const bool upstreamQuartet = std::exchange(quartetOutputPending,false);
        const bool directAudiomaticInput = previousSlot == audiomaticOrder;
        const bool directPhaserInput = previousSlot == orderPhaser;
        const auto upstreamEqActivity = eqActivity;
        eqActivity.reset();
        switch (slot) {
            case motionFilterAOrder: case motionFilterBOrder: {
                const auto index = slot == motionFilterAOrder ? 0 : 1;
                const auto ids = index == 0 ? 
                    std::array{motionFilterAOn,motionFilterAType,motionFilterACutoff,motionFilterARes,motionFilterAMix} :
                    std::array{motionFilterBOn,motionFilterBType,motionFilterBCutoff,motionFilterBRes,motionFilterBMix};
                const auto mode = on(p,ids[0]) ? static_cast<FilterMode>(1 + choice(p,ids[1])) : FilterMode::bypass;
                for (std::size_t channel = 0; channel < input_.size(); ++channel) {
                    auto& lane = input_[channel];
                    auto& filter = motionFilters_[index][channel];
                    if (mode == FilterMode::bypass) {
                        filter.set(mode,0.f,0.f);
                    } else if (filter.beginNativeSlice(mode,MotionFilter::cutoffOctaves(p[ids[2]]),
                                                      p[ids[3]],hasRackAudio(lane))) {
                        for (auto& sample : lane)
                            sample = std::lerp(sample,filter.process(sample,false),p[ids[4]]);
                    }
                }
                break;
            }
            case motionShaperOrder: {
                if (!on(p,motionShaperOn)) break;
                const auto mode = static_cast<ShapeMode>(1 + choice(p,motionShaperType));
                for (std::size_t channel = 0; channel < input_.size(); ++channel) {
                    auto& lane = input_[channel];
                    if (!hasRackAudio(lane)) continue;
                    auto& shaper = motionShaper_[channel];
                    shaper.set(mode,p[motionShaperDrive]);
                    for (auto& sample : lane)
                        sample = std::lerp(sample,shaper.process(sample),p[motionShaperMix]);
                }
                break;
            }
            case orderScream: {
                auto upstreamActivity = directInstrument ? referenceSignal : std::nullopt;
                if (directPhaserInput) upstreamActivity = phaserOutputActive[0] || phaserOutputActive[1];
                if (previousSlot == bvOrder) upstreamActivity = upstreamBvActivity;
                chorusSourceActivity = renderScream(p,upstreamActivity);
                if (cableReset.scream)
                    for (auto& lane : input_) lane.fill(rackSilence);
                break;
            }
            case orderChorus: case chorus2Order: {
                const std::size_t index = slot == orderChorus ? 0 : 1;
                const auto& ids = chorusControls[index];
                const bool enabled = on(p,ids[0]);
                if (chorus_[index].bypassedForSlice(enabled)) {
                    plateOutputActivity = upstreamPlateActivity;
                    bvOutputActivity = upstreamBvActivity;
                    quartetOutputPending = upstreamQuartet;
                }
                PhaserTempoFrame standaloneTempo;
                if (!phaserTempo)
                    standaloneTempo.absoluteTick = static_cast<std::int64_t>(std::ceil(std::fmod(beat_,279620.2666666667) *
                        ChorusReference::ticksPerQuarter - 1.e-8));
                const bool outputActive = chorus_[index].process(input_,
                    {raw(p,ids[1]),signedRaw(p,ids[2]),raw(p,ids[3]),raw(p,ids[4]),on(p,ids[5]),on(p,ids[6])},
                    enabled,chorusInputActive,phaserTempo ? *phaserTempo : standaloneTempo,upstreamChorusActivity);
                // A routed descriptor belongs to the immediately connected stage.
                if (upstreamChorusActivity) chorusSourceActivity = outputActive;
                else chorusInputActive = outputActive;
                break;
            }
            case stereoSwapOrder:
                if (on(p,stereoSwapOn)) {
                    std::swap(input_[0],input_[1]);
                    std::swap(returnActive[0],returnActive[1]);
                }
                break;
            case sweeperDryOrder: {
                if (slot == returnOrder && directPhaserInput) {
                    for (std::size_t channel = 0; channel < input_.size(); ++channel)
                        if (!phaserOutputActive[channel]) input_[channel].fill(rackSilence);
                }
                const auto active = renderSweeper(p,slot == returnOrder);
                if (slot == returnOrder) returnActive = active;
                break;
            }
            case echoOrder:
                // A freshly connected native Echo does not pull audio during rack startup.
                if (rackStarting_ && referenceSignal.has_value() && p[echoOrder] == 0.f && choice(p,echoMode) == 1)
                    input_ = {};
                echoOutputActivity = renderEcho(p,on(p,soundSource) && previousSlot == orderScream
                                                    ? upstreamChorusActivity : std::nullopt);
                break;
            case audiomaticOrder:
                if (upstreamQuartet)
                    quartet_.resolveIdleOutput(input_[0],input_[1],rackSilence);
                audiomaticStartupActive = renderAudiomatic(p);
                break;
            case synchronousDelayOrder:
                renderSynchronousDelay(p);
                break;
            case synchronousFilterVerbOrder:
                renderSynchronousFilterVerb(p,phaserTempo ? phaserTempo->songTick() : std::nullopt);
                break;
            case bvOrder: {
                // A bypassed PH-90 forwards the two connected lanes independently.
                const bool upstreamActive = !directInstrument || referenceSignal.value_or(instrumentActive);
                const bool knownActivity = directPhaserInput || (directInstrument && referenceSignal.has_value());
                bvOutputActivity = renderBv512(p,directPhaserInput ? phaserOutputActive :
                    std::array {upstreamActive,upstreamActive},upstreamPlateActivity,knownActivity,fftActivity,vocoderModulator);
                if (!knownActivity && bvPower_ != 0) bvOutputActivity.reset();
                if (bvMode_ == BvMode::vocoder) plateVocoderActivity = upstreamPlateActivity;
                // Reset clears the cable's PCM while retaining this slice's activity.
                if (cableReset.bv512)
                    for (auto& lane : input_) lane.fill(1.e-8f);
                break;
            }
            case d11Order: {
                constexpr std::array modes {2,1,0};
                const int mode = modes[choice(p,d11Enabled)];
                if (mode != 1) {
                    if (mode == 0) input_ = {};
                    break;
                }
                d11_.configure({mode,raw(p,d11Amount),raw(p,d11Foldback)});
                for (std::size_t i = 0; i < input_[0].size(); ++i) {
                    const auto [left,right] = d11_.process(input_[0][i],input_[1][i]);
                    input_[0][i] = left;
                    input_[1][i] = right;
                }
                break;
            }
            case comp01Order: {
                constexpr std::array modes {2,1,0};
                const int mode = modes[choice(p,comp01Mode)];
                if (mode == 2) break;
                comp01_.configure({mode,raw(p,comp01Ratio),raw(p,comp01Threshold),raw(p,comp01Attack),
                                   raw(p,comp01Release)});
                comp01_.processBlock(input_[0],input_[1]);
                break;
            }
            case orderPhaser: {
                // An active factory cable can carry samples quieter than the idle buffer.
                const auto upstreamActivity = directInstrument && referenceSignal
                    ? std::optional{std::array{*referenceSignal,*referenceSignal}} : upstreamEqActivity;
                phaserOutputActive = renderPhaser(p,phaserTempo,upstreamActivity);
                break;
            }
            case orderDelay: {
                using delay_reference::Mode;
                constexpr std::array modes {Mode::bypass,Mode::active,Mode::off};
                const auto ms = 1 + static_cast<int>(std::round(1999.f * p[delayTime]));
                delay_.configure({ms,1 + choice(p,delaySteps),raw(p,delayFeedback),signedRaw(p,delayPan),
                    raw(p,delayMix),on(p,delaySync),on(p,delayTriplet),modes[choice(p,delayEnabled)]},bpm_);
                delay_.processBlock(input_[0],input_[1]);
                break;
            }
            case orderEq:
                if (on(p,eqEnabled)) {
                    const ChannelEqControls settings {on(p,eqHighpass),p[eqHighpassFreq],on(p,eqHighShelf),
                        p[eqHighShelfFreq],p[eqHighShelfGain]};
                    runFilter(channelEqTransition_,settings,[](const auto& from, const auto& to) {
                        return from.highpass && to.highpass && std::abs(from.passFrequency - to.passFrequency) >= .25f;
                    },[&](const auto& controls, bool restart, StereoBlock& block) {
                        if (restart) eq_.reset(static_cast<float>(sampleRate_));
                        eq_.configure(controls.highpass,controls.passFrequency,controls.highShelf,
                            controls.shelfFrequency,controls.shelfGain);
                        eq_.processBlock(block[0].data(),block[1].data());
                    });
                } else channelEqTransition_ = {};
                break;
            case orderImager:
                if (on(p,imagerEnabled)) {
                    imager_.configure({signedRaw(p,imagerLow),signedRaw(p,imagerHigh),raw(p,imagerFrequency),
                        choice(p,imagerMonitor),false,true});
                    imager_.processBlock(input_[0],input_[1]);
                }
                break;
            case orderLimit:
                if (on(p,limiterEnabled)) {
                    max_.configure({raw(p,limiterInput),on(p,limiterDetector),false,
                        choice(p,limiterAttack),choice(p,limiterRelease),raw(p,limiterOutput),
                        on(p,limiterSoftClip),raw(p,limiterSoftAmount)});
                    max_.processBlock(input_[0].data(),input_[1].data(),output_[0].data(),output_[1].data());
                    input_ = output_;
                }
                break;
            case unisonOrder:
                unison_.configure({choice(p,unisonVoices),raw(p,unisonDetune),raw(p,unisonMix),on(p,unisonOn)});
                unison_.processBlock(input_[0],input_[1]);
                break;
            case rvPlateOrder: {
                const auto activity = renderPlate(p,upstreamEchoActivity);
                if (on(p,soundSource)) plateOutputActivity = activity;
                break;
            }
            case roomOrder: {
                std::optional<bool> inputActivity;
                if (directAudiomaticInput) {
                    if (on(p,soundSource)) inputActivity = audiomatic_.resolveIdleOutput(input_,rackSilence);
                    if (!inputActivity && audiomaticStartupActive) inputActivity = true;
                }
                const bool active = renderRoom(p,inputActivity);
                if (slot == returnOrder) returnActive = {active,active};
                break;
            }
            case convolutionOrder:
                renderConvolution(p,convolutionOutputPower,upstreamChorusActivity);
                break;
            case quartetOrder:
                quartetOutputPending = on(p,soundSource) && choice(p,quartetMode) == 1;
                if (quartetOutputPending && directPhaserInput) {
                    // An idle PH-90 cable supplies the rack silence buffer to Quartet.
                    for (std::size_t lane = 0; lane < input_.size(); ++lane)
                        if (!phaserOutputActive[lane]) input_[lane].fill(rackSilence);
                }
                renderQuartet(p,upstreamBvActivity);
                break;
            case mCompOrder:
                renderCompressor(p);
                break;
            case rv7Order:
                if (on(p,rv7On)) {
                    const bool routedScream = rackSliceControls && previousSlot == orderScream &&
                                              upstreamChorusActivity.has_value();
                    if (routedScream && !hallActive_) hall_.reset();
                    hall_.configure({signedRaw(p,rv7Size),signedRaw(p,rv7Damping),raw(p,rv7Decay),raw(p,rv7Mix),choice(p,rv7Algorithm)});
                    hallActive_ = true;
                    const bool cableActive = !routedScream || *upstreamChorusActivity;
                    // An untracked slice still renders audio and can create a new tail.
                    if (!hall_.updateRackActivity(cableActive,routedScream && rackControlSlice_ == 4)) {
                        input_ = {};
                        break;
                    }
                    if (!cableActive)
                        for (auto& side : input_) side.fill(rackSilence);
                    for (std::size_t i = 0; i < blockSize; ++i) {
                        const auto [left,right] = hall_.process(input_[0][i],input_[1][i]);
                        input_[0][i] = left;
                        input_[1][i] = right;
                    }
                } else if (hallActive_) {
                    hall_.reset();
                    hallActive_ = false;
                }
                break;
            case mEq1Order: case mEq2Order: case mEq3Order: case mEq4Order: case mEq5Order: {
                const auto i = static_cast<std::size_t>(std::find(mClassEqOrders.begin(),mClassEqOrders.end(),slot) -
                    mClassEqOrders.begin());
                auto& stage = mClassEq_[i];
                const auto field = [&](int offset) { return static_cast<Param>(slot - 18 + offset); };
                if (!rackSliceControls && !on(p,field(0))) {
                    if (mClassEqStarting) break;
                    stage.active = false;
                    stage.transition = {};
                    stage.outputAwake = {true,true};
                    break;
                }
                auto eqInputActive = upstreamEqActivity ? *upstreamEqActivity :
                    std::array {hasRackAudio(input_[0]),hasRackAudio(input_[1])};
                if (upstreamFftActivity) eqInputActive = *upstreamFftActivity;
                // The Plate-fed time-domain vocoder can publish a live lane
                // below the amplitude at which an untracked cable is idle.
                if (upstreamPlateVocoderActivity)
                    eqInputActive = {*upstreamPlateVocoderActivity,
                                     *upstreamPlateVocoderActivity && on(p,bvCenter)};
                // The output descriptor exists before the first saved band update.
                if (mClassEqStarting) {
                    if (on(p,field(0))) eqActivity = stage.trackActivity(eqInputActive);
                    break;
                }
                if (!rackSliceControls || rackControlSlice_ == 5) {
                    const auto& controls = rackSliceControls ? *rackSliceControls : p;
                    const auto band = [&](int offset) {
                        const int gain = signedRaw(rackSliceControls && offset == 14 ? p : controls,field(offset + 2));
                        return MClassEqReference::Band {on(controls,field(offset)),
                            static_cast<int>(std::round(controls[field(offset + 1)] * 1000.f)),
                            gain,raw(controls,field(offset + 3))};
                    };
                    stage.polled = {on(controls,field(1)),band(2),band(6),band(10),band(14)};
                    stage.rackEnabled = on(controls,field(0));
                }
                if (rackSliceControls) {
                    // The factory device preserves filter history across band edits and bypass.
                    stage.filter.configure(stage.polled);
                    if (stage.rackEnabled) {
                        if (!stage.active) stage.filter.reset();
                        stage.active = true;
                        // With an idle Plate-fed vocoder, a cold EQ updates
                        // its coefficients without filtering the idle cable.
                        const bool vocoderPreroll = previousSlot == bvOrder &&
                            bvMode_ == BvMode::vocoder && !bvVocoderStarted_;
                        const bool routedVocoderIdle = upstreamPlateVocoderActivity == false &&
                            !stage.outputAwake[0] && !stage.outputAwake[1];
                        if ((vocoderPreroll && !stage.renderedAudio) || routedVocoderIdle) {
                            stage.filter.advanceWithoutAudio();
                        } else {
                            stage.filter.processBlock(input_[0].data(),input_[1].data());
                            stage.renderedAudio = true;
                        }
                        eqActivity = stage.trackActivity(eqInputActive);
                    } else {
                        stage.filter.advanceWithoutAudio();
                    }
                    break;
                }
                runFilter(stage.transition,stage.polled,[](const auto& from, const auto& to) {
                    const auto jumped = [](const auto& a, const auto& b) {
                        return a.enabled && b.enabled && std::abs(a.frequency - b.frequency) >= 250;
                    };
                    return jumped(from.lowShelf,to.lowShelf) || jumped(from.highShelf,to.highShelf) ||
                           jumped(from.parametric1,to.parametric1) || jumped(from.parametric2,to.parametric2);
                },[&](const auto& controls, bool restart, StereoBlock& block) {
                    stage.filter.configure(controls);
                    if (!stage.active || restart) stage.filter.reset();
                    stage.active = true;
                    stage.filter.processBlock(block[0].data(),block[1].data());
                    stage.renderedAudio = true;
                });
                eqActivity = stage.trackActivity(eqInputActive);
                break;
            }
            default: break;
        }
        if (slot == returnOrder && std::ranges::find(mClassEqOrders,slot) != mClassEqOrders.end()) {
            returnActive = eqActivity.value_or(std::array {hasRackAudio(input_[0]),hasRackAudio(input_[1])});
        }
        previousSlot = slot;
        directInstrument = directInstrument && slot == stereoSwapOrder;
    }
    while (!extraInserts.empty()) processExternal();
    if (returnOrder != paramCount) {
        const bool eqStarting = mClassEqStarting && std::ranges::find(mClassEqOrders,returnOrder) != mClassEqOrders.end();
        for (std::size_t channel = 0; channel < input_.size(); ++channel) {
            // Later inserts can still have a tail after the mapped source goes idle.
            if (!returnActive[channel]) returnActive[channel] = hasRackAudio(input_[channel]);
            // The EQ advertises an output while resolving the rack idle input on startup.
            else if (eqStarting && !hasRackAudio(input_[channel])) input_[channel].fill(rackSilence);
        }
        renderMixedReturn(returnActive);
    }
    ThreeBandDynamics::Controls ottSettings {on(p,ottEnabled),p[ottDepth],p[ottThreshold],
        p[ottUpward],p[ottTime],p[ottGain],p[ottMix],p[ottInput],p[ottDownward]};
    ottSettings.crossover = choice(p,ottCrossover);
    for (std::size_t b = 0; b < ottBands.size(); ++b) {
        const auto& ids = ottBands[b];
        ottSettings.bands[b] = {p[ids.threshold],p[ids.gain],on(p,ids.up),on(p,ids.down)};
    }
    ott_.processBlock(input_[0],input_[1],ottSettings);
    output_ = input_;
}

} // namespace relay
