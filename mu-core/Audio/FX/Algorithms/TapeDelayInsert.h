#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include "DelayMemory.h"
#include "InsertSupport.h"
#include <cmath>
#include <vector>

// insertAlgo = 15. Tape delay (Echoplex / Space Echo character): a delay line whose repeats are re-recorded through a
// worn tape path, so each pass gets darker, thinner in the lows, softly compressed and slightly unsteady.
//   - Time     the head spacing, 20 ms..1 s. It is glided (not jumped), so turning it bends the pitch of the repeats as
//              changing the tape speed does. With the insert's Sync on it is 1..16 sixteenth notes of the tempo instead
//              (the knob's range in sixteen equal steps), glided the same way.
//   - Feedback repeats; above 100 % the loop runs away but the tape saturation holds it (self-oscillation).
//   - Mix      dry/wet crossfade.
//   - Wear     how old the tape is: wow and flutter depth, saturation, and a lower loop treble cut.
// The loop: delayed -> low cut (~90 Hz, also blocks DC) -> two-pole treble cut (9 kHz fresh, 2.5 kHz worn) -> tanh
// saturation -> back to the input. Wow (~0.6 Hz) and flutter (~7 Hz plus a little random drift) wobble the read position,
// read with a 4-point cubic Hermite interpolator. As on a real machine the wobble is the tape's own motion, so its depth is a
// fixed time (about 1 ms of wow and 0.07 ms of flutter at Wear 100 %, roughly +-0.4 % and +-0.3 % of pitch) whatever the delay.
class TapeDelayInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int) override
    {
        sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        size = lineSize(sr);
        mem.allocate(2 * (size_t) size);   // both channels, in the lent block when there is one
        line[0] = mem.data();
        line[1] = mem.data() + size;
        fb.reset(sr, 0.02);
        mix.reset(sr, 0.02);
        reset();
    }

    size_t sharedMemoryNeeded(double sampleRate) const override
    {
        return 2 * (size_t) lineSize(sampleRate > 0.0 ? sampleRate : 44100.0);
    }
    void useSharedMemory(juce::Span<float> memory) override { mem.borrow(memory); }

    void reset() override
    {
        mem.clear();
        write = 0;
        for (int c = 0; c < 2; ++c) { hpState[c] = lp1[c] = lp2[c] = 0.0f; drift[c] = 0.0f; }
        wowPhase = 0.0f; flutterPhase = 0.0f;
        rng[0] = 0x9e3779b9u; rng[1] = 0x7f4a7c15u;
        driftCount = 0; driftTarget[0] = driftTarget[1] = 0.0f;   // a reset slot renders as a fresh one
        started = false;   // the next block takes its Time and levels as they are, with no glide from a stale value
        fb.setCurrentAndTargetValue(0.0f);
        mix.setCurrentAndTargetValue(0.0f);
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& /*grOut*/) override
    {
        if (mem.empty()) return;
        const int nChState = juce::jmin(nCh, 2);   // state for two channels; extra channels pass through
        // Slot 0 = Time 20..1000 ms (log), 1 = Feedback 0..110 %, 2 = Mix 0..100 %, 3 = Wear 0..100 %.
        // Each through finiteOr: a NaN passes jlimit and a NaN delay would send the wrap loops round billions of times.
        using mu_audio::insert_support::finiteOr;
        const float timeMs = juce::jlimit(20.0f, 1000.0f, finiteOr(insertSlot(p, 0), 250.0f));
        const float fbAmt  = juce::jlimit(0.0f, 1.1f, finiteOr(insertSlot(p, 1), 0.0f) * 0.01f);
        const float mixAmt = juce::jlimit(0.0f, 1.0f, finiteOr(insertSlot(p, 2), 0.0f) * 0.01f);
        const float wear   = juce::jlimit(0.0f, 1.0f, finiteOr(insertSlot(p, 3), 0.0f) * 0.01f);

        float targetDelay = timeMs * 0.001f * (float) sr;
        if (p.insertSync)
        {
            // Sync: n sixteenth notes at the tempo, held inside the line for tempos slower than 60 bpm.
            const int n = mu_ui::insertSyncStepFromNorm(p.insertParam[0]);
            targetDelay = juce::jmin((float) (n * mu_ui::insertSixteenthSeconds(tempoBpm) * sr), (float) (size - 24));
        }
        if (! started)
        {
            timeSmoothed = targetDelay; started = true;
            fb.setCurrentAndTargetValue(fbAmt); mix.setCurrentAndTargetValue(mixAmt);
        }
        fb.setTargetValue(fbAmt);
        mix.setTargetValue(mixAmt);

        // One-pole glide of the delay length (~120 ms): the tape-speed pitch bend when Time moves.
        const double glide = 1.0 - std::exp(-1.0 / (0.12 * sr));

        // Loop filter coefficients from Wear: the treble cut falls from 9 kHz to 2.5 kHz and the saturation drive rises.
        const float twoPi = juce::MathConstants<float>::twoPi;
        const float lpHz  = 9000.0f * std::pow(2500.0f / 9000.0f, wear);
        const float lpA   = 1.0f - std::exp(-twoPi * lpHz / (float) sr);
        const float hpA   = 1.0f - std::exp(-twoPi * 90.0f / (float) sr);
        const float satG  = 1.0f + wear * 1.5f;

        // Wow and flutter depth in samples: a fixed time, as the tape's own motion (it does not grow with the delay).
        const float wowDepth     = wear * (float) (kWowSeconds * sr);
        const float flutterDepth = wear * (float) (kFlutterSeconds * sr);
        const float maxWobble    = wowDepth + 2.5f * flutterDepth;
        // The longest delay leaves room for the wobble's swing, so its top is never clipped at the end of the line.
        targetDelay = juce::jmin(targetDelay, (float) (size - 8) - maxWobble);
        const float wowInc       = 0.6f / (float) sr;
        const float flutterInc   = 7.0f / (float) sr;
        const float driftA       = 1.0f - std::exp(-twoPi * 3.0f / (float) sr);
        const int   driftHoldLen = juce::jmax(1, (int) (sr / 3.0));   // a new random drift target three times a second

        auto chans = buf.getArrayOfWritePointers();
        for (int i = 0; i < ns; ++i)
        {
            timeSmoothed += (targetDelay - timeSmoothed) * glide;
            if (--driftCount <= 0) { driftCount = driftHoldLen; driftTarget[0] = nextNoise(0); driftTarget[1] = nextNoise(1); }
            const float f = fb.getNextValue();
            const float m = mix.getNextValue();
            wowPhase += wowInc;           if (wowPhase >= 1.0f)     wowPhase -= 1.0f;
            flutterPhase += flutterInc;   if (flutterPhase >= 1.0f) flutterPhase -= 1.0f;

            for (int ch = 0; ch < nChState; ++ch)
            {
                // The right channel's wobble is offset so a stereo source gets a slight tape-machine width.
                const float off = ch == 0 ? 0.0f : 0.31f;
                const float wow = std::sin(twoPi * (wowPhase + off));
                const float flu = std::sin(twoPi * (flutterPhase + off * 1.7f));
                // Slow random drift: a held random target, smoothed at 3 Hz (white noise through the same pole was ~1e-5 deep).
                drift[ch] += (driftTarget[ch] - drift[ch]) * driftA;
                const float wobble = wowDepth * wow + flutterDepth * (flu + 1.5f * drift[ch]);
                const float d = juce::jlimit(4.0f, (float) (size - 8), (float) timeSmoothed + wobble);

                // Read d samples behind the write head with a 4-point Hermite interpolator. Whole and fractional delay are split
                // before the write index is involved, so the fraction keeps full precision on the long line.
                const int   di = (int) d;
                int         i1 = write - di - 1;
                float       fr = 1.0f - (d - (float) di);
                if (fr >= 1.0f) { i1 += 1; fr = 0.0f; }
                const float* l = line[ch];
                const float y0 = l[(size_t) wrap(i1 - 1)], y1 = l[(size_t) wrap(i1)],
                            y2 = l[(size_t) wrap(i1 + 1)], y3 = l[(size_t) wrap(i1 + 2)];
                const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3,
                            c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
                const float delayed = ((c3 * fr + c2) * fr + c1) * fr + y1;

                // The tape path: low cut, two-pole treble cut, then saturation.
                hpState[ch] += (delayed - hpState[ch]) * hpA;
                const float x = delayed - hpState[ch];
                lp1[ch] += (x - lp1[ch]) * lpA;
                lp2[ch] += (lp1[ch] - lp2[ch]) * lpA;
                const float wet = std::tanh(lp2[ch] * satG) / satG;

                const float in = chans[ch][i];
                line[ch][(size_t) write] = in + wet * f;
                chans[ch][i] = in * (1.0f - m) + wet * m;
            }
            if (++write >= size) write = 0;
        }
    }

private:
    int wrap(int i) const noexcept { while (i < 0) i += size; while (i >= size) i -= size; return i; }

    // A white-noise sample in -1..1 (xorshift32), one generator per channel, deterministic.
    float nextNoise(int ch) noexcept
    {
        auto& s = rng[ch];
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return (float) (int) s * (1.0f / 2147483648.0f);
    }

    double sr = 44100.0;
    int    size = 0, write = 0;
    // 4 s (16 sixteenths at 60 bpm) plus the wobble and the interpolator's taps.
    static int lineSize(double rate) noexcept { return (int) (rate * 4.25) + 8; }

    mu_audio::DelayMemory mem;                     // both channels' lines, back to back
    float* line[2] = { nullptr, nullptr };
    float  hpState[2] = {}, lp1[2] = {}, lp2[2] = {}, drift[2] = {};
    float  wowPhase = 0.0f, flutterPhase = 0.0f;
    double timeSmoothed = 0.0;   // double: a float glide stalled short of a long target
    float  driftTarget[2] = {};
    int    driftCount = 0;
    static constexpr double kWowSeconds     = 0.001;     // wow depth at Wear 100 %
    static constexpr double kFlutterSeconds = 0.00007;   // flutter depth at Wear 100 %
    unsigned int rng[2] = { 0x9e3779b9u, 0x7f4a7c15u };
    bool   started = false;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> fb, mix;
};
