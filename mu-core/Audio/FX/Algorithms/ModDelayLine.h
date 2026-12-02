#pragma once

#include <juce_core/juce_core.h>
#include "Audio/FX/Algorithms/DelayMemory.h"
#include <algorithm>
#include <cmath>
#include <vector>

// A mono circular delay line read with a 4-point cubic Hermite interpolator (fractional delay, smooth when the delay
// moves). Shared by the modulated-delay algorithms (Chorus, Flanger, Pitch Delay). Allocation happens in prepare() only.
namespace mu_audio
{
class ModDelayLine
{
public:
    // The floats a line of `maxSeconds` needs: the delay plus the interpolator's taps.
    static size_t floatsNeeded(double sampleRate, double maxSeconds) noexcept { return (size_t) ((int) (sampleRate * maxSeconds) + 8); }

    // Room for `maxSeconds` of delay plus the interpolator's taps, in `storage` when it is given (at least floatsNeeded),
    // otherwise owned.
    void prepare(double sampleRate, double maxSeconds, juce::Span<float> storage = {})
    {
        size = (int) floatsNeeded(sampleRate, maxSeconds);
        buf.borrow(storage);
        buf.allocate((size_t) size);
        write = 0;
    }

    void clear() noexcept { buf.clear(); write = 0; }

    bool ready() const noexcept { return size > 0; }
    int  capacity() const noexcept { return size; }

    // Store the newest sample; call once per sample after the reads for that sample.
    void push(float x) noexcept
    {
        buf[(size_t) write] = x;
        if (++write >= size) write = 0;
    }

    // The sample `delaySamples` behind the newest one (clamped to the line's range).
    float read(float delaySamples) const noexcept
    {
        // Floor of 2 samples so the Hermite taps never reach the oldest slot; a NaN fails the test and takes the floor.
        if (! (delaySamples >= 2.0f)) delaySamples = 2.0f;
        const float d  = std::min(delaySamples, (float) (size - 4));
        // Whole and fractional delay are split before the write index is involved, so the fraction keeps full precision on a
        // long line (write - d in float quantised it to 1/64 .. 1/8 sample).
        const int   di = (int) d;
        const float fd = d - (float) di;
        int   i1 = write - di - 1;
        float fr = 1.0f - fd;
        if (fr >= 1.0f) { i1 += 1; fr = 0.0f; }
        const float y0 = buf[(size_t) wrap(i1 - 1)], y1 = buf[(size_t) wrap(i1)],
                    y2 = buf[(size_t) wrap(i1 + 1)], y3 = buf[(size_t) wrap(i1 + 2)];
        const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3,
                    c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * fr + c2) * fr + c1) * fr + y1;
    }

private:
    int wrap(int i) const noexcept { while (i < 0) i += size; while (i >= size) i -= size; return i; }

    DelayMemory buf;
    int size = 0, write = 0;
};
}  // namespace mu_audio
