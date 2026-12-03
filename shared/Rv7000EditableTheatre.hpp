#pragma once

#include "Rv7000NativeTheatre.hpp"
#include "Rv7000Theatre96k.hpp"

#include <array>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace rv7000_reference {

enum class TheatrePower { bypass, on, off };

// One Reason rack block is available before Grain Relay returns it to the host.
// Read the native convolution ring one rack block ahead to account for that latency.
class EditableTheatre {
public:
    static constexpr std::size_t blockSize = 64;
    static constexpr std::size_t neutralFrameLimit = NativeTheatreConvolver::tapLimit - 64;

    void prepare(std::vector<Sample> neutral, Geometry geometry, int hostRate) {
        neutral_ = std::move(neutral);
        geometry_ = geometry;
        restartDelay_ = hostRate == 96000 ? 10048 : hostRate == 48000 ? 5056 : 4608;
        doubleRate_ = hostRate == 96000;
        convolution_.prepare(3);
        outputEq_ = mm07WetEq(static_cast<float>(hostRate));
        taps_.assign(latency + neutral_.size(),{});
        TheatreImpulse impulse(geometry_,modelControls(saved));
        const auto frames = static_cast<std::size_t>(impulse.decayEnd());
        for (std::size_t frame = 0; frame < frames; ++frame)
            taps_[latency + frame] = impulse.process(neutral_[frame]);
        if (!convolution_.loadBank(0,std::span(taps_).first(latency + frames)))
            throw std::invalid_argument("Invalid Theatre Rear coefficient bank");
        reset();
    }

    void reset(TheatrePower power = TheatrePower::on, bool factoryRack = false) noexcept {
        firstInput_ = restartDelay_ + placeholderDelay - blockSize;
        factoryRack_ = factoryRack;
        inputStarted_ = !factoryRack_;
        convolution_.reset(factoryRack_ ? 0 : firstInput_ / rateDivisor());
        rateAdapter_.resetInput();
        resetOutputFilters();
        hostFrame_ = resumeFrame_ = 0;
        impulse_.reset();
        building_ = responseReady_ = restarting_ = false;
        activeBank_ = 0;
        power_ = power;
        requested_ = applied_ = saved;
    }

    void configure(int decay, int highEq) noexcept {
        requested_ = {decay,highEq};
    }

    bool pollsMixThisBlock() const noexcept {
        return isControlPoll(hostFrame_ + blockSize);
    }

    TheatrePower processBlock(const float* left, const float* right, std::span<Sample,blockSize> wet,
                              TheatrePower requestedPower, bool inputActive) noexcept {
        const auto outputFrame = hostFrame_ + blockSize;
        if (isControlPoll(outputFrame) && requestedPower != power_) {
            if (power_ == TheatrePower::on && outputFrame >= resumeFrame_) {
                convolution_.clearHistory();
                // Native power changes clear wet output, but keep the stopped
                // 96 kHz analysis filter's history for the next input block.
                resetOutputFilters();
                impulse_.reset();
                building_ = false;
            }
            power_ = requestedPower;
            resumeFrame_ = outputFrame + restartDelay_;
            restarting_ = power_ == TheatrePower::on;
        }
        if (outputFrame < resumeFrame_ || power_ != TheatrePower::on) {
            hostFrame_ = outputFrame;
            return outputFrame < resumeFrame_ ? TheatrePower::off : power_;
        }
        if (restarting_) {
            restarting_ = false;
            if (responseReady_) {
                startupGain_ = 1.f;
                firstInput_ = hostFrame_;
                startWork(outputFrame,applied_,true);
            } else {
                firstInput_ = hostFrame_ + placeholderDelay;
                convolution_.reset(inputStarted_ ? placeholderDelay / rateDivisor() : 0);
            }
        } else {
            advanceWork(factoryRack_ ? outputFrame : hostFrame_);
        }

        renderWet(left,right,wet,inputActive);
        return TheatrePower::on;
    }

private:
    void resetOutputFilters() noexcept {
        rateAdapter_.resetOutput();
        eqHistory_ = {};
        startupGain_ = 0.f;
    }

    void renderWet(const float* left, const float* right, std::span<Sample,blockSize> wet, bool inputActive) noexcept {
        const bool acceptInput = hostFrame_ >= firstInput_;
        if (acceptInput && startupGain_ < 1.f) {
            // The measured enable envelope advances once per rack block and
            // precedes the rack EQ. The panel's wet/dry blend is independent.
            constexpr float retention = 1.f - .2f * (128.f / 127.f);
            startupGain_ = (1.f - retention) + retention * startupGain_;
            if (1.f - startupGain_ < 2.e-5f) startupGain_ = 1.f;
        }
        // The rack's convolution cursor sits at zero until the input wakes.
        inputStarted_ |= acceptInput && inputActive;
        if (inputStarted_ && doubleRate_) {
            for (std::size_t frame = 0; frame < blockSize; ++frame) {
                const auto sample = rateAdapter_.reduce(acceptInput ? Sample{left[frame],right[frame]} : Sample{});
                if ((frame & 1) == 0) convolution_.advanceInput(sample);
            }
        } else if (inputStarted_) {
            for (std::size_t frame = 0; frame < blockSize; ++frame)
                convolution_.advanceInput(acceptInput ? left[frame] + right[frame] : 0.f);
        }

        hostFrame_ += blockSize;
        if (building_ && hostFrame_ == publication_) {
            if (convolution_.selectBank(nextBank_)) {
                activeBank_ = nextBank_;
                applied_ = preparing_;
                responseReady_ = true;
            }
            impulse_.reset();
            building_ = false;
        }
        if (!inputStarted_) {
            std::ranges::fill(wet,Sample{});
            return;
        }
        convolution_.closeCurrentFrame();

        const auto read = convolution_.position();
        if (doubleRate_) {
            for (std::size_t frame = 0; frame < blockSize; frame += 2) {
                const auto lowRateWet = convolution_.takeRawOutput(read + frame / 2);
                wet[frame] = rateAdapter_.restore(lowRateWet,startupGain_);
                wet[frame + 1] = rateAdapter_.restore(lowRateWet,startupGain_);
            }
        } else {
            for (std::size_t frame = 0; frame < blockSize; ++frame) {
                const auto raw = convolution_.takeRawOutput(read + frame);
                wet[frame] = {eqHistory_[0].filter(raw.left * startupGain_,outputEq_),
                              eqHistory_[1].filter(raw.right * startupGain_,outputEq_)};
            }
        }
    }

    static constexpr std::size_t latency = 64;
    static constexpr std::size_t placeholderDelay = 640;
    static constexpr std::size_t framesPerPrepBlock = 4096;
    struct Response {
        int decay, highEq;
        bool operator==(const Response&) const = default;
    };
    static constexpr Response saved {47,5};

    static Controls modelControls(Response response) noexcept {
        return {response.decay,response.highEq,127,82,false};
    }

    unsigned rateDivisor() const noexcept { return doubleRate_ ? 2u : 1u; }

    static bool isControlPoll(std::size_t frame) noexcept { return (frame & 511) == 192; }

    void startWork(std::size_t frame, Response response, bool reuse = false) noexcept {
        preparing_ = response;
        impulse_.emplace(geometry_,modelControls(preparing_));
        sourceFrames_ = static_cast<std::size_t>(impulse_->decayEnd());
        sourceCursor_ = 0;
        sourceBlocks_ = (sourceFrames_ + framesPerPrepBlock - 1) / framesPerPrepBlock;
        started_ = frame;
        const auto transformBlocks = 8 + sourceFrames_ / 8192;
        publication_ = started_ + (1 + sourceBlocks_ + transformBlocks) * blockSize;
        nextBank_ = reuse ? activeBank_ : preparing_ == saved ? 0 : activeBank_ == 1 ? 2 : 1;
        buildTaps_ = !reuse && nextBank_ != 0;
        building_ = !buildTaps_ || convolution_.beginBank(nextBank_,latency + sourceFrames_);
        if (!building_) impulse_.reset();
    }

    void advanceWork(std::size_t frame) noexcept {
        if (!building_) {
            // The initial placeholder starts collecting input one output block
            // before publication. The next control poll starts the real bank.
            if (isControlPoll(frame) && frame >= firstInput_ + blockSize &&
                (!responseReady_ || requested_ != applied_))
                startWork(frame,requested_);
            return;
        }
        if (!buildTaps_) return;
        const auto step = (frame - started_) / blockSize - 1;
        if (step < sourceBlocks_) {
            const auto end = std::min(sourceFrames_,sourceCursor_ + framesPerPrepBlock);
            for (; sourceCursor_ < end; ++sourceCursor_)
                taps_[latency + sourceCursor_] = impulse_->process(neutral_[sourceCursor_]);
        } else if (step >= sourceBlocks_ + 2) {
            const auto part = step - sourceBlocks_ - 2;
            const auto response = std::span(taps_).first(latency + sourceFrames_);
            if (part < NativeTheatreConvolver::bankPartitionCount(response.size()) &&
                !convolution_.buildBankPartition(nextBank_,part,response)) {
                impulse_.reset();
                building_ = false;
            }
        }
    }

    NativeTheatreConvolver convolution_;
    Theatre96k rateAdapter_;
    std::array<EqHistory,2> eqHistory_ {};
    WetEq outputEq_ {};
    float startupGain_ = 0.f;
    std::vector<Sample> neutral_, taps_;
    Geometry geometry_ {};
    std::optional<TheatreImpulse> impulse_;
    Response requested_ = saved, applied_ = saved, preparing_ = saved;
    std::size_t firstInput_ = 0, hostFrame_ = 0, activeBank_ = 0, nextBank_ = 0;
    std::size_t restartDelay_ = 0, resumeFrame_ = 0;
    std::size_t started_ = 0, publication_ = 0, sourceFrames_ = 0, sourceCursor_ = 0, sourceBlocks_ = 0;
    TheatrePower power_ = TheatrePower::on;
    bool doubleRate_ = false, building_ = false, buildTaps_ = false, responseReady_ = false, restarting_ = false;
    bool factoryRack_ = false, inputStarted_ = true;
};

} // namespace rv7000_reference
