#pragma once

#include "Rv7000EditableTheatre.hpp"
#include "Rv7000RackClear.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <optional>
#include <utility>
#include <span>
#include <stdexcept>
#include <vector>

namespace rv7000_reference {

// Stereo-mode insert, for a measured pair of wet FIRs with enough leading silence
// to complete a partition before the first wet output is due.
class TheatreRear {
public:
    void prepare(std::size_t partitionSize, std::span<const float> leftResponse,
                 std::span<const float> rightResponse, int wet,
                 std::span<const float> leftOdd = {}, std::span<const float> rightOdd = {}) {
        if (partitionSize == 0 || (partitionSize & (partitionSize - 1)) != 0 ||
            leftResponse.size() != rightResponse.size() || leftResponse.size() <= partitionSize)
            throw std::invalid_argument("Invalid Theatre Rear FIR geometry");
        const bool polyphase = !leftOdd.empty() || !rightOdd.empty();
        if (polyphase && (partitionSize < 2 || leftOdd.size() != leftResponse.size() ||
                          rightOdd.size() != rightResponse.size()))
            throw std::invalid_argument("Invalid Theatre Rear second phase geometry");
        phaseCount_ = polyphase ? 2 : 1;
        const std::array responses = {std::array{leftResponse, rightResponse}, std::array{leftOdd, rightOdd}};
        auto nonzero = [](float x) { return x != 0.f; };
        for (std::size_t phase = 0; phase < phaseCount_; ++phase)
            for (auto response : responses[phase])
                if (std::ranges::any_of(response.first(partitionSize), nonzero))
                    throw std::invalid_argument("Theatre Rear response starts before the FFT partition");

        editable_.reset();
        partition_ = partitionSize;
        frameCount_ = 2 * partition_;
        partitionCount_ = (leftResponse.size() - 1) / partition_;
        roots_.resize(partition_);
        bitReversal_.resize(frameCount_);
        for (std::size_t i = 0; i < partition_; ++i) {
            const double angle = -2. * std::numbers::pi * static_cast<double>(i) / static_cast<double>(frameCount_);
            roots_[i] = {std::cos(angle), std::sin(angle)};
        }
        for (std::size_t i = 1; i < frameCount_; ++i)
            bitReversal_[i] = (bitReversal_[i >> 1] >> 1) | ((i & 1) * partition_);

        time_.resize(frameCount_);
        fft_.resize(frameCount_);
        for (auto& channel : output_) channel.resize(partition_);
        for (std::size_t phase = 0; phase < phaseCount_; ++phase) {
            inputHistory_[phase].resize(frameCount_ * partitionCount_);
            for (std::size_t channel = 0; channel < 2; ++channel)
                prepareFilter(responses[phase][channel],filter_[phase][channel],0);
        }
        omittedHistory_.clear();
        for (auto& channel : omittedFilter_) channel.clear();
        omittedInputPartitions_ = omittedFirstPartition_ = omittedFilterPartitions_ = 0;
        reset(wet);
    }

    void prepareStartupOmission(std::span<const float> left, std::span<const float> right) {
        if (phaseCount_ != 1 || partition_ != 256 || left.size() != right.size() || left.size() <= partition_)
            throw std::invalid_argument("Invalid Theatre Rear startup response");
        // The factory bank arrives one slice after the first 2048-sample partition closed.
        omittedInputFrames_ = wetAdmissionSlices * EditableTheatre::blockSize + 2048;
        omittedInputPartitions_ = 1 + (omittedInputFrames_ + partition_ - 1) / partition_;
        std::size_t first = partition_;
        while (first < left.size() && left[first] == 0.f && right[first] == 0.f) ++first;
        if (first == left.size()) throw std::invalid_argument("Empty Theatre Rear startup response");
        omittedFirstPartition_ = first / partition_ - 1;
        omittedFilterPartitions_ = (left.size() - 1) / partition_ - omittedFirstPartition_;
        prepareFilter(left,omittedFilter_[0],omittedFirstPartition_);
        prepareFilter(right,omittedFilter_[1],omittedFirstPartition_);
        omittedHistory_.resize(omittedInputPartitions_ * frameCount_);
        startupPartition_ = startupPartitionLimit();
    }

    void enableResponseEdits(std::vector<Sample> neutral, Geometry geometry, int hostRate) {
        editable_.emplace().prepare(std::move(neutral),geometry,hostRate);
    }

    void configureResponse(int decay, int highEq) noexcept {
        if (editable_) editable_->configure(decay,highEq);
    }

    bool hasResponseEdits() const noexcept { return editable_.has_value(); }

    void configurePower(TheatrePower power) noexcept { requestedPower_ = power; }

    void reset(int wet, TheatrePower power = TheatrePower::on, bool factoryRack = false) noexcept {
        effectivePower_ = requestedPower_ = power;
        rackStartupSlices_ = 0;
        deferRackClock_ = false;
        startupPartition_ = startupPartitionLimit();
        if (editable_) editable_->reset(power,factoryRack);
        std::ranges::fill(time_, 0.);
        for (auto& output : output_) std::ranges::fill(output, 0.f);
        cursor_ = 0;
        currentPartition_ = 0;
        validPartitions_ = 0;
        mixCursor_ = 0;
        wetRequested_ = wetTarget_ = wetCurrent_ = gain(wet);
        mixRetention_ = 0.f;
    }

    void resetRack(int wet, TheatrePower power, float rate) noexcept {
        reset(wet,power,true);
        rackStartupSlices_ = rackClearSlices(rate) + wetAdmissionSlices;
        startupPartition_ = 0;
        // The editable processor's clock includes the reference FX input's one-slice delay.
        deferRackClock_ = editable_.has_value();
    }

    void configure(int wet, bool fixedMixPoll) noexcept {
        wetRequested_ = gain(wet);
        if (editable_ || !fixedMixPoll) return;
        applyMix(rackStartupSlices_ > wetAdmissionSlices);
    }

    using Block = std::span<float,EditableTheatre::blockSize>;
    using InputBlock = std::span<const float,EditableTheatre::blockSize>;

    void process(InputBlock left, InputBlock right, Block outLeft, Block outRight, bool inputActive = true) noexcept {
        constexpr auto count = EditableTheatre::blockSize;
        if (partition_ == 0) {
            std::ranges::copy(left,outLeft.begin());
            std::ranges::copy(right,outRight.begin());
            return;
        }
        std::array<Sample,EditableTheatre::blockSize> editableWet;
        const bool live = editable_.has_value();
        const bool clearing = rackStartupSlices_ > wetAdmissionSlices;
        const bool waitingForWet = rackStartupSlices_ > 0;
        const bool defer = clearing && std::exchange(deferRackClock_,false);
        if (waitingForWet) --rackStartupSlices_;
        if (live && !defer && editable_->pollsMixThisBlock()) applyMix(clearing);
        if (clearing) {
            if (live && !defer)
                editable_->processBlock(left.data(),right.data(),editableWet,requestedPower_,inputActive);
            std::ranges::fill(outLeft,1.e-8f);
            std::ranges::fill(outRight,1.e-8f);
            return;
        }
        if (live) {
            const auto power = editable_->processBlock(left.data(),right.data(),editableWet,requestedPower_,inputActive);
            const auto previousPower = std::exchange(effectivePower_,power);
            if (power == TheatrePower::bypass) {
                if (left.data() != outLeft.data()) std::ranges::copy(left,outLeft.begin());
                if (right.data() != outRight.data()) std::ranges::copy(right,outRight.begin());
                return;
            }
            if (power == TheatrePower::off) {
                std::ranges::fill(outLeft,0.f);
                std::ranges::fill(outRight,0.f);
                return;
            }
            if (previousPower != TheatrePower::on) {
                wetCurrent_ = wetTarget_;
                mixRetention_ = 0.f;
            }
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (mixCursor_ == 0 && wetCurrent_ != wetTarget_) {
                wetCurrent_ = (1.f - mixRetention_) * wetTarget_ + mixRetention_ * wetCurrent_;
                if (std::abs(wetCurrent_ - wetTarget_) < 2.e-5f) wetCurrent_ = wetTarget_;
            }
            mixCursor_ = (mixCursor_ + 1) & 63;
            const float dry = 1.f - wetCurrent_;
            const float inputLeft = left[i];
            const float inputRight = right[i];
            const auto wet = live ? editableWet[i] : Sample{output_[0][cursor_],output_[1][cursor_]};
            outLeft[i] = dry <= .001f ? wet.left : inputLeft * dry + wet.left * wetCurrent_;
            outRight[i] = dry <= .001f ? wet.right : inputRight * dry + wet.right * wetCurrent_;
            if (live) continue;
            time_[partition_ + cursor_] = waitingForWet ? 0. : inputLeft + inputRight;
            if (++cursor_ == partition_) {
                finishPartition();
                cursor_ = 0;
            }
        }
    }

private:
    static constexpr int wetAdmissionSlices = 10;
    using Complex = std::complex<double>;

    static float gain(int wet) noexcept { return static_cast<float>(std::clamp(wet, 0, 127)) * (1.f / 127.f); }

    void applyMix(bool clearing) noexcept {
        // The first audible slice starts at the latest mix polled during the clear.
        if (clearing) {
            wetCurrent_ = wetTarget_ = wetRequested_;
            mixRetention_ = 0.f;
            return;
        }
        if (wetTarget_ == wetRequested_) return;
        wetTarget_ = wetRequested_;
        mixRetention_ = std::clamp(1.f - (std::abs(wetCurrent_ - wetTarget_) * .4f) / 2.f, .75f, .9999f);
    }

    void prepareFilter(std::span<const float> response, std::vector<Complex>& filter, std::size_t first) {
        const auto partitions = (response.size() - 1) / partition_;
        filter.resize((partitions - first) * frameCount_);
        for (std::size_t part = first; part < partitions; ++part) {
            std::ranges::fill(fft_, Complex{});
            const auto offset = (part + 1) * partition_;
            const auto count = std::min(partition_, response.size() - offset);
            std::ranges::copy(response.subspan(offset,count),fft_.begin());
            transform(false);
            std::ranges::copy(fft_,filter.begin() + (part - first) * frameCount_);
        }
    }

    std::size_t startupPartitionLimit() const noexcept {
        return omittedFirstPartition_ + omittedFilterPartitions_ + omittedInputPartitions_;
    }

    void transform(bool inverse) noexcept {
        for (std::size_t i = 1; i < frameCount_; ++i) {
            const auto other = bitReversal_[i];
            if (i < other) std::swap(fft_[i], fft_[other]);
        }
        for (std::size_t half = 1; half < frameCount_; half *= 2) {
            const auto step = frameCount_ / (half * 2);
            for (std::size_t j = 0; j < half; ++j) {
                const auto root = inverse ? std::conj(roots_[j * step]) : roots_[j * step];
                for (std::size_t i = j; i < frameCount_; i += half * 2) {
                    const auto top = fft_[i];
                    const auto bottom = fft_[i + half] * root;
                    fft_[i] = top + bottom;
                    fft_[i + half] = top - bottom;
                }
            }
        }
    }

    void finishPartition() noexcept {
        for (std::size_t phase = 0; phase < phaseCount_; ++phase) {
            if (phaseCount_ == 1) {
                std::ranges::copy(time_, fft_.begin());
            } else {
                std::ranges::fill(fft_, Complex{});
                for (std::size_t i = phase; i < frameCount_; i += 2) fft_[i] = time_[i];
            }
            transform(false);
            auto write = inputHistory_[phase].begin() + currentPartition_ * frameCount_;
            std::ranges::copy(fft_, write);
        }
        if (startupPartition_ < omittedInputPartitions_) {
            const auto end = (startupPartition_ + 1) * partition_;
            if (end > omittedInputFrames_) {
                const auto keep = frameCount_ - (end - omittedInputFrames_);
                std::copy_n(time_.begin(),keep,fft_.begin());
                std::fill(fft_.begin() + keep,fft_.end(),Complex{});
                transform(false);
            }
            std::ranges::copy(fft_,omittedHistory_.begin() + startupPartition_ * frameCount_);
        }
        auto nextInput = time_.begin() + partition_;
        std::copy_n(nextInput, partition_, time_.begin());
        validPartitions_ = std::min(validPartitions_ + 1, partitionCount_);

        for (std::size_t channel = 0; channel < 2; ++channel) {
            std::ranges::fill(fft_, Complex{});
            auto history = currentPartition_;
            for (std::size_t part = 0; part < validPartitions_; ++part) {
                for (std::size_t phase = 0; phase < phaseCount_; ++phase) {
                    const auto* signal = inputHistory_[phase].data() + history * frameCount_;
                    const auto* filter = filter_[phase][channel].data() + part * frameCount_;
                    // Real time-domain signals have Hermitian spectra.
                    for (std::size_t i = 0; i <= partition_; ++i) fft_[i] += signal[i] * filter[i];
                }
                history = history == 0 ? partitionCount_ - 1 : history - 1;
            }
            if (startupPartition_ < startupPartitionLimit()) {
                for (std::size_t part = 0; part < omittedFilterPartitions_; ++part) {
                    const auto delay = omittedFirstPartition_ + part;
                    if (startupPartition_ < delay) break;
                    const auto inputPart = startupPartition_ - delay;
                    if (inputPart >= omittedInputPartitions_) continue;
                    const auto* signal = omittedHistory_.data() + inputPart * frameCount_;
                    const auto* filter = omittedFilter_[channel].data() + part * frameCount_;
                    for (std::size_t i = 0; i <= partition_; ++i) fft_[i] -= signal[i] * filter[i];
                }
            }
            for (std::size_t i = 1; i < partition_; ++i) fft_[frameCount_ - i] = std::conj(fft_[i]);
            transform(true);
            const double scale = 1. / static_cast<double>(frameCount_);
            for (std::size_t i = 0; i < partition_; ++i)
                output_[channel][i] = static_cast<float>(fft_[i + partition_].real() * scale);
        }
        if (++currentPartition_ == partitionCount_) currentPartition_ = 0;
        if (startupPartition_ < startupPartitionLimit()) ++startupPartition_;
    }

    std::optional<EditableTheatre> editable_;
    std::size_t partition_ = 0;
    std::size_t phaseCount_ = 1;
    std::size_t frameCount_ = 0;
    std::size_t partitionCount_ = 0;
    std::size_t cursor_ = 0;
    std::size_t currentPartition_ = 0;
    std::size_t validPartitions_ = 0;
    std::size_t startupPartition_ = 0;
    std::size_t omittedInputFrames_ = 0;
    std::size_t omittedInputPartitions_ = 0;
    std::size_t omittedFirstPartition_ = 0;
    std::size_t omittedFilterPartitions_ = 0;
    unsigned mixCursor_ = 0;
    int rackStartupSlices_ = 0;
    bool deferRackClock_ = false;
    float wetCurrent_ = 0.f;
    float wetTarget_ = 0.f;
    float wetRequested_ = 0.f;
    float mixRetention_ = 0.f;
    TheatrePower requestedPower_ = TheatrePower::on, effectivePower_ = TheatrePower::on;
    std::vector<Complex> roots_, fft_;
    std::array<std::vector<Complex>,2> omittedFilter_;
    std::vector<Complex> omittedHistory_;
    std::vector<std::size_t> bitReversal_;
    std::vector<double> time_;
    std::array<std::vector<Complex>, 2> inputHistory_;
    std::array<std::array<std::vector<Complex>, 2>, 2> filter_;
    std::array<std::vector<float>, 2> output_;
};

} // namespace rv7000_reference
