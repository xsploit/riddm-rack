#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace relay {

struct ScreamDriveCoefficients {
    float driveStart = 1.f;
    float driveEnd = 1.f;
    float p1 = 0.f;
    float p2 = 0.f;
    float rateRatio = 1.f;
    float presenceFeed = 0.f;
    float presenceFeedback = 0.f;
    float presenceHistory = 0.f;
    float deEmphasisFeed = 0.f;
    float deEmphasisFeedback = 0.f;
    float deEmphasisHistory = 0.f;
    float dampingFeed = 0.f;
    float dampingFeedback = 0.f;
    float dampingHistory = 0.f;
};

inline std::array<float, 2> overdriveControls(float tone, float presence, float sampleRate) noexcept {
    const float rateRatio = std::min(44100.f / sampleRate, 3.f);
    return {std::min((std::exp(tone * 2.3f) * .1f) * rateRatio, 1.f), (presence * presence) * 8.f};
}

inline std::array<float, 2> tubeControls(float contour, float bias, float sampleRate) noexcept {
    const float rateRatio = std::min(44100.f / sampleRate, 3.f);
    return {std::min((std::exp((1.f - contour) * 2.5f) * .01f) * rateRatio, 1.f), bias};
}

inline std::array<float, 2> distortionControls(float tone, float presence, float sampleRate) noexcept {
    const float rateRatio = std::min(44100.f / sampleRate, 3.f);
    return {std::min((std::exp(tone * 2.3f) * .06f) * rateRatio, 1.f), (presence * presence) * 8.f};
}

inline std::array<float, 2> saturationControls(float tone, float presence, float sampleRate) noexcept {
    const float rateRatio = std::min(44100.f / sampleRate, 3.f);
    return {std::min((std::exp(tone * 2.3f) * .2f) * rateRatio, 2.f), (presence * presence) * 8.f};
}

inline ScreamDriveCoefficients screamDriveCoefficients(float sampleRate) noexcept {
    ScreamDriveCoefficients result;
    result.rateRatio = std::min(44100.f / sampleRate, 3.f);
    const float angle = result.rateRatio * .3f;
    const float d = (.7f - .5f * angle) / (angle + 1.4f);
    result.presenceFeed = .5f - d;
    result.presenceFeedback = d + d;
    result.presenceHistory = (std::cos(angle) * (d + .5f)) * 2.f;

    const float postAngle = result.rateRatio * .12242799997329712f;
    const float postD = (1.6561000347137451f - .5f * postAngle) / (postAngle + 3.3122000694274902f);
    result.deEmphasisFeed = (.5f - postD) * -.5665000081062317f;
    result.deEmphasisFeedback = postD + postD;
    result.deEmphasisHistory = (std::cos(postAngle) * (postD + .5f)) * 2.f;
    return result;
}

inline void configureSaturationDamping(ScreamDriveCoefficients& c, float angle) noexcept {
    c.dampingHistory = (2.f * std::cos(angle)) * std::exp(angle * -.8333333134651184f);
    c.dampingFeedback = std::exp(angle * -1.6666666269302368f);
    c.dampingFeed = (1.f - c.dampingHistory) + c.dampingFeedback;
}

class ScreamDriveChannel {
public:
    void processOverdrive(std::span<float, 64> audio, const ScreamDriveCoefficients& c) noexcept {
        float drive = c.driveStart * .5f;
        const float driveStep = (c.driveEnd - c.driveStart) * .0078125f;
        const float inputRetention = 1.f - c.rateRatio * .06f;
        const float outputRetention = 1.f - c.p1;
        const float presence = c.p2 * c.presenceFeed;
        for (float& sample : audio) {
            const float previousInput = overInput_;
            overInput_ = overInput_ * inputRetention + drive * sample;
            const float edge = overInput_ - previousInput;
            const float filtered = (overPresent_ * c.presenceHistory + edge)
                - overPrevious_ * c.presenceFeedback;
            const float driven = std::clamp(edge + (filtered - overPrevious_) * presence, -10.f, 10.f);
            const float rectified = std::max(overBias_ + 3.f, 0.f) * driven;
            overMix_ = rectified * c.p1 + overMix_ * outputRetention;
            overBias_ = overBias_ * .96f - std::max(std::abs(rectified), .5f) * .12f;
            overPrevious_ = overPresent_;
            overPresent_ = filtered;
            sample = overMix_ * .5f;
            drive += driveStep;
        }
    }

    void processTube(std::span<float, 64> audio, const ScreamDriveCoefficients& c) noexcept {
        float drive = c.driveStart * .5f;
        const float driveStep = (c.driveEnd - c.driveStart) * .0078125f;
        const float contour = 1.f - c.p1;
        const float negativeBias = c.p2 - 1.f;
        for (float& sample : audio) {
            const float previousInput = tubeInput_;
            tubeInput_ = tubeInput_ * contour + drive * sample;
            float t = std::clamp((tubeInput_ - previousInput) * .15f, -.25f, .25f) + .25f;
            t *= t;
            const float curve = ((61.571754455566406f - t * 61.0011100769043f) * t
                - 19.58936882019043f) * t + .998714029788971f;
            const float shaped = curve * std::max(tubeBias_ + 2.f, 0.f);
            const float bias = shaped < 0.f ? negativeBias : c.p2;
            tubeBias_ = tubeBias_ * .9f - (bias * .4f) * shaped;
            sample = shaped * .5f;
            drive += driveStep;
        }
    }

    void processDistortion(std::span<float, 64> audio, const ScreamDriveCoefficients& c) noexcept {
        float drive = c.driveStart;
        const float driveStep = (c.driveEnd - c.driveStart) * .015625f;
        const float inputRetention = 1.f - c.rateRatio * .04f;
        const float outputRetention = 1.f - c.p1;
        const float presence = c.p2 * c.presenceFeed;
        for (float& sample : audio) {
            const float edge = distortion_.highPass(inputRetention, drive * sample);
            const float emphasis = distortion_.updatePresence(edge, c);
            const float saturated = edge + emphasis * presence;
            const float divisor = std::abs(saturated) + .5f;
            const float numerator = saturated > 0.f ? saturated : ((presence + presence) * emphasis + edge) + edge;
            distortionMix_ = (numerator / divisor + sample) * c.p1 + distortionMix_ * outputRetention;
            sample = distortionMix_ * .25f;
            drive += driveStep;
        }
    }

    void processSaturation(std::span<float, 64> audio, const ScreamDriveCoefficients& c) noexcept {
        float drive = c.driveStart;
        const float driveStep = (c.driveEnd - c.driveStart) * .015625f;
        const float inputRetention = 1.f - c.rateRatio * .05f;
        const float presence = c.p2 * c.presenceFeed;
        for (float& sample : audio) {
            const float edge = saturation_.highPass(inputRetention, drive * sample);
            const float shaped = edge + saturation_.updatePresence(edge, c) * presence;
            const float clipped = shaped / (std::abs(shaped) + .1f);
            const float post = (deEmphasis_.current * c.deEmphasisHistory + clipped)
                - deEmphasis_.previous * c.deEmphasisFeedback;
            const float balanced = clipped + (post - deEmphasis_.previous) * c.deEmphasisFeed;
            deEmphasis_.set(post);
            const float first = dampingFirst_.filter(balanced, c);
            const float second = dampingSecond_.filter(first, c);
            sample = second * .25f;
            drive += driveStep;
        }
    }

private:
    struct FilterHistory {
        float current = 0.f;
        float previous = 0.f;

        void set(float next) noexcept {
            previous = current;
            current = next;
        }

        float filter(float sample, const ScreamDriveCoefficients& c) noexcept {
            const float next = (sample * c.dampingFeed + current * c.dampingHistory)
                - previous * c.dampingFeedback;
            set(next);
            return next;
        }
    };

    struct InputHistory {
        FilterHistory presence {};
        float low = 0.f;

        float highPass(float retention, float input) noexcept {
            const float oldLow = low;
            low = oldLow * retention + input;
            return low - oldLow;
        }

        float updatePresence(float sample, const ScreamDriveCoefficients& c) noexcept {
            const float next = (presence.current * c.presenceHistory + sample)
                - presence.previous * c.presenceFeedback;
            const float edge = next - presence.previous;
            presence.set(next);
            return edge;
        }
    };

    float overPresent_ = 0.f;
    float overPrevious_ = 0.f;
    float overInput_ = 0.f;
    float overBias_ = 1.f;
    float overMix_ = 0.f;
    float tubeBias_ = 0.f;
    float tubeInput_ = 0.f;
    InputHistory distortion_ {};
    float distortionMix_ = 0.f;
    InputHistory saturation_ {};
    FilterHistory deEmphasis_ {};
    FilterHistory dampingFirst_ {};
    FilterHistory dampingSecond_ {};
};

} // namespace relay
