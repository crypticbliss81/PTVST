// Wavetable envelopes of the Tracker CE: shape bank and evaluation, ported from
// core/source/mtWavetableEnvelopes.cpp (MIT, see licenses/LICENSE-TRACKER-CE.txt).
// Shapes 128-255 are the CE's built-in fallbacks; user files from the card are not loaded.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>

namespace ptv {
class WavetableEnvelopes {
    static constexpr int kShapes = 256, kPoints = 128;
    std::unique_ptr<float[]> table_{new float[(size_t)kShapes * kPoints]};

    static float shape_at(int shape, float t)
    {
        constexpr float pi = 3.14159265358979f, two_pi = 2 * pi;
        const int sub = shape % 16;
        switch (shape / 16) {
        case 0: return std::pow(1 - t, 0.5f + sub * 0.45f);
        case 1: {
            if (sub < 8) return std::pow(std::max(0.0f, std::sin(t * pi)), 0.5f + sub * 0.5f);
            float d = (t - (0.1f + (sub - 8) * 0.1f)) / 0.22f;
            return std::exp(-0.5f * d * d);
        }
        case 2: {
            int bounces = 2 + sub % 5;
            float s = t * bounces;
            int b = std::min((int)s, bounces - 1);
            float f = s - b;
            return 4 * f * (1 - f) * std::pow(0.55f, (float)b);
        }
        case 3: {
            static const uint8_t pulses[16] = {2, 2, 3, 3, 4, 4, 6, 6, 8, 8, 12, 12, 16, 16, 8, 16};
            float c = t * pulses[sub];
            return c - std::floor(c) < (sub % 2 ? 0.25f : 0.5f) ? 1.0f : 0.0f;
        }
        case 4: {
            float peak = 0.05f + sub * 0.06f;
            return t < peak ? t / peak : 1 - (t - peak) / (1 - peak);
        }
        case 5: return std::exp(-3.5f * t) * (0.5f + 0.5f * std::cos(two_pi * (2.0f + sub) * t));
        case 6: {
            float m = (sub < 8 ? t * t : std::sqrt(t)) * (3 + sub % 8);
            return (1 - t * 0.6f) * (m - std::floor(m) < 0.4f ? 1.0f : 0.0f);
        }
        case 7: {
            int steps = 2 + sub, cur = std::min((int)(t * steps), steps - 1);
            float y = (float)cur / (float)(steps - 1);
            return sub < 8 ? y : 1 - y;
        }
        case 8: {
            float y = std::fabs(std::sin(t * two_pi * (1 + sub * 0.3f)));
            return (y > 0.6f ? 1.2f - y : y) * 1.4f;
        }
        case 9: {
            unsigned pattern = (0xAA55u ^ (unsigned)(sub * 0x1111)) & 0xffffu;
            return (pattern >> std::min((int)(t * 16), 15)) & 1 ? 1.0f : 0.0f;
        }
        case 10: return t < 0.92f ? std::pow(t / 0.92f, 1.2f + sub * 0.3f) : (1 - t) / 0.08f;
        case 11: {
            float a = (t - 0.25f) / 0.15f, b = (t - 0.75f) / (0.15f + sub * 0.01f);
            return 0.7f * std::exp(-a * a) + (0.5f + sub * 0.03f) * std::exp(-b * b);
        }
        case 12: return t * (0.5f + 0.5f * std::sin(two_pi * (1 + sub * 1.5f) * t * t));
        case 13: return std::exp(-5 * t) * (0.8f + 0.2f * std::sin(two_pi * (10 + sub * 2.0f) * t));
        case 14: {
            uint32_t seed = (uint32_t)(shape * 12345 + (int)(t * 16) * 6789);
            seed = (seed * 1103515245u + 12345u) & 0x7fffffffu;
            return (float)(seed % 1000) / 1000.0f;
        }
        default: return 0.5f * std::sin(t * pi * 0.5f) + 0.5f * std::pow(t, 2 + sub * 0.2f);
        }
    }
    static int nibble(int n) { return n <= 7 ? n : n >= 9 ? n - 16 : 0; }
    static float bend(float x, int amount)
    {
        float k = amount / 9.0f, d = x * 2 * k + 1 - k;
        return std::clamp(d != 0 ? x * (1 + k) / d : x, 0.0f, 1.0f);
    }
    WavetableEnvelopes()
    {
        for (int s = 0; s < kShapes; ++s) for (int i = 0; i < kPoints; ++i)
            table_[(size_t)s * kPoints + i] = std::clamp(shape_at(s, (float)i / (kPoints - 1)), 0.0f, 1.0f);
    }
public:
    // Built on first use. AudioEngine's constructor does that, never the audio thread.
    static const WavetableEnvelopes &get()
    {
        static const WavetableEnvelopes bank;
        return bank;
    }
    // phase 0-1; warp holds Warp X (high nibble) and Warp Y (low nibble). Returns 0-1.
    float eval(float phase, uint8_t shape, uint8_t warp) const
    {
        float p = std::clamp(phase, 0.0f, 1.0f);
        if (int x = nibble(warp >> 4)) p = bend(p, x);
        float at = p * (kPoints - 1);
        int i = std::min((int)at, kPoints - 2);
        const float *t = &table_[(size_t)shape * kPoints];
        float y = t[i] + (at - i) * (t[i + 1] - t[i]);
        int w = nibble(warp & 15);
        return w == -7 ? 1 - y : w ? bend(y, w) : y;
    }
};
} // namespace ptv
