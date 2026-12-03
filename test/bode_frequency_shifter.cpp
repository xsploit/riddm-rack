#include "../shared/BodeFrequencyShifter.hpp"

#include <complex>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

using Shifter = rhythm::BodeFrequencyShifter;
using Stereo = std::array<std::vector<float>, 2>;

static void require(bool passed, const char* message) {
    if (!passed) throw std::runtime_error(message);
}

static double amplitude(const std::vector<float>& audio, int rate, double hz) {
    std::complex<double> sum;
    for (int n = 0; n < rate; ++n) {
        const double phase = -2. * std::numbers::pi * hz * n / rate;
        sum += static_cast<double>(audio[audio.size() - rate + n]) * std::polar(1., phase);
    }
    return 2. * std::abs(sum) / rate;
}

static Stereo tone(int rate, double frequency) {
    Stereo audio;
    for (auto& lane : audio) {
        lane.resize(2 * rate);
        for (int n = 0; n < 2 * rate; ++n)
            lane[n] = static_cast<float>(.25 * std::sin(2. * std::numbers::pi * frequency * n / rate));
    }
    return audio;
}

static void render(Shifter& shifter, Stereo& audio, const Shifter::Controls& c, std::size_t quantum = 97) {
    for (std::size_t n = 0; n < audio[0].size(); n += quantum) {
        const auto count = std::min(quantum, audio[0].size() - n);
        shifter.processBlock(std::span(audio[0]).subspan(n, count), std::span(audio[1]).subspan(n, count), c, 120.);
    }
}

int main() {
    Shifter shifter;
    for (int rate : {44100, 48000, 96000}) {
        shifter.prepare(rate);
        Shifter::Controls c;
        c.rangeHz = 100.; c.shift = 1.;
        for (auto spec : {std::array {-1., 1., 1., 0., 1., 0.}, {1., 1., 0., 1., 0., 1.},
                          {0., 1., 1., 0., 0., 1.}, {0., .5, .75, .25, .25, .75},
                          {.5, 1., .5, .5, 0., 1.}, {0., 0., .5, .5, .5, .5}}) {
            c.direction = spec[0]; c.width = spec[1];
            auto audio = tone(rate, 1000.);
            shifter.reset();
            render(shifter, audio, c);
            for (int lane = 0; lane < 2; ++lane) {
                const double down = amplitude(audio[lane], rate, 900.);
                const double up = amplitude(audio[lane], rate, 1100.);
                // Native 2.1.1 at 48 kHz has .25152 amplitude on an isolated
                // sideband with .25119 input. Test its routing and gain law.
                require(std::abs(down - .25 * spec[2 + 2 * lane]) < .002, "down sideband gain");
                require(std::abs(up - .25 * spec[3 + 2 * lane]) < .002, "up sideband gain");
            }
        }
        auto dry = tone(rate, 440.);
        auto audio = dry;
        shifter.reset(); c.mix = 0.; render(shifter, audio, c);
        require(audio == dry, "dry bypass");
        shifter.reset(); c.mix = 1.; c.shift = 0.; c.feedback = .5; c.sync = true; c.delayBeats = .125;
        audio = {std::vector<float>(rate), std::vector<float>(rate)};
        audio[0][0] = .25f;
        auto withoutFeedback = audio;
        render(shifter, audio, c);
        shifter.reset(); c.feedback = 0.; render(shifter, withoutFeedback, c);
        const int delay = static_cast<int>(std::round(rate * .0625));
        double repeatPeak = 0.;
        for (int n = 0; n < rate; ++n) {
            const double difference = std::abs(audio[0][n] - withoutFeedback[0][n]);
            if (n < delay - 1) require(difference < 1.e-7, "early feedback");
            if (n >= delay && n < delay + rate / 100) repeatPeak = std::max(repeatPeak, difference);
            require(audio[1][n] == 0.f, "channel isolation");
        }
        require(repeatPeak > .02, "missing tempo-synced repeat");
        c.feedback = 1.; c.blur = 1.; c.shift = -1.; c.monoInput = true;
        audio = tone(rate, 300.);
        for (auto& x : audio[0]) x *= 16.f;
        audio[1][0] = std::numeric_limits<float>::quiet_NaN();
        shifter.reset(); auto reference = audio;
        render(shifter, audio, c, 79);
        shifter.reset(); render(shifter, reference, c, 512);
        require(reference == audio, "callback partitioning or reset");
        for (const auto& lane : audio) for (float v : lane)
            require(std::isfinite(v) && std::abs(v) < 20.f, "bounded feedback");
        std::cout << rate << " Hz: sideband routing, gain, tempo delay, dry, feedback and reset passed\n";
    }
}
