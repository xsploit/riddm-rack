#pragma once

#include "Rv7000PlateReference.hpp"
#include "Rv7000RackClear.hpp"

namespace rv7000_reference {

class PlateEffect {
public:
    enum class Power { bypass, on, off };

    struct Settings {
        int mix = 28;
        int decay = 40;
        int highDamp = 82;
        int highEq = -36;
        int lowDamp = 50;
        int predelay = 0;
        bool gateOn = true;
        bool eqOn = true;
        int gateThreshold = 8;
        int gateDecayMod = 127;
        bool gateExternal = false;
        int gateHighPass = 32;
        int gateAttack = 0;
        int gateHold = 20;
        int gateRelease = 10;
        int eqLowGain = -64;
        int eqLowFrequency = 78;
        int eqParamGain = 0;
        int eqParamFrequency = 64;
        int eqParamQ = 64;

        bool operator==(const Settings&) const noexcept = default;
    };

    void prepare(unsigned sampleRate, const Settings& settings, std::uint32_t seed = 0)
    {
        rate = static_cast<float>(sampleRate);
        initialize(settings);
        plate.prepare(sampleRate, controls(), seed);
        startUngated();
    }

    // Resets the prepared processor in place, including its entire delay history.
    void reset(const Settings& settings, std::uint32_t seed = 0) noexcept
    {
        initialize(settings);
        plate.reset(controls(), seed);
        startUngated();
    }

    void configure(const Settings& settings) noexcept
    {
        if (settings_ == settings)
            return;
        settings_ = settings;
        readSettings(settings_);
    }

    void processBlock(const float* inputL, const float* inputR, float* outputL, float* outputR,
                      bool externalTrigger = false) noexcept
    {
        plate.configure(controls());
        if (initialBlock)
            snapControls();
        renderBlock(inputL, inputR, outputL, outputR, externalTrigger, false);
    }

    void resetRack(const Settings& settings) noexcept
    {
        initialize(settings);
        // The first RV7000 constructs four six-lane algorithms before Plate.
        plate.reset(controls(), 4u * 6u * 12345u, 0.0f);
        rack = {};
        rack.clearSlices = rackClearSlices(rate);
    }

    bool processRackBlock(const Settings& settings, Power power, bool inputSilent,
                          const float* inputL, const float* inputR, float* outputL, float* outputR,
                          bool externalTrigger = false) noexcept
    {
        if (rack.firstPoll || rack.selector == 3) {
            configure(settings);
            plate.configure(controls());
            rack.firstPoll = false;
        }
        rack.selector = (rack.selector + 1) % 8;

        if (rack.clearSlices > 0) {
            --rack.clearSlices;
            clearOutput(outputL, outputR);
            return false;
        }
        if (power != Power::on) {
            initialBlock = true;
            if (power == Power::off) {
                clearOutput(outputL, outputR);
            } else {
                if (inputL != outputL)
                    std::copy_n(inputL, 64, outputL);
                if (inputR != outputR)
                    std::copy_n(inputR, 64, outputR);
            }
            return power == Power::bypass && !inputSilent;
        }

        if (!inputSilent) {
            rack.sleeping = false;
            rack.tailTracking = false;
        }
        if (rack.sleeping) {
            if (settings_.gateOn)
                updateSleepingGate(externalTrigger);
            clearOutput(outputL, outputR);
            return false;
        }
        if (inputSilent && !rack.tailTracking) {
            rack.tailTracking = true;
            rack.tailPeak = 0.01f;
            rack.tailSlices = static_cast<int>(rate * 0.1f * (1.0f / 64.0f));
        }
        if (initialBlock) {
            plate.resetAudioHistory();
            snapControls();
        }
        const float peak = renderBlock(inputL, inputR, outputL, outputR, externalTrigger, rack.tailTracking);
        if (rack.tailTracking)
            advanceTail(peak);
        return true;
    }

private:
    static constexpr float epsilon = 1.0e-8f;
    static constexpr float knob = 1.0f / 127.0f;

    struct RackState {
        int selector = 0;
        int clearSlices = 0;
        int tailSlices = 0;
        float tailPeak = 0.0f;
        bool firstPoll = true;
        bool sleeping = true;
        bool tailTracking = false;
    };

    static void clearOutput(float* outputL, float* outputR) noexcept
    {
        std::fill_n(outputL, 64, epsilon);
        std::fill_n(outputR, 64, epsilon);
    }

    void snapControls() noexcept
    {
        plate.snapControls();
        mix.snap();
        eqLowGain.snap();
        eqLowFrequency.snap();
        eqBandGain.snap();
        eqBandFrequency.snap();
        initialBlock = false;
    }

    void updateSleepingGate(bool externalTrigger) noexcept
    {
        if (settings_.gateExternal)
            gateOpen = externalTrigger;
        gateLevel = gateOpen ? std::min(1.0f, gateLevel + gateAttack) : gateLevel * gateRelease;
        if (!gateOpen && gateLevel < 0.0001f)
            gateLevel = 0.0f;
        gatePeak = std::max(0.0001f, gatePeak * gateHold);
    }

    void advanceTail(float peak) noexcept
    {
        constexpr float silence = 1.0e-5f;
        if (peak > rack.tailPeak) {
            rack.tailPeak = peak;
            if (peak > silence)
                rack.tailSlices = std::max(rack.tailSlices, static_cast<int>(rate * 0.01f * (1.0f / 64.0f)));
        }
        if (rack.tailSlices > 0)
            --rack.tailSlices;
        if (!settings_.gateOn || gateOpen || gateLevel >= silence)
            rack.tailPeak *= 0.95f;
        if (rack.tailPeak < silence && rack.tailSlices == 0) {
            rack.sleeping = true;
            gateLevel = gatePeak = 0.0f;
            gateOpen = false;
            initialBlock = true;
        }
    }

    float renderBlock(const float* inputL, const float* inputR, float* outputL, float* outputR,
                      bool externalTrigger, bool trackPeak) noexcept
    {
        std::array<float, 64> wetL{}, wetR{};
        plate.processBlock(inputL, inputR, wetL.data(), wetR.data());
        const auto equalizer = eqCoefficients();
        if (settings_.eqOn) {
            equalize(wetL, eqHistory[0], equalizer);
            equalize(wetR, eqHistory[1], equalizer);
        }
        if (settings_.gateOn)
            gate(inputL, inputR, wetL, wetR, externalTrigger);

        const float wetGain = mix.advance(2.0f);
        const float dryGain = 1.0f - wetGain;
        float peak = 0.0f;
        for (int i = 0; i < 64; ++i) {
            if (trackPeak)
                peak = std::max({peak, std::abs(wetL[i]), std::abs(wetR[i])});
            outputL[i] = dryGain <= 0.001f ? wetL[i] : inputL[i] * dryGain + wetL[i] * wetGain;
            outputR[i] = dryGain <= 0.001f ? wetR[i] : inputR[i] * dryGain + wetR[i] * wetGain;
        }
        return peak;
    }

    struct Smooth {
        float value = epsilon;
        float target = epsilon;
        float factor = epsilon;

        void set(float next, float span) noexcept
        {
            if (next == target)
                return;
            target = next;
            factor = std::clamp(1.0f - (std::abs(value - target) * 0.4f) / span, 0.75f, 0.9999f);
        }

        void snap() noexcept { value = target; }

        float advance(float span) noexcept
        {
            if (value != target) {
                value = (1.0f - factor) * target + factor * value;
                if (std::abs(value - target) < span * 1.0e-5f)
                    snap();
            }
            return value;
        }
    };

    struct EqState {
        float lastParam = 0.0f;
        float lastOutput = 0.0f;
        float lastBand = 0.0f;
        float priorBand = 0.0f;
    };

    struct EqCoefficients {
        float bandInput;
        float bandPrior;
        float bandLast;
        float bandGain;
        float poleHigh;
        float poleLow;
    };

    static float normalize(int raw) noexcept { return static_cast<float>(std::clamp(raw, 0, 127)) * knob; }

    void initialize(const Settings& settings) noexcept
    {
        settings_ = settings;
        mix = {};
        eqBandGain = {};
        eqBandFrequency = {};
        eqLowGain = {};
        eqLowFrequency = {};
        eqHistory = {};
        gateLevel = gatePeak = gateLow = 0.0f;
        gateOpen = false;
        initialBlock = true;
        readSettings(settings);
    }

    void startUngated() noexcept
    {
        auto initial = controls();
        initial.decay = normalize(settings_.decay);
        plate.configure(initial);
    }

    Plate::Controls controls() const noexcept
    {
        const float decay = normalize(settings_.decay);
        const float modulation = (1.0f - gateDecayMod) + gateDecayMod * gateLevel;
        return {settings_.gateOn ? decay * modulation : decay, normalize(settings_.highDamp),
                settings_.highEq, settings_.lowDamp, settings_.predelay};
    }

    void readSettings(const Settings& settings) noexcept
    {
        mix.set(normalize(settings.mix), 2.0f);
        eqLowGain.set(static_cast<float>(settings.eqLowGain) * -0.015748031437397003f, 8.0f);
        eqLowFrequency.set(normalize(settings.eqLowFrequency), 2.0f);
        eqBandGain.set(std::pow(10.0f, static_cast<float>(settings.eqParamGain) * 0.014173227362334728f)
                       - 1.0f, 8.0f);
        eqBandFrequency.set(normalize(settings.eqParamFrequency), 2.0f);
        gateThreshold = normalize(settings.gateThreshold);
        gateDecayMod = normalize(settings.gateDecayMod);
        gateLowPole = std::exp((std::exp(static_cast<float>(settings.gateHighPass) * 0.03937007859349251f)
                                * -125.66371154785156f) / rate);
        gateAttack = (rate * 0.005f) / (441.0f + static_cast<float>(settings.gateAttack) * 347.24407958984375f);
        const auto fall = [this](int raw) {
            return std::exp((44100.0f / rate) / (-10.0f - static_cast<float>(raw) * 3.149606227874756f));
        };
        gateHold = fall(settings.gateHold);
        gateRelease = fall(settings.gateRelease);
    }

    EqCoefficients eqCoefficients() noexcept
    {
        constexpr float frequencyBase = 1.0507566928863525f;
        const float center = std::pow(frequencyBase, eqBandFrequency.advance(2.0f) * 127.0f)
            * ((50265.484375f / rate) * (0.0018587674712762237f * 2.0f));
        const int rawQ = std::clamp(settings_.eqParamQ, 0, 127);
        const float q = rawQ == 0 ? epsilon : static_cast<float>(
            static_cast<double>(static_cast<float>(rawQ) * knob)
            * std::pow(16.0, static_cast<double>(rawQ) / 128.0) * 0.06386857479810715);
        float bandwidth = q * 16.0f + 0.25f;
        const float gain = static_cast<float>(settings_.eqParamGain) * 0.28346455097198486f;
        if (gain < -0.5f)
            bandwidth *= -2.4f / gain;
        const float ratio = (bandwidth - center * 0.5f) / ((bandwidth + bandwidth) + center);
        const float last = std::cos(center) * (0.5f + ratio);
        const float lowPole = std::exp((std::exp(eqLowFrequency.advance(2.0f) * 3.0f)
                                        * -314.1592712402344f) / rate);
        const float lowGain = eqLowGain.advance(8.0f);
        const float adjust = ((1.0f - lowPole) * lowGain) * 0.9f;
        return {0.5f - ratio, ratio + ratio, last + last, eqBandGain.advance(8.0f),
                lowGain > 0.0f ? lowPole + adjust : lowPole,
                lowGain > 0.0f ? lowPole : lowPole - adjust};
    }

    static void equalize(std::array<float, 64>& audio, EqState& state, const EqCoefficients& eq) noexcept
    {
        for (float& sample : audio) {
            const float band = (sample * eq.bandInput + state.lastBand * eq.bandLast)
                - state.priorBand * eq.bandPrior;
            const float param = sample + (band - state.priorBand) * eq.bandGain;
            sample = (param - state.lastParam * eq.poleHigh) + state.lastOutput * eq.poleLow;
            state = {param, sample, band, state.lastBand};
        }
    }

    void gate(const float* inputL, const float* inputR, std::array<float, 64>& wetL,
              std::array<float, 64>& wetR, bool externalTrigger) noexcept
    {
        if (settings_.gateExternal) {
            gateOpen = externalTrigger;
        } else {
            for (int i = 0; i < 64; ++i) {
                const float input = inputL[i] + inputR[i];
                gateLow = input * (1.0f - gateLowPole) + gateLow * gateLowPole;
                gatePeak = std::max(gatePeak, std::abs(input - gateLow));
            }
            gateOpen = gateOpen ? gatePeak >= gateThreshold * 0.5f : gatePeak > gateThreshold;
        }

        const float oldLevel = gateLevel;
        float newLevel = oldLevel;
        if (gateOpen && oldLevel < 1.0f)
            newLevel = std::min(1.0f, oldLevel + gateAttack);
        if (!gateOpen) {
            newLevel = oldLevel * gateRelease;
            if (newLevel < 0.0001f)
                newLevel = 0.0f;
        }
        if (newLevel != oldLevel) {
            const float step = (newLevel - oldLevel) * (1.0f / 64.0f);
            for (int i = 0; i < 64; ++i) {
                wetL[i] *= gateLevel;
                wetR[i] *= gateLevel;
                gateLevel += step;
            }
        } else if (newLevel == 0.0f) {
            wetL.fill(epsilon);
            wetR.fill(epsilon);
        } else if (newLevel != 1.0f) {
            for (int i = 0; i < 64; ++i) {
                wetL[i] *= newLevel;
                wetR[i] *= newLevel;
            }
        }
        gatePeak = std::max(0.0001f, gatePeak * gateHold);
    }

    float rate = 44100.0f;
    Settings settings_;
    Plate plate;
    RackState rack;
    Smooth mix;
    Smooth eqLowGain, eqLowFrequency, eqBandGain, eqBandFrequency;
    std::array<EqState, 2> eqHistory;
    float gateLevel = 0.0f;
    float gatePeak = 0.0f;
    float gateLow = 0.0f;
    float gateThreshold = 0.0f;
    float gateDecayMod = 0.0f;
    float gateLowPole = 0.0f;
    float gateAttack = 0.0f;
    float gateHold = 0.0f;
    float gateRelease = 0.0f;
    bool gateOpen = false;
    bool initialBlock = true;
};

} // namespace rv7000_reference
