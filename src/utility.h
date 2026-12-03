#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>

namespace rhythm {

class Utility {
public:
    struct Controls {
        bool invertLeft, invertRight, bassMono;
        double bassHz, highpassHz, lowpassHz, width, balance, gain, mix;
        bool steep;
    };

    void reset() { *this = {}; }

    void process(std::span<float> left,std::span<float> right,const Controls& c,double sampleRate) {
        const auto bass = coefficient(c.bassHz,sampleRate);
        const auto hp = coefficient(c.highpassHz,sampleRate);
        const auto lp = coefficient(c.lowpassHz,sampleRate);
        const auto steepBass = butterworth(c.bassMono ? c.bassHz : 0.,sampleRate);
        const auto steepHp = butterworth(c.highpassHz,sampleRate);
        const auto steepLp = butterworth(c.lowpassHz,sampleRate);
        const double target = c.steep ? 1. : 0.;
        if (!initialized_) {
            steepMix_ = target;
            initialized_ = true;
        }
        const std::array polarity {c.invertLeft ? -1. : 1.,c.invertRight ? -1. : 1.};
        const std::array balance {1.-std::max(0.,c.balance),1.+std::min(0.,c.balance)};
        const double gainLeft = c.gain * polarity[0] * balance[0];
        const double gainRight = c.gain * polarity[1] * balance[1];
        const double wetGain = .5-.5*std::cos(std::numbers::pi*c.mix);
        const double dryGain = 1.-wetGain*wetGain;
        for (std::size_t i=0; i<left.size(); ++i) {
            const double l = filter(left[i],0,hp,lp,c);
            const double r = filter(right[i],1,hp,lp,c);
            const double legacyMid = .5*(l+r), legacySide = .5*(l-r);
            const double bassSide = follow(bassSide_,legacySide,bass);
            const double filteredL = steepFilter(left[i]*polarity[0]*balance[0],0,steepHp,steepLp);
            const double filteredR = steepFilter(right[i]*polarity[1]*balance[1],1,steepHp,steepLp);
            const double steepMid = .5*(filteredL+filteredR);
            const double side = .5*(filteredL-filteredR);
            const double steepSide = bassFilters_[1].tick(bassFilters_[0].tick(side,steepBass,true),steepBass,true);
            const double legacyWide = c.width*(legacySide-(c.bassMono ? bassSide : 0.));
            const double steepWide = c.width*(c.bassMono ? steepSide : side);
            steepMix_ += std::clamp(target-steepMix_,-1./64.,1./64.);
            const auto dryLeft = static_cast<double>(left[i]), dryRight = static_cast<double>(right[i]);
            const double legacyLeft = std::lerp(dryLeft,(legacyMid+legacyWide)*gainLeft,c.mix);
            const double legacyRight = std::lerp(dryRight,(legacyMid-legacyWide)*gainRight,c.mix);
            const double steepLeft = c.gain*(dryLeft*dryGain+(steepMid+steepWide)*wetGain);
            const double steepRight = c.gain*(dryRight*dryGain+(steepMid-steepWide)*wetGain);
            left[i] = static_cast<float>(std::lerp(legacyLeft,steepLeft,steepMix_));
            right[i] = static_cast<float>(std::lerp(legacyRight,steepRight,steepMix_));
        }
    }

private:
    struct Butterworth {
        double g{}, normalization{};
    };
    static constexpr double damping = std::numbers::sqrt2;
    struct FilterState {
        double s1{}, s2{};
        double tick(double input,Butterworth c,bool highpass) {
            if (c.g == 0.) {
                *this = {};
                return input;
            }
            const double hp = c.normalization*(input-(damping+c.g)*s1-s2);
            const double bp = c.g*hp+s1;
            const double lp = c.g*bp+s2;
            s1 = 2.*bp-s1;
            s2 = 2.*lp-s2;
            if (std::abs(s1) < 1.e-30) s1 = 0.;
            if (std::abs(s2) < 1.e-30) s2 = 0.;
            return highpass ? hp : lp;
        }
    };
    static Butterworth butterworth(double hz,double rate) {
        if (hz <= 0.) return {};
        const auto g = std::tan(std::numbers::pi*std::clamp(hz,1.,.45*rate)/rate);
        return {g,1./(1.+damping*g+g*g)};
    }
    double steepFilter(double signal,std::size_t channel,Butterworth hp,Butterworth lp) {
        // Two 2-pole Butterworth sections form a fourth-order Linkwitz–Riley high-pass.
        auto& stages = steepAudio_[channel];
        const double highpass = stages[1].tick(stages[0].tick(signal,hp,true),hp,true);
        return stages[2].tick(highpass,lp,false);
    }
    static double coefficient(double hz,double rate) {
        return -std::expm1(-2.*std::numbers::pi*std::clamp(hz,1.,.45*rate)/rate);
    }
    static double follow(double& state,double signal,double coefficient) {
        state += coefficient*(signal-state);
        if (std::abs(state) < 1.e-30) state = 0.;
        return state;
    }
    double filter(double signal,std::size_t channel,double hp,double lp,const Controls& c) {
        const double low = follow(low_[channel],signal,hp);
        const double high = c.highpassHz > 0. ? signal-low : signal;
        const double filtered = follow(high_[channel],high,lp);
        return c.lowpassHz > 0. ? filtered : high;
    }
    std::array<double,2> low_ {}, high_ {};
    double bassSide_ {};
    std::array<std::array<FilterState,3>,2> steepAudio_ {};
    std::array<FilterState,2> bassFilters_ {};
    double steepMix_ {};
    bool initialized_ {};
};

}
