#pragma once

#include "ScreamTape.hpp"

namespace relay {

struct FeedbackDamageChannel {
    std::array<float,512> delay {};
    unsigned position = 0;
    float inputDc = 0.f;
    float follower = 0.f;
    float low = 0.f;
    float band = 0.f;

    void process(std::span<float,64> block, const ScreamDamageCoefficients& c, float p1, float p2, float ratio) {
        const int delaySamples = static_cast<int>(p1);
        const float speed = ratio * .1f;
        const float followerRetention = 1.f - speed;
        const float followerFeed = speed * 3.f;
        const float inputRetention = 1.f - ratio * .01f;
        const float threshold = 128.f / c.driveEnd + 10.f;
        for (auto& x : block) {
            const float input = x * 300.f;
            follower = std::abs(input) * followerFeed + follower * followerRetention;
            const float loop = (follower + 2.f) * delay[(position - delaySamples) & 511u] + input;
            const float normalized = loop / (std::abs(loop) + threshold);
            const float next = normalized + inputRetention * inputDc;
            low += p2 * band;
            const float ac = next - inputDc;
            delay[position] = low;
            band += ((ac - low) - band * .8f) * p2;
            x = ac * .25f;
            inputDc = next;
            position = (position + 1) & 511u;
        }
    }
};

struct ModulationDamageChannel {
    float follower = 0.f;
    float low = 0.f;
    float band = 0.f;

    void process(std::span<float,64> block, const ScreamDamageCoefficients& c, float p1, float p2) {
        float drive = c.driveStart;
        const float step = (c.driveEnd - c.driveStart) * .015625f;
        for (auto& x : block) {
            const float driven = drive * x;
            drive += step;
            const float magnitude = std::abs(driven);
            follower = (magnitude - follower) * (magnitude > follower ? .01f : .001f) + follower;
            low += p2 * band;
            band += ((driven / (follower + .01f) - low) - p1 * band) * p2;
            const float mixed = driven * band;
            x = (mixed / (std::abs(mixed) + .25f)) * .25f;
        }
    }
};

struct WarpChannel {
    float follower = 1.f;
    float previous = 0.f;
    void process(std::span<float,64> block, const ScreamDamageCoefficients& c, float p1, float p2, float ratio) {
        const float retention = 1.f - ratio * .01f;
        float drive = c.driveStart;
        const float step = (c.driveEnd - c.driveStart) * .015625f;
        for (auto& x : block) {
            const float driven = drive * x;
            drive += step;
            follower += (std::abs(driven) - follower) * p1;
            const float adjusted = driven / (follower + .5f);
            const float shaped = 1.f / ((adjusted + p2) * adjusted + 1.f);
            const float next = (shaped + retention * previous) - 1.f;
            x = next - previous;
            previous = next;
        }
    }
};

struct DigitalChannel {
    int phase = 0;
    float delta = 0.f;
    float previous = 0.f;
    void process(std::span<float,64> block, const ScreamDamageCoefficients& c, float p1, float p2, float ratio) {
        const float retention = 1.f - ratio * .001f;
        const float inverseResolution = 1.f / p1;
        const int interval = static_cast<int>(p2);
        float drive = c.driveStart;
        const float step = (c.driveEnd - c.driveStart) * .015625f;
        for (auto& x : block) {
            phase += interval;
            if (phase > 65535) {
                phase &= 65535;
                const float scaled = std::clamp(drive * x,-1.f,1.f) * p1;
                drive += step;
                const int detent = static_cast<int>(scaled + (scaled > 0.f ? .5f : -.5f));
                const float next = static_cast<float>(detent) * inverseResolution + previous * retention;
                delta = next - previous;
                previous = next;
            }
            x = delta * .25f;
        }
    }
};

struct ResonantDamageChannel {
    float low = 0.f;
    float band = 0.f;
    float dc = 0.f;
    float first = 0.f;
    float firstPrevious = 0.f;
    float second = 0.f;
    float secondPrevious = 0.f;
    void process(std::span<float,64> block, const ScreamDamageCoefficients& c, float corner, float ratio) {
        const float retention = 1.f - ratio * .05f;
        float drive = c.driveStart;
        const float step = (c.driveEnd - c.driveStart) * .015625f;
        for (auto& x : block) {
            const float input = drive * x;
            drive += step;
            const float prevDc = dc;
            dc = dc * retention + input;
            const float ac = dc - prevDc;
            low += corner * band;
            band += ((ac - low) - band * .15f) * corner;
            const float colored = ac + band;
            const float shaped = colored / (std::abs(colored) + .1f);
            const float nextFirst = (shaped * c.feed + c.historyWeight * first) - c.feedback * firstPrevious;
            const float nextSecond = (c.historyWeight * second + c.feed * nextFirst) - c.feedback * secondPrevious;
            firstPrevious = first;
            first = nextFirst;
            secondPrevious = second;
            second = nextSecond;
            x = second * .25f;
        }
    }
};

} // namespace relay
