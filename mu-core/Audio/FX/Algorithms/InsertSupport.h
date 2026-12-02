#pragma once

#include <cmath>
#include <cstdint>

namespace mu_audio::insert_support
{
// A knob value that is NaN or infinite falls back to its default.
inline float finiteOr(float v, float fallback) noexcept { return std::isfinite(v) ? v : fallback; }

// A non-finite sample is taken as silence, so one bad value cannot latch in a feedback loop or filter state.
inline float sane(float v) noexcept { return std::isfinite(v) ? v : 0.0f; }

// A state that has decayed to nothing is set to zero, so it never falls into the slow denormal range.
inline float flush(float v) noexcept { return std::abs(v) < 1.0e-20f ? 0.0f : v; }

// A per-insert noise source: xorshift32 (Marsaglia 2003). Seeded from the layer slot so two layers do not produce the same
// sequence, restarted by reset() so a reset insert equals a fresh one, and advanced once per call (never per block), so the
// output does not depend on the block size.
struct Xorshift32
{
    void seed(int slotIndex) noexcept
    {
        state = 0x9E3779B9u * (uint32_t) (slotIndex + 1) + 0x7F4A7C15u;
        if (state == 0) state = 1u;
        next();   // the first output of a weak seed is poorly mixed; discard it
    }
    uint32_t next() noexcept
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    float uniform() noexcept { return (float) (next() >> 8) * (1.0f / 16777216.0f); }   // 0 <= u < 1
    float bipolar() noexcept { return uniform() * 2.0f - 1.0f; }                         // -1 <= u < 1

    uint32_t state = 1u;
};

// An LFO wave of a phase in turns: 0 Sine, 1 Triangle, 2 Square (rounded over about 2 ms so it does not click). All three are in
// phase (rising through 0 at phase 0, peak at a quarter turn), and a shape change crossfades over 5 ms, so switching shape does
// not jump the wave. One instance per wave that runs (its square rounding and fade are state).
struct ShapedWave
{
    void prepare(double sampleRate) noexcept
    {
        sqCoeff = 1.0f - (float) std::exp(-1.0 / (0.002 * sampleRate));
        fadeLen = (int) (0.005 * sampleRate) > 1 ? (int) (0.005 * sampleRate) : 1;
        reset();
    }
    void reset() noexcept { sq = 0.0f; shape = -1; fadeLeft = 0; }

    float next(double phase, int newShape) noexcept
    {
        const float ph = (float) (phase - std::floor(phase));
        sq += ((ph < 0.5f ? 1.0f : -1.0f) - sq) * sqCoeff;   // the rounded square runs always, so switching to it is continuous
        if (shape < 0) shape = newShape;
        if (newShape != shape) { oldShape = shape; shape = newShape; fadeLeft = fadeLen; }
        float w = value(shape, ph);
        if (fadeLeft > 0)
        {
            const float t = (float) fadeLeft / (float) fadeLen;   // share of the old shape, 1 -> 0
            w += (value(oldShape, ph) - w) * t;
            --fadeLeft;
        }
        return w;
    }

private:
    float value(int s, float ph) const noexcept
    {
        if (s == 1)
        {
            float t = ph + 0.25f;   // a quarter turn on, so the triangle rises through 0 at phase 0 as the sine does
            if (t >= 1.0f) t -= 1.0f;
            return t < 0.5f ? 4.0f * t - 1.0f : 3.0f - 4.0f * t;
        }
        if (s == 2) return sq;
        return std::sin(6.283185307179586f * ph);
    }

    float sq = 0.0f, sqCoeff = 1.0f;
    int   shape = -1, oldShape = 0, fadeLeft = 0, fadeLen = 1;
};
}  // namespace mu_audio::insert_support
