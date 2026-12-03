#pragma once

#include <algorithm>
#include <array>
#include <vector>

namespace rv7000_reference {

// Early reflections and the post-sum tone filter. The caller provides the
// independent late network's stereo stream and the Room control coefficients.
class RoomEarly {
public:
    static constexpr int groupSize = 4;
    using Audio = std::array<std::array<float,groupSize>,2>;

    struct Tap {
        int delay;
        float retention;
        float input;
    };

    struct Controls {
        std::array<int,2> ringSpan;
        std::array<std::array<Tap,4>,2> taps;
        float toneRetention, toneInput, toneDirect;
    };

    void prepare(std::array<int,2> capacity) {
        for (std::size_t channel = 0; channel < rings_.size(); ++channel)
            rings_[channel].resize(capacity[channel]);
        reset();
    }

    void reset() {
        for (auto& ring : rings_) std::fill(ring.begin(),ring.end(),1.e-8f);
        resetHeads();
    }

    void resetHeads() noexcept {
        write_ = {};
        tone_ = {};
        filter_ = {};
    }

    std::array<float,groupSize> lateInput(int delay, const std::array<int,2>& spans) const {
        std::array<float,groupSize> sum {};
        for (std::size_t channel = 0; channel < rings_.size(); ++channel) {
            const int span = spans[channel];
            int read = write_[channel] - delay;
            if (read < 0) read += span;
            for (auto& sample : sum) {
                sample += rings_[channel][read];
                if (++read >= span) read = 0;
            }
        }
        return sum;
    }

    Audio process(const Audio& input, const Audio& late, const Controls& controls) {
        auto output = late;
        for (std::size_t channel = 0; channel < output.size(); ++channel) {
            for (std::size_t tap = 0; tap < filter_[channel].size(); ++tap) {
                const auto& settings = controls.taps[channel][tap];
                const std::size_t source = tap / 2;
                const int span = controls.ringSpan[source];
                int read = write_[source] - settings.delay;
                if (read < 0) read += span;
                auto& filtered = filter_[channel][tap];
                for (auto& sample : output[channel]) {
                    filtered = settings.input * rings_[source][read] + settings.retention * filtered;
                    sample += filtered;
                    if (++read >= span) read = 0;
                }
            }
            auto& tone = tone_[channel];
            for (auto& sample : output[channel]) {
                tone = controls.toneRetention * tone + controls.toneInput * sample;
                sample = controls.toneDirect * sample + tone;
            }
        }
        for (std::size_t channel = 0; channel < input.size(); ++channel) {
            auto& write = write_[channel];
            for (float sample : input[channel]) {
                rings_[channel][write] = sample;
                if (++write >= controls.ringSpan[channel]) write = 0;
            }
        }
        return output;
    }

private:
    std::array<std::vector<float>,2> rings_;
    std::array<int,2> write_ {};
    std::array<float,2> tone_ {};
    std::array<std::array<float,4>,2> filter_ {};
};

} // namespace rv7000_reference
