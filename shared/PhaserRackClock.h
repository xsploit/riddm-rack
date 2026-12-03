#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace relay {

struct PhaserTempoFrame {
    std::optional<std::int64_t> absoluteTick;
    double stationaryStep = 0.;
    std::optional<std::int64_t> heldSongTick {};

    std::optional<std::int64_t> songTick() const noexcept {
        return absoluteTick ? absoluteTick : heldSongTick;
    }
};

class PhaserRackClock {
public:
    static constexpr int blockSize = 64;

    void beginCallback(double sampleRate, double bpm, bool playing, std::optional<double> beat,
                       int samples, int firstSlice) noexcept {
        if (!std::isfinite(sampleRate) || sampleRate < 8000.)
            sampleRate = 44100.;
        const double milliBpm = std::round(std::clamp(std::isfinite(bpm) && bpm > 0. ? bpm : 120.,1.,999.999) * 1000.);
        const double tickRate = milliBpm * ticksPerQuarter / (60000. * sampleRate);
        stationaryStep_ = ((1. / 60000.) / sampleRate) * milliBpm * (ticksPerQuarter * blockSize);
        playing_ = false;
        stoppedCallback_ = !playing;
        prerollCallback_ = false;
        prerollSamples_ = 0;
        if (!playing || !beat || !std::isfinite(*beat) || tickRate == 0.) {
            if (stoppedCallback_ && anchored_ && firstSlice < samples) {
                reprojectMap(sampleRate,milliBpm,tickRate);
                milliBpm_ = milliBpm;
                sampleRate_ = sampleRate;
            }
            return;
        }

        if (*beat < 0.) {
            prerollCallback_ = true;
            const auto count = std::max<std::int64_t>(0,static_cast<std::int64_t>(samples) - firstSlice);
            const auto extent = (count + blockSize - 1) / blockSize * blockSize;
            const double untilZero = -(*beat) * ticksPerQuarter / tickRate;
            const double silence = std::ceil(std::nextafter(untilZero,0.));
            if (extent == 0 || silence > extent) {
                restartAtZero_ = restartAtZero_ || anchored_;
                anchored_ = false;
                return;
            }
            // The native preroll countdown begins at the host callback's position.
            prerollSamples_ = static_cast<std::int64_t>(silence);
            anchor(0,tickRate);
            restartAtZero_ = false;
        } else if (firstSlice >= samples) {
            return;
        } else {
            const auto host = hostTick(*beat);
            const auto requested = restartAtZero_ && host < 63 ? 0 : host;
            // Seek detection compares at the host callback boundary. The accepted
            // position becomes the start of the next rack slice.
            if (!anchored_ && !restartAtZero_ && *beat == 0. && firstSlice != 0 && prerollClockSamples_ > 0.) {
                // A zero-position callback after preroll can continue the map
                // already running under the stationary transport, rebased at zero.
                const auto prerollEnd = prerollClockSamples_;
                anchor(0,tickRate);
                samplePosition_ = prerollEnd;
                originQ7_ = mapSamples(samplePosition_,sampleRate,milliBpm);
            } else if (!anchored_ || std::abs(requested - roundedTick(callbackPosition(firstSlice))) >= 63) {
                anchor(requested,tickRate);
            } else {
                reprojectMap(sampleRate,milliBpm,tickRate);
            }
            restartAtZero_ = false;
        }
        milliBpm_ = milliBpm;
        sampleRate_ = sampleRate;
        playing_ = true;
    }

    PhaserTempoFrame nextSlice() noexcept {
        lastSlicePosition_ = samplePosition_;
        lastSliceQ7_ = positionQ7_;
        if (!playing_) {
            lastSliceAdvance_ = 0;
            if (prerollCallback_)
                prerollClockSamples_ += blockSize;
            else if (stoppedCallback_ && anchored_) {
                // Hold song time while the same native tempo map keeps running.
                samplePosition_ += blockSize;
                originQ7_ = mapSamples(samplePosition_,sampleRate_,milliBpm_) - positionQ7_;
            }
            std::optional<std::int64_t> held;
            if (prerollCallback_) held = 0;
            else if (stoppedCallback_) held = anchored_ ? roundedTick(positionQ7_) : 0;
            return {{},stationaryStep_,held};
        }

        const auto tick = roundedTick(positionQ7_);
        const auto inactive = std::min<std::int64_t>(prerollSamples_,blockSize);
        prerollSamples_ -= inactive;
        lastSliceAdvance_ = static_cast<int>(blockSize - inactive);
        if (lastSliceAdvance_ > 0) {
            samplePosition_ += lastSliceAdvance_;
            positionQ7_ = std::min(mapSamples(samplePosition_,sampleRate_,milliBpm_) - originQ7_,lastSubtick);
        }
        return {tick,stationaryStep_};
    }

private:
    static constexpr std::int64_t ticksPerQuarter = 15360;
    static constexpr std::int64_t subticksPerTick = 128;
    static constexpr std::int64_t lastTick = std::numeric_limits<std::int32_t>::max();
    static constexpr std::int64_t lastSubtick = lastTick * subticksPerTick;
    static constexpr double lastMappedSubtick = 0x1p52;

    static std::int64_t hostTick(double beat) noexcept {
        return static_cast<std::int64_t>(std::clamp(beat * ticksPerQuarter,0.,static_cast<double>(lastTick)));
    }

    static std::int64_t roundedTick(std::int64_t subtick) noexcept {
        return (subtick + subticksPerTick - 1) / subticksPerTick;
    }

    static std::int64_t mapSamples(double position, double sampleRate, double milliBpm) noexcept {
        if (position <= 0.) return 0;
        // The map finds the first subtick whose upward-rounded sample reaches the cursor.
        const double subtick = (position - 1.) * milliBpm * (ticksPerQuarter * subticksPerTick) / (60000. * sampleRate);
        return static_cast<std::int64_t>(std::min(std::floor(subtick) + 1.,lastMappedSubtick));
    }

    void reprojectMap(double sampleRate, double milliBpm, double tickRate) noexcept {
        if (sampleRate != sampleRate_ || milliBpm != milliBpm_) {
            const auto mappedPosition = positionQ7_ + originQ7_;
            samplePosition_ = std::ceil(static_cast<double>(mappedPosition) / (tickRate * subticksPerTick));
        }
    }

    std::int64_t callbackPosition(int firstSlice) const noexcept {
        if (firstSlice == 0)
            return positionQ7_;
        // The native history stores per-sample changes beginning at the exact
        // slice tick. A newly chosen anchor can lie between two sample positions.
        const int advance = std::max(0,lastSliceAdvance_ - firstSlice);
        const double start = lastSlicePosition_ + 1.;
        const auto delta = mapSamples(start + advance,sampleRate_,milliBpm_)
                         - mapSamples(start,sampleRate_,milliBpm_);
        return std::min(lastSliceQ7_ + delta,lastSubtick);
    }

    void anchor(std::int64_t tick, double tickRate) noexcept {
        positionQ7_ = tick * subticksPerTick;
        samplePosition_ = std::ceil(static_cast<double>(tick) / tickRate);
        originQ7_ = 0;
        prerollClockSamples_ = 0.;
        anchored_ = true;
    }

    double sampleRate_ = 44100.;
    double samplePosition_ = 0.;
    double milliBpm_ = 0.;
    double stationaryStep_ = 0.;
    double lastSlicePosition_ = 0.;
    double prerollClockSamples_ = 0.;
    std::int64_t positionQ7_ = 0;
    std::int64_t lastSliceQ7_ = 0;
    std::int64_t originQ7_ = 0;
    std::int64_t prerollSamples_ = 0;
    int lastSliceAdvance_ = 0;
    bool anchored_ = false;
    bool playing_ = false;
    bool stoppedCallback_ = false;
    bool prerollCallback_ = false;
    bool restartAtZero_ = false;
};

} // namespace relay
