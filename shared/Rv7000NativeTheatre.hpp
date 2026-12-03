#pragma once

#include "Rv7000TheatreImpulse.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <span>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define THEATRE_SSE2 1
#endif

namespace rv7000_reference {

// Chronological overlap-add for the native, latency-included MM07 timeline.
// Responses and scratch arrays are allocated during prepare. A bank change only
// affects products launched afterward. Products already in output_ stay there.
class NativeTheatreConvolver {
public:
    static constexpr std::size_t largeSpan = 8192;
    static constexpr std::size_t tapLimit = largeSpan * 6;

    void prepare(std::size_t bankCount) {
        for (std::size_t tier = 0; tier < plans_.size(); ++tier)
            plans_[tier].prepare(partitionSpans[tier]);
        banks_.resize(bankCount);
        for (auto& bank : banks_) {
            bank.length = bank.count = bank.built = 0;
            for (std::size_t part = 0; part < partitions.size(); ++part)
                bank.spectra[part].resize(2 * partitionSpans[partitions[part].tier]);
        }
        packedHistory_.resize(historySpan);
        source_.resize(largeSpan * 2);
        product_.resize(largeSpan * 2);
        input_.resize(largeSpan);
        output_.resize(outputSpan);
        reset(0);
    }

    static std::size_t bankPartitionCount(std::size_t responseLength) noexcept {
        if (responseLength > tapLimit || responseLength <= partitions.front().start)
            return 0;
        return static_cast<std::size_t>(std::ranges::count_if(partitions, [&](Partition part) {
            return part.start < responseLength;
        }));
    }

    // Build into an inactive bank. The response includes the 64 effective-rate
    // latency frames and excludes the final rack EQ. All calls reuse prepare storage.
    bool beginBank(std::size_t index, std::size_t responseLength) noexcept {
        const auto count = bankPartitionCount(responseLength);
        if (index >= banks_.size() || !count || (index == bank_ && banks_[index].ready()))
            return false;
        auto& bank = banks_[index];
        bank.length = responseLength;
        bank.count = count;
        bank.built = 0;
        return true;
    }

    bool buildBankPartition(std::size_t index, std::size_t part, std::span<const Sample> response) noexcept {
        if (index >= banks_.size())
            return false;
        auto& bank = banks_[index];
        if (part != bank.built || part >= bank.count || response.size() != bank.length)
            return false;
        const auto [tier, start] = partitions[part];
        const auto count = std::min(partitionSpans[tier], response.size() - start);
        auto& packed = bank.spectra[part];
        std::ranges::fill(packed, Complex{});
        for (std::size_t tap = 0; tap < count; ++tap) {
            const auto value = response[start + tap];
            packed[tap] = {value.left, value.right};
        }
        plans_[tier].transform(packed, false);
        ++bank.built;
        return true;
    }

    bool loadBank(std::size_t index, std::span<const Sample> response) noexcept {
        if (!beginBank(index, response.size()))
            return false;
        for (std::size_t part = 0; part < bankPartitionCount(response.size()); ++part)
            if (!buildBankPartition(index, part, response))
                return false;
        return true;
    }

    bool selectBank(std::size_t index) noexcept {
        if (index >= banks_.size() || !banks_[index].ready())
            return false;
        if (index != bank_) {
            bank_ = index;
            deferredPart_ = 0;
        }
        return true;
    }

    void reset(std::size_t closePhase) noexcept {
        bank_ = banks_.size();
        frame_ = 0;
        cursor_ = (0u - closePhase) & (largeSpan - 1);
        clearHistory();
    }

    void clearHistory() noexcept {
        std::ranges::fill(input_, 0.f);
        std::ranges::fill(packedHistory_, 0.f);
        std::ranges::fill(output_, Sample{});
        deferredPart_ = 0;
        closed_ = false;
    }

    std::size_t position() const noexcept { return frame_; }

    // Settle all work through the current frame boundary. Callers that advance
    // one block then drain ahead must apply any change due here before settling.
    void closeCurrentFrame() noexcept {
        if (closed_)
            return;
        closed_ = true;
        const auto phase = cursor_ & (largeSpan - 1);
        if (bank_ >= banks_.size() || (phase & (partitionSpans.front() - 1)))
            return;
        const auto& bank = banks_[bank_];
        const auto count = bank.ready() ? bank.count : 0;
        for (std::size_t part = 0; part < std::min(largeTier, count); ++part) {
            if ((phase & (partitionSpans[part] - 1)) == 0) {
                transformInput(part, source_);
                accumulate(bank, part, source_, frame_);
            }
        }

        if (phase == 0 && count > largeTier) {
            transformInput(largeTier, source_);
            const auto start = cursor_ - largeSpan;
            packSpectrum(start);
            cursor_ += largeSpan;
            accumulate(bank, largeTier, source_, frame_);
            if (count > largeTier + 1) {
                deferredPart_ = largeTier + 1;
                deferredSource_ = start;
                deferredOutput_ = frame_ + largeSpan;
                const auto length = bank.length - 64;
                deferredCadence_ = (1u << 26) / std::bit_ceil(largeSpan * (length / largeSpan + 1));
            }
        } else if (deferredPart_ && (phase & (deferredCadence_ - 1)) == 0) {
            unpackSpectrum(deferredSource_);
            accumulate(bank, deferredPart_, source_, deferredOutput_);
            const auto next = deferredPart_ + 1;
            deferredPart_ = next < count ? next : 0;
            deferredSource_ -= 2 * largeSpan;
        }
    }

    void advanceInput(float mono) noexcept {
        if (input_.empty())
            return;
        closeCurrentFrame();
        input_[frame_ & (largeSpan - 1)] = mono;
        packedHistory_[cursor_ & (historySpan - 1)] = mono;
        ++cursor_;
        ++frame_;
        closed_ = false;
    }

    Sample takeRawOutput(std::size_t frame) noexcept {
        if (output_.empty())
            return {};
        auto& queued = output_[frame & (outputSpan - 1)];
        const auto result = queued;
        queued = {};
        return result;
    }

    Sample process(float mono) noexcept {
        const auto frame = frame_;
        advanceInput(mono);
        return takeRawOutput(frame);
    }

private:
    using Complex = std::complex<double>;

    // Four deferred jobs can reach back three packed strides of 2 * largeSpan.
    // Keep enough history for that window, including the current input and spectrum.
    static constexpr std::size_t historySpan = largeSpan * 16;
    static constexpr std::size_t outputSpan = 1u << 15;

    static constexpr std::array<std::size_t, 6> partitionSpans{256, 512, 1024, 2048, 4096, 8192};
    static constexpr std::size_t largeTier = partitionSpans.size() - 1;

    struct Partition {
        std::size_t tier;
        std::size_t start;
    };

    static constexpr std::array<Partition, 10> partitions{{
        {0, 256}, {1, 512}, {2, 1024}, {3, 2048}, {4, 4096},
        {5, 8192}, {5, 16384}, {5, 24576}, {5, 32768}, {5, 40960},
    }};

    struct Bank {
        // A single complex FFT encodes real left and imaginary right samples.
        std::array<std::vector<Complex>, partitions.size()> spectra;
        std::size_t length{};
        std::size_t count{};
        std::size_t built{};

        bool ready() const noexcept { return count && count == built; }
    };

    struct Plan {
        std::vector<std::size_t> reversed;
        std::vector<Complex> forwardRoots;
        std::vector<Complex> inverseRoots;

        void prepare(std::size_t span) {
            const auto size = 2 * span;
            reversed.resize(size);
            forwardRoots.resize(size - 1);
            inverseRoots.resize(size - 1);
            for (std::size_t i = 1; i < size; ++i)
                reversed[i] = (reversed[i >> 1] >> 1) | ((i & 1) * span);
            for (std::size_t half = 1; half < size; half *= 2) {
                const auto step = size / (2 * half);
                for (std::size_t j = 0; j < half; ++j) {
                    const auto angle = -2. * std::numbers::pi * static_cast<double>(j * step)
                        / static_cast<double>(size);
                    const auto root = Complex{std::cos(angle), std::sin(angle)};
                    forwardRoots[half - 1 + j] = root;
                    inverseRoots[half - 1 + j] = std::conj(root);
                }
            }
        }

        void transform(std::span<Complex> buffer, bool inverse) const noexcept {
            const auto size = reversed.size();
            for (std::size_t i = 1; i < size; ++i) {
                const auto other = reversed[i];
                if (i < other)
                    std::swap(buffer[i], buffer[other]);
            }
            const auto& roots = inverse ? inverseRoots : forwardRoots;
            for (std::size_t half = 1; half < size; half *= 2) {
                const auto* stage = roots.data() + half - 1;
                for (std::size_t base = 0; base < size; base += 2 * half) {
                    for (std::size_t j = 0; j < half; ++j) {
                        const auto i = base + j;
#ifdef THEATRE_SSE2
                        auto* a = reinterpret_cast<double*>(&buffer[i]);
                        auto* b = reinterpret_cast<double*>(&buffer[i + half]);
                        const auto top = _mm_loadu_pd(a);
                        const auto bottom = multiply(_mm_loadu_pd(b), _mm_loadu_pd(
                            reinterpret_cast<const double*>(&stage[j])));
                        _mm_storeu_pd(a, _mm_add_pd(top, bottom));
                        _mm_storeu_pd(b, _mm_sub_pd(top, bottom));
#else
                        const auto top = buffer[i];
                        const auto bottom = stage[j] * buffer[i + half];
                        buffer[i] = top + bottom;
                        buffer[i + half] = top - bottom;
#endif
                    }
                }
            }
        }
    };

#ifdef THEATRE_SSE2
    static __m128d multiply(__m128d x, __m128d y) noexcept {
        const auto straight = _mm_mul_pd(x, _mm_unpacklo_pd(y, y));
        const auto crossed = _mm_mul_pd(_mm_shuffle_pd(x, x, 1), _mm_unpackhi_pd(y, y));
        return _mm_add_pd(straight, _mm_xor_pd(crossed, _mm_set_pd(0., -0.)));
    }
#endif

    void transformInput(std::size_t tier, std::span<Complex> target) noexcept {
        const auto span = partitionSpans[tier];
        for (std::size_t i = 0; i < span; ++i)
            target[i] = {input_[(frame_ - span + i) & (largeSpan - 1)], 0.};
        std::fill_n(target.begin() + span, span, Complex{});
        plans_[tier].transform(target, false);
    }

    // Reason writes the real FFT over its physical input history. A short
    // bank skips both this write and that cursor jump. Later deferred reads
    // therefore may see retained time samples where no old FFT was launched.
    void packSpectrum(std::size_t start) noexcept {
        const auto store = [&](std::size_t i, double value) {
            packedHistory_[(start + i) & (historySpan - 1)] = static_cast<float>(value);
        };
        store(0, source_[0].real());
        store(1, source_[largeSpan].real());
        for (std::size_t bin = 1; bin < largeSpan; ++bin) {
            store(2 * bin, source_[bin].real());
            store(2 * bin + 1, source_[bin].imag());
        }
    }

    void unpackSpectrum(std::size_t start) noexcept {
        const auto read = [&](std::size_t i) { return packedHistory_[(start + i) & (historySpan - 1)]; };
        source_[0] = {read(0), 0.};
        source_[largeSpan] = {read(1), 0.};
        for (std::size_t bin = 1; bin < largeSpan; ++bin) {
            source_[bin] = {read(2 * bin), read(2 * bin + 1)};
            source_[2 * largeSpan - bin] = std::conj(source_[bin]);
        }
    }

    void accumulate(const Bank& bank, std::size_t part, std::span<const Complex> input,
                    std::size_t start) noexcept {
        const auto tier = partitions[part].tier;
        const auto size = 2 * partitionSpans[tier];
        const auto& kernel = bank.spectra[part];
        for (std::size_t i = 0; i < size; ++i)
            product_[i] = input[i] * kernel[i];
        plans_[tier].transform(product_, true);
        const auto scale = 1. / static_cast<double>(size);
        for (std::size_t i = 0; i < size; ++i) {
            auto& output = output_[(start + i) & (outputSpan - 1)];
            output.left += static_cast<float>(product_[i].real() * scale);
            output.right += static_cast<float>(product_[i].imag() * scale);
        }
    }

    std::array<Plan, partitionSpans.size()> plans_;
    std::vector<Bank> banks_;
    std::vector<Complex> source_, product_;
    std::vector<float> input_, packedHistory_;
    std::vector<Sample> output_;
    std::size_t deferredPart_{};
    std::size_t deferredSource_{};
    std::size_t deferredOutput_{};
    std::size_t deferredCadence_{};
    std::size_t cursor_{};
    std::size_t frame_{};
    std::size_t bank_{};
    bool closed_{};
};

} // namespace rv7000_reference

#undef THEATRE_SSE2
