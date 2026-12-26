// SPDX-License-Identifier: AGPL-3.0-only
#include "Additive.h"
#include <cstdlib>
#include <iostream>

namespace {
void check(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}
bool near(double a, double b, double tolerance = 1.e-6) { return std::abs(a - b) <= tolerance; }

double sineAmplitude(const sum::Weights& weights, int harmonic) {
    constexpr int points = 2048;
    double sum = 0.0;
    for (int i = 0; i < points; ++i) {
        const auto phase = i * sum::tau / points;
        sum += sum::wave(weights, phase) * std::sin(harmonic * phase);
    }
    return 2.0 * sum / points;
}
}

int main() {
    using namespace sum;
    const auto sine = recipeWeights(Recipe::sine);
    const auto square = recipeWeights(Recipe::square);
    const auto saw = recipeWeights(Recipe::saw);
    const auto triangle = recipeWeights(Recipe::triangle);
    check(near(frequency(69), 440.0) && near(frequency(57), 220.0), "MIDI tuning");
    check(coefficient(Recipe::saw, 0) == 0.f && coefficient(Recipe::saw, partials + 1) == 0.f, "recipe bounds");
    check(near(sine[0], 1.0) && near(sine[1], 0.0), "default is a single sine");
    check(square[1] == 0.f && near(square[2], 1.0 / 3.0) && near(square[22], 1.0 / 23.0), "square uses odd harmonics at 1/n");
    check(near(saw[1], 0.5) && near(saw[23], 1.0 / 24.0), "saw uses all harmonics at 1/n");
    check(triangle[1] == 0.f && near(triangle[2], -1.0 / 9.0) && near(triangle[4], 1.0 / 25.0), "triangle uses odd harmonics at signed 1/n squared");
    for (const auto& weights : { sine, square, saw, triangle }) {
        for (int h = 1; h <= partials; ++h)
            check(near(sineAmplitude(weights, h), weights[static_cast<std::size_t>(h - 1)]), "rendered Fourier coefficient matches recipe including sign");
        check(near(sineAmplitude(weights, partials + 1), 0.0), "no unexpected additional harmonic");
    }
    const auto limited = activeWeights(saw, 3, 400.0, 48000.0);
    check(near(limited[2], 1.0 / 3.0) && limited[3] == 0.f, "stack limit masks later harmonics");
    check(nextHarmonic(square, 1) == 3 && nextHarmonic(square, 3) == 5 && nextHarmonic(sine, 1) == 2, "one press adds the next nonzero harmonic, or seeds an empty stack");
    check(near(nyquistGain(10800, 24000), 1.0) && near(nyquistGain(11400, 24000), 0.5) && nyquistGain(12000, 24000) == 0.f, "Nyquist taper");
    check(near(activeWeights(saw, partials, 4000.0, 48000.0)[5], 0.0), "no aliased 6th partial");
    check(near(headroom(saw), 3.5 / 3.775958, 1.e-5) && near(headroom(square), 1.0), "headroom only scales large sums");
    const auto stepHeight = tau / 8.0;
    auto overshoot = 0.f;
    for (int i = 0; i < 240; ++i)
        overshoot = std::max(overshoot, wave(square, (tau / 24.0) * i / 240.0));
    check(overshoot / stepHeight > 1.15 && overshoot / stepHeight < 1.21, "Gibbs overshoot remains visible at 23 harmonics");
    constexpr double rate = 48000.0;
    Oscillator voice;
    check(!voice.active(), "idle at construction");
    voice.start(frequency(69), 1.f, rate);
    float peak = 0.f;
    for (int i = 0; i < 48000; ++i) peak = std::max(peak, std::abs(voice.sample(sine)));
    check(near(peak, voiceGain, 1.e-5) && voice.active(), "held sine has stable peak level");
    voice.release();
    for (int i = 0; i < 4000; ++i) voice.sample(sine);
    check(!voice.active(), "release tail terminates");
    std::cout << "Additive DSP tests passed\n";
}
