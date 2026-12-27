// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace sum {
constexpr int partials = 24;
constexpr int polyphony = 4;
constexpr double tau = 6.283185307179586476925286766559;
constexpr float voiceGain = 0.065f;
constexpr float maxWeightSum = 3.5f; // Four full-scale voices are bounded by 0.91.
using Weights = std::array<float, partials>;
enum class Recipe { sine, square, saw, triangle };

constexpr float coefficient(Recipe recipe, int harmonic) {
    if (harmonic < 1 || harmonic > partials) return 0.f;
    const auto n = static_cast<float>(harmonic);
    const bool odd = harmonic % 2 != 0;
    switch (recipe) {
        case Recipe::sine: return harmonic == 1 ? 1.f : 0.f;
        case Recipe::square: return odd ? 1.f / n : 0.f;
        case Recipe::saw: return 1.f / n; // This phase convention makes a falling ramp.
        case Recipe::triangle: return odd ? ((harmonic % 4 == 1 ? 1.f : -1.f) / (n * n)) : 0.f;
    }
    return 0.f;
}

constexpr Weights recipeWeights(Recipe recipe) {
    Weights result {};
    for (int h = 1; h <= partials; ++h) result[static_cast<std::size_t>(h - 1)] = coefficient(recipe, h);
    return result;
}

inline double frequency(int midi) { return 440.0 * std::exp2((midi - 69) / 12.0); }
inline float nyquistGain(double hz, double rate) {
    if (rate <= 0.0) return 0.f;
    return static_cast<float>(std::clamp((0.5 - hz / rate) / 0.05, 0.0, 1.0));
}

inline Weights activeWeights(const Weights& weights, int through, double fundamental, double rate) {
    Weights result {};
    for (int i = 0; i < std::clamp(through, 0, partials); ++i)
        result[static_cast<std::size_t>(i)] = weights[static_cast<std::size_t>(i)] * nyquistGain(fundamental * (i + 1), rate);
    return result;
}

inline float headroom(const Weights& weights) {
    float absoluteSum = 0.f;
    for (float w : weights) absoluteSum += std::abs(w);
    return maxWeightSum / std::max(maxWeightSum, absoluteSum);
}

// sin((n + 1)t) = 2 cos(t) sin(nt) - sin((n - 1)t).
inline float wave(const Weights& weights, double phase) {
    const auto cos2 = 2.0 * std::cos(phase);
    auto previous = 0.0;
    auto current = std::sin(phase);
    auto value = 0.0;
    for (float w : weights) {
        value += w * current;
        const auto next = cos2 * current - previous;
        previous = current;
        current = next;
    }
    return static_cast<float>(value);
}

inline int nextHarmonic(const Weights& weights, int through) {
    for (int i = std::clamp(through, 0, partials); i < partials; ++i)
        if (std::abs(weights[static_cast<std::size_t>(i)]) > 0.00001f) return i + 1;
    return std::min(partials, through + 1); // Give an empty slot a 1/n starting value.
}

class Oscillator {
public:
    void start(double fundamental, float velocity, double rate) {
        step = tau * fundamental / rate;
        phase = 0.0;
        level = 0.f;
        speed = 1.f / static_cast<float>(rate * 0.006);
        releaseSpeed = 1.f / static_cast<float>(rate * 0.08);
        released = false;
        gain = velocity * voiceGain;
    }
    void release() { released = true; }
    bool active() const { return !released || level > 0.f; }
    float sample(const Weights& weights) {
        level = std::clamp(level + (released ? -releaseSpeed : speed), 0.f, 1.f);
        const auto s = wave(weights, phase) * gain * level;
        phase = std::fmod(phase + step, tau);
        return s;
    }
private:
    double phase = 0.0, step = 0.0;
    float level = 0.f, speed = 0.f, releaseSpeed = 0.f, gain = 0.f;
    bool released = true;
};
} // namespace sum
