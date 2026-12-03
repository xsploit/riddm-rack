#include "waves.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace relay {
namespace {
constexpr double tau = 2 * std::numbers::pi;
constexpr std::array<int, WaveBank::bandCount> harmonics {1, 2, 4, 8, 16, 32};

double strength(int wave, int harmonic, double t) {
    const double h = harmonic;
    const auto peak = [h](double center, double width) {
        const double x = (h - center) / width;
        return std::exp(-x*x);
    };
    switch (wave) {
        case 0: return std::sin(std::numbers::pi * h * (0.10 + 0.42*t)) / h;
        case 1: return std::pow(h,-(0.67 + 1.60*t));
        case 2: return (0.12 + 1.55*peak(2.1+11.5*t,1.10+0.8*t)) / std::sqrt(h);
        case 3: return (harmonic == 1 ? 0.65 : 0.0)
            + (0.79*peak(3,0.63) + 0.45*peak(7,0.75) + 0.27*peak(13,1.40))*std::exp(-h*t*0.32);
        case 4: return (0.44 + 0.56*std::cos(h*(0.30 + 1.24*t))) / h;
        case 5: return (harmonic % 2 ? 1.08 : 0.22) * (0.06 + peak(4.0 + 14*t,3.0)) / std::sqrt(h);
        case 6: return (0.15 + 0.9*peak(2.0 + 4.0*t,0.96) + 0.75*peak(7.5 + 8.0*t,1.5)) / std::sqrt(h);
        default: return (0.10 + peak(3 + 11*t,1.6) + 0.36*peak(12 + 10*t,1.8)) * std::cos(h*h*0.42) / std::sqrt(h);
    }
}

int mixQ15(int first, int second, int fraction) {
    return first + (((second - first) * fraction) >> 15);
}
} // namespace

WaveBank::WaveBank() {
    using Harmonics = std::array<std::array<double, period>, harmonics.back()>;
    Harmonics sine {};
    Harmonics cosine {};
    for (int harmonic = 1; harmonic <= harmonics.back(); ++harmonic) {
        for (int i = 0; i < period; ++i) {
            const double angle = tau * harmonic * i / period;
            sine[harmonic - 1][i] = std::sin(angle);
            cosine[harmonic - 1][i] = std::cos(angle);
        }
    }

    for (int wave = 0; wave < waveCount; ++wave) {
        for (int frame = 0; frame < grainCount; ++frame) {
            const double position = static_cast<double>(frame) / (grainCount-1);
            std::array<double, period> sum {};
            int band = 0;
            for (int harmonic = 1; harmonic <= harmonics.back(); ++harmonic) {
                const double weight = strength(wave, harmonic, position);
                const double phase = wave < 2 ? 0.0 : 0.13 * harmonic * std::sin(wave*tau/7.0);
                const double a = weight * std::cos(phase);
                const double b = weight * std::sin(phase);
                for (int i = 0; i < period; ++i)
                    sum[i] += a * sine[harmonic - 1][i] + b * cosine[harmonic - 1][i];
                if (harmonic != harmonics[band]) continue;
                double peak = 0.21;
                for (auto value : sum)
                    peak = std::max(peak, std::abs(value));
                for (int i = 0; i < period; ++i)
                    data_[wave][band][frame][i] = static_cast<std::int16_t>(std::lround(sum[i] * 29500.0 / peak));
                ++band;
            }
        }
    }
}

const WaveBank& WaveBank::get() {
    static const WaveBank bank;
    return bank;
}

int WaveBank::bandFor(double sampleRate, float hz) {
    int band = bandCount - 1;
    while (band > 0 && hz * harmonics[band] > sampleRate * 0.42)
        --band;
    return band;
}

float WaveBank::sample(int wave, int band, float position, float phase) const {
    const int grain = std::clamp(static_cast<int>(position), 0, grainCount - 1);
    const int nextGrain = std::min(grain + 1, grainCount - 1);
    const int blend = std::clamp(static_cast<int>((position - grain) * 32768.f), 0, 32767);
    const float read = (phase - std::floor(phase)) * period;
    const int i = static_cast<int>(read) & (period - 1);
    const int next = (i + 1) & (period - 1);
    const int fraction = static_cast<int>((read - static_cast<int>(read)) * 32768.f);
    const auto& a = data_[wave][band][grain];
    const auto& b = data_[wave][band][nextGrain];
    const int first = mixQ15(a[i], a[next], fraction);
    const int second = mixQ15(b[i], b[next], fraction);
    return static_cast<float>(mixQ15(first, second, blend)) * (1.f / 32768.f);
}
} // namespace relay
