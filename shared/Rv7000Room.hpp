#pragma once

#include "Rv7000RackClear.hpp"
#include "Rv7000RoomWet.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace rv7000_reference {

// Room and the normal stereo insert mix, with the optional gate and EQ disabled.
class Room {
public:
    static constexpr int blockSize = RoomModulation::blockSize;
    enum class Power { bypass, on, off };

    struct Settings {
        int wet = 24;
        int decay = 17;
        int hfDamp = 26;
        int hiEq = 0;
        int size = 64;
        int diffusion = 127;
        int shape = 0;
        int erToLate = 64;
        int erLevel = 64;
        int predelay = 0;
        int modAmount = 20;

        bool operator==(const Settings&) const noexcept = default;
    };

    void prepare(unsigned sampleRate, const Settings& settings, std::uint32_t seed = 0) {
        rate_ = static_cast<float>(sampleRate);
        wet_.prepare(capacity(),knobValue(settings.modAmount),seed);
        initialize(settings);
    }

    void reset(const Settings& settings, std::uint32_t seed = 0) noexcept {
        wet_.reset(knobValue(settings.modAmount),seed);
        initialize(settings);
    }

    void configure(const Settings& raw) noexcept {
        const auto settings = normalized(raw);
        if (settings == settings_) return;
        if (settings.size != settings_.size || settings.shape != settings_.shape)
            wet_.resetHeads();
        settings_ = settings;
        updateTargets();
        updateGeometry();
    }

    void process(std::span<const float,blockSize> left, std::span<const float,blockSize> right,
                 std::span<float,blockSize> outputLeft, std::span<float,blockSize> outputRight,
                 const Settings& settings) noexcept {
        configure(settings);
        processBlock(left.data(),right.data(),outputLeft.data(),outputRight.data());
    }

    void processBlock(const float* left, const float* right, float* outputLeft, float* outputRight) noexcept {
        wet_.tickModulation(settings_.modAmount);
        renderBlock(left,right,outputLeft,outputRight,false);
    }

    void resetRack(const Settings& settings) noexcept {
        // Room follows one six-lane algorithm in RV7000's construction order.
        wet_.reset(Settings{}.modAmount,6u * 12345u);
        initialize(settings);
        rack_ = {};
        rack_.clearSlices = rackClearSlices(rate_);
    }

    bool processRackBlock(std::span<float,blockSize> left, std::span<float,blockSize> right,
                          const Settings& settings, Power power, bool inputSilent) noexcept {
        if (rack_.firstPoll || rack_.selector == 3) {
            configure(settings);
            wet_.tickModulation(settings_.modAmount);
            rack_.firstPoll = false;
        }
        rack_.selector = (rack_.selector + 1) & 7;

        if (rack_.clearSlices > 0) {
            --rack_.clearSlices;
            std::ranges::fill(left,1.e-8f);
            std::ranges::fill(right,1.e-8f);
            return false;
        }
        if (power != Power::on) {
            rack_.sleeping = true;
            if (power == Power::off) {
                std::ranges::fill(left,1.e-8f);
                std::ranges::fill(right,1.e-8f);
            }
            return power == Power::bypass && !inputSilent;
        }
        if (!inputSilent) {
            // The rack snaps the controls on wake and preserves the wet delay and filter state.
            if (rack_.sleeping) initialBlock_ = true;
            rack_.sleeping = false;
            rack_.tailTracking = false;
        }
        if (rack_.sleeping) {
            std::ranges::fill(left,1.e-8f);
            std::ranges::fill(right,1.e-8f);
            return false;
        }
        if (inputSilent && !rack_.tailTracking) {
            rack_.tailTracking = true;
            rack_.tailPeak = .01f;
            rack_.tailSlices = static_cast<int>(rate_ * .1f / blockSize);
        }
        const float peak = renderBlock(left.data(),right.data(),left.data(),right.data(),rack_.tailTracking);
        if (rack_.tailTracking) advanceTail(peak);
        return true;
    }

private:
    struct RackState {
        int selector = 0;
        int clearSlices = 0;
        int tailSlices = 0;
        float tailPeak = 0.f;
        bool firstPoll = true;
        bool sleeping = true;
        bool tailTracking = false;
    };

    void advanceTail(float peak) noexcept {
        constexpr float silence = 1.e-5f;
        if (peak > rack_.tailPeak) {
            rack_.tailPeak = peak;
            if (peak > silence)
                rack_.tailSlices = std::max(rack_.tailSlices,static_cast<int>(rate_ * .01f / blockSize));
        }
        if (rack_.tailSlices > 0) --rack_.tailSlices;
        rack_.tailPeak *= .95f;
        rack_.sleeping = rack_.tailPeak < silence && rack_.tailSlices == 0;
    }

    float renderBlock(const float* left, const float* right, float* outputLeft, float* outputRight,
                      bool trackPeak) noexcept {
        if (initialBlock_) {
            decay_.snap();
            damping_.snap();
            eq_.snap();
            mix_.snap();
            initialBlock_ = false;
        }
        const float resolution = 44100.f / rate_;
        const float repeat = decay_.advance();
        const float damping = damping_.advance();
        const float hiEq = eq_.advance();
        const float wetGain = mix_.advance();
        const float dryGain = 1.f - wetGain;
        controls_.late.damping = damping;
        controls_.late.gain = (1.f - damping) * repeat;
        controls_.late.cross = repeat * -0.66666597127914429f;
        auto& early = controls_.early;
        early.toneRetention = std::min(1.f,std::exp(resolution * -0.14f));
        early.toneInput = ((1.f - early.toneRetention) * hiEq) * .2f;
        early.toneDirect = (1.f - hiEq) * .2f;
        wet_.begin(controls_,false);
        float peak = 0.f;
        for (int frame = 0; frame < blockSize; frame += RoomEarly::groupSize) {
            RoomWet::Audio input;
            std::copy_n(left + frame,RoomEarly::groupSize,input[0].begin());
            std::copy_n(right + frame,RoomEarly::groupSize,input[1].begin());
            const auto wet = wet_.process(input,controls_);
            for (int i = 0; i < RoomEarly::groupSize; ++i) {
                if (trackPeak) peak = std::max({peak,std::abs(wet[0][i]),std::abs(wet[1][i])});
                outputLeft[frame+i] = dryGain <= .001f ? wet[0][i] : input[0][i] * dryGain + wet[0][i] * wetGain;
                outputRight[frame+i] = dryGain <= .001f ? wet[1][i] : input[1][i] * dryGain + wet[1][i] * wetGain;
            }
        }
        return peak;
    }

    struct Shape {
        std::array<float,6> late;
        float cross;
        std::array<float,3> diffusion;
        std::array<float,4> tapTime;
        std::array<float,4> tapDamping;
        std::array<float,4> tapGain;
    };

    static constexpr std::array<Shape,4> shapes_ {{
        {{.051511f,.079672f,.097254f,.042124f,.067901f,.079672f},.016000f,{.016150f,.012610f,.033400f},
         {.018957f,.026851f,.026052f,.044139f},{.764f,1.f,.402f,0.f},{1.f,.468953f,.889124f,.322567f}},
        {{.073712f,.051511f,.085483f,.020966f,.050319f,.124223f},.016000f,{.016150f,.027940f,.037180f},
         {.015759f,.028350f,.014260f,.050435f},{.402f,0.f,.362f,.850f},{.337156f,1.f,.958069f,.610074f}},
        {{.039740f,.067901f,.114836f,.010387f,.111260f,.091294f},.012861f,{.040000f,.030310f,.022060f},
         {.041741f,.020556f,.015060f,.056730f},{.764f,.457f,.150f,.087f},{1.f,.537292f,.857483f,.411718f}},
        {{.030353f,.070285f,.098446f,.013963f,.049127f,.113644f},.002432f,{.018730f,.023470f,.016840f},
         {.021355f,.040242f,.015060f,.070920f},{.417f,1.f,.654f,0.f},{.468953f,.687589f,.404787f,.493404f}},
    }};

    static constexpr float knob = 1.f/127.f;
    static constexpr float timeScale = .37151926755905151f;
    static constexpr float channelDelayScale = .00070588663220405579f;
    static constexpr float channelDelayBase = .00074303854489699006f;

    struct Smooth {
        float value = 1.e-8f;
        float target = 1.e-8f;
        float factor = 1.e-8f;

        void set(float next) noexcept {
            if (next == target) return;
            target = next;
            factor = std::clamp(1.f - (std::abs(value - target) * .4f) / 2.f,.75f,.9999f);
        }

        void snap() noexcept { value = target; }

        float advance() noexcept {
            if (value != target) {
                value = (1.f - factor) * target + factor * value;
                if (std::abs(value - target) < 2.e-5f) snap();
            }
            return value;
        }
    };

    static int knobValue(int raw) noexcept { return std::clamp(raw,0,127); }

    static Settings normalized(Settings s) noexcept {
        s.wet = knobValue(s.wet);
        s.decay = knobValue(s.decay);
        s.hfDamp = knobValue(s.hfDamp);
        s.hiEq = std::clamp(s.hiEq,-64,63);
        s.size = knobValue(s.size);
        s.diffusion = knobValue(s.diffusion);
        s.shape = std::clamp(s.shape,0,3);
        s.erToLate = knobValue(s.erToLate);
        s.erLevel = knobValue(s.erLevel);
        s.predelay = knobValue(s.predelay);
        s.modAmount = knobValue(s.modAmount);
        return s;
    }

    std::array<int,RoomWet::ringCount> capacity() const noexcept {
        constexpr float maximumScale = .59443086385726929f;
        std::array<int,RoomWet::ringCount> frames {};
        for (const auto& shape : shapes_) {
            for (int line = 0; line < 6; ++line)
                frames[line+3] = std::max(frames[line+3],76 - int(shape.late[line] * -maximumScale * rate_));
            for (int ring = 0; ring < 3; ++ring)
                frames[ring] = std::max(frames[ring],int(shape.diffusion[ring] * timeScale * rate_));
            frames[9] = std::max(frames[9],int(shape.cross * timeScale * rate_));
            for (int side = 0; side < 2; ++side) {
                const int tap = 2*side + 1;
                const int time = int(float(int((shape.tapTime[tap] + shape.tapTime[tap-1]) * maximumScale * rate_))
                                     + rate_ * .25f);
                const float offset = shape.tapDamping[tap] * channelDelayScale;
                auto& span = frames[10+side];
                span = std::max({span,int(rate_ * .274f),
                                 time - int((offset - channelDelayBase) * rate_),
                                 time + int(((offset - channelDelayScale) + channelDelayBase) * rate_)});
            }
        }
        for (auto& frame : frames) frame += 4;
        return frames;
    }

    void initialize(const Settings& settings) noexcept {
        settings_ = normalized(settings);
        initialBlock_ = true;
        decay_ = damping_ = eq_ = mix_ = {};
        const float resolution = 44100.f / rate_;
        decay_.set(.6f);
        damping_.set(std::min(1.f,std::exp((-1.f / .2f) * resolution)));
        updateTargets();
        updateGeometry();
    }

    void updateTargets() noexcept {
        const float resolution = 44100.f / rate_;
        const float decay = static_cast<float>(settings_.decay) * knob;
        const float damping = static_cast<float>(settings_.hfDamp) * knob;
        decay_.set(decay * .4f + .6f);
        damping_.set(std::min(1.f,std::exp((-1.f / ((damping + damping) + .2f)) * resolution)));
        eq_.set(static_cast<float>(settings_.hiEq) * -knob);
        mix_.set(static_cast<float>(settings_.wet) * knob);
    }

    void updateGeometry() noexcept {
        const auto& shape = shapes_[settings_.shape];
        const float size = static_cast<float>(settings_.size) * .0062992125749588013f + .8f;
        const float predelay = static_cast<float>(settings_.predelay) * .0019685039296746254f;
        const float erLevel = (static_cast<float>(settings_.erLevel) * knob) * 2.f;
        const float time = rate_ * timeScale;
        auto& late = controls_.late;
        late.modAmount = settings_.modAmount;
        late.diffusion = static_cast<float>(settings_.diffusion) * -.0039370078593492508f;
        const float erToLate = static_cast<float>(settings_.erToLate) * .00011023622209904715f + .001f;
        late.inputDelay = int((erToLate * size + predelay) * rate_);
        for (int i = 0; i < 3; ++i) late.fixedSpan[i] = int((shape.diffusion[i] * timeScale) * rate_) + 1;
        late.fixedSpan[3] = int((shape.cross * timeScale) * rate_) + 1;
        for (int i = 0; i < 6; ++i) late.baseDelay[i] = int((size * shape.late[i]) * time);

        auto& early = controls_.early;
        for (int tap = 0; tap < 4; ++tap) {
            const float tapTime = (tap % 2) ? shape.tapTime[tap] + shape.tapTime[tap-1] : shape.tapTime[tap];
            const int base = int(static_cast<float>(int((tapTime * size) * time)) + rate_ * predelay);
            const float leftOffset = shape.tapDamping[tap];
            const float rightOffset = 1.f - leftOffset;
            const float damping = std::min(1.f,leftOffset + .5f);
            const float gain = (erLevel * shape.tapGain[tap]) * (damping * damping);
            early.taps[0][tap] = {base - int((leftOffset * channelDelayScale - channelDelayBase) * rate_),1.f-damping,gain};
            early.taps[1][tap] = {base - int((rightOffset * channelDelayScale - channelDelayBase) * rate_),1.f-damping,gain};
        }
        for (int side = 0; side < 2; ++side) {
            const int tap = 2*side + 1;
            early.ringSpan[side] = std::max({late.inputDelay,early.taps[0][tap].delay,early.taps[1][tap].delay});
        }
    }

    float rate_ = 44100.f;
    bool initialBlock_ = true;
    Settings settings_;
    Smooth decay_, damping_, eq_, mix_;
    RoomWet::Controls controls_ {};
    RoomWet wet_;
    RackState rack_;
};

} // namespace rv7000_reference
