// The stretched slice (SlicePlayer with a timeRatio): the output has the stretched length, starts as the source
// itself (the dry head), keeps the pitch and level through the stretch, never plays the next slice's audio in its
// tail, and allocates nothing on the audio thread.

#define MU_ALLOCATION_PROBE_DEFINE_OPERATORS
#include "AllocationProbe.h"   // mu-core/Tests: counts the audio-thread heap use (this exe's operators live here)

#include "Audio/SlicePlayer.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <memory>
#include <vector>

using namespace mu_tilate;

namespace
{
constexpr double kSr = 48000.0;

juce::AudioBuffer<float> sine(int n, float freq, float amp = 0.5f)
{
    juce::AudioBuffer<float> b(1, n);
    for (int i = 0; i < n; ++i) b.setSample(0, i, amp * std::sin(2.0f * juce::MathConstants<float>::pi * freq * (float) i / (float) kSr));
    return b;
}

// Renders the player in blocks until it goes quiet or `maxSamples`, returns the output.
juce::AudioBuffer<float> renderAll(SlicePlayer& p, int maxSamples, int block = 128)
{
    juce::AudioBuffer<float> out(1, maxSamples);
    out.clear();
    for (int pos = 0; pos < maxSamples; pos += block)
    {
        juce::AudioBuffer<float> view(out.getArrayOfWritePointers(), 1, pos, std::min(block, maxSamples - pos));
        p.render(view, view.getNumSamples());
    }
    return out;
}

double rms(const juce::AudioBuffer<float>& b, int from, int count)
{
    double s = 0.0;
    for (int i = from; i < from + count; ++i) s += (double) b.getSample(0, i) * b.getSample(0, i);
    return std::sqrt(s / (double) count);
}

int zeroCrossings(const juce::AudioBuffer<float>& b, int from, int count)
{
    int c = 0;
    for (int i = from + 1; i < from + count; ++i)
        if ((b.getSample(0, i - 1) < 0.0f) != (b.getSample(0, i) < 0.0f)) ++c;
    return c;
}

SliceParams stretched(float ratio)
{
    SliceParams p;
    p.timeRatio = ratio;
    p.fadeInMs = 0.0f;
    return p;
}
}

struct StretchSliceTests : public juce::UnitTest
{
    StretchSliceTests() : juce::UnitTest("Stretched slice", "mu-tilate") {}

    void runTest() override
    {
        beginTest("a 1.5x stretch lasts 1.5 times the slice, then stops");
        {
            auto src = sine(30000, 440.0f);
            SlicePlayer p; p.prepare(kSr, 128);
            p.trigger(&src, { 0, 24000 }, stretched(1.5f));
            auto out = renderAll(p, 40000);
            expectGreaterThan(rms(out, 34000, 1000), 0.05);      // still sounding near the end of 36000
            expectEquals(rms(out, 36100, 3000), 0.0);            // and silent after it
            expect(! p.isActive());
        }

        beginTest("a compression (ratio 0.8) ends early");
        {
            auto src = sine(30000, 440.0f);
            SlicePlayer p; p.prepare(kSr, 128);
            p.trigger(&src, { 0, 24000 }, stretched(0.8f));
            auto out = renderAll(p, 30000);
            expectGreaterThan(rms(out, 18000, 1000), 0.05);      // total 19200
            expectEquals(rms(out, 19300, 3000), 0.0);
        }

        beginTest("the dry head is the source itself for the hold");
        {
            auto src = sine(30000, 440.0f);
            SlicePlayer p; p.prepare(kSr, 128);
            auto sp = stretched(1.5f); sp.holdMs = 10.0f; sp.strength = 1.0f;
            p.trigger(&src, { 0, 24000 }, sp);
            auto out = renderAll(p, 2000);
            for (int i = 0; i < 480; ++i)
                expectWithinAbsoluteError(out.getSample(0, i), src.getSample(0, i), 1.0e-5f);
        }

        beginTest("the stretch keeps the pitch and the level");
        {
            auto src = sine(48000, 440.0f);
            SlicePlayer p; p.prepare(kSr, 128);
            p.trigger(&src, { 0, 24000 }, stretched(1.5f));
            auto out = renderAll(p, 36000);
            // 8000 samples in the steady part: 440 Hz gives about 146.7 zero crossings.
            const int zc = zeroCrossings(out, 20000, 8000);
            expectGreaterOrEqual(zc, 142);
            expectLessOrEqual(zc, 152);
            const double ratio = rms(out, 20000, 8000) / rms(src, 0, 8000);
            expectGreaterThan(ratio, 0.8);
            expectLessThan(ratio, 1.25);
        }

        beginTest("the neighbouring slice never leaks into the tail");
        {
            // The slice is a quiet sine; after it the loop holds a loud tone, which the stretcher must not read.
            juce::AudioBuffer<float> src(1, 48000);
            for (int i = 0; i < 48000; ++i)
                src.setSample(0, i, (i < 20000 ? 0.2f : 0.9f) * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * (float) i / (float) kSr));
            SlicePlayer p; p.prepare(kSr, 128);
            p.trigger(&src, { 0, 20000 }, stretched(1.3f));
            auto out = renderAll(p, 30000);
            expectLessThan(out.getMagnitude(0, 0, 30000), 0.3f);
        }

        beginTest("Strength 0 has no dry head: the stretch is already sounding in the first 10 ms");
        {
            auto src = sine(30000, 440.0f);
            SlicePlayer p; p.prepare(kSr, 128);
            auto sp = stretched(1.5f); sp.strength = 0.0f;
            p.trigger(&src, { 0, 24000 }, sp);
            auto out = renderAll(p, 2000);
            expectGreaterThan(rms(out, 240, 240), 0.1);
        }

        beginTest("a new slice cuts a stretched one through the cut fade");
        {
            auto src = sine(60000, 440.0f);
            SlicePlayer p; p.prepare(kSr, 128);
            p.trigger(&src, { 0, 40000 }, stretched(1.5f));
            auto first = renderAll(p, 4000);
            p.trigger(nullptr, { 0, 0 }, SliceParams {});     // a gap: only the cut
            auto tail = renderAll(p, 1000);
            expectEquals(rms(tail, 500, 400), 0.0);
            expect(! p.isActive());
            expectGreaterThan(rms(first, 3000, 500), 0.05);
        }

        beginTest("trigger and render allocate nothing on the audio thread");
        {
            auto src = sine(60000, 440.0f);
            SlicePlayer p; p.prepare(kSr, 128);
            juce::AudioBuffer<float> out(1, 128);
            mu_alloc::Armed region;
            for (int k = 0; k < 3; ++k)                          // three stretched slices, the second two cutting the one before
            {
                p.trigger(&src, { k * 10000, k * 10000 + 9000 }, stretched(1.3f + 0.2f * (float) k));
                for (int b = 0; b < 20; ++b) { out.clear(); p.render(out, 128); }
            }
            region.stop();
            expectEquals(region.allocs(), 0, "the stretch path touched the heap");
        }

        beginTest("the allocation probe sees a heap allocation (so the zero above means something)");
        {
            mu_alloc::Armed region;
            auto* leak = new float[64];
            region.stop();
            delete[] leak;
            expectGreaterThan(region.allocs(), 0);
        }
    }
};

static StretchSliceTests stretchSliceTests;

// Perf probe, not a check: times the trigger of a stretched slice with Strength 0 (the trigger primes the stretcher with
// one outputSeek inside the callback) against the 64-sample callback deadline, at 48 kHz and 192 kHz. mu-Tronic can
// trigger up to 16 Phrase layers on one step, so it also times 16 triggers back to back, one player each. It only logs:
// timings depend on the machine and its load, so nothing here can fail. Run it by name: mu-tilate-tests mu-tilate-perf.
struct StretchPrimePerfProbe : public juce::UnitTest
{
    StretchPrimePerfProbe() : juce::UnitTest("Stretched slice prime (perf probe)", "mu-tilate-perf") {}

    static double nowMs() { return juce::Time::getMillisecondCounterHiRes(); }

    void runTest() override
    {
        beginTest("perf probe: stretched-slice trigger and render cost against the 64-sample deadline (logs only)");
        constexpr int kLayers = 16, kBlock = 64, kRounds = 4;

        // Each rate, both analysis windows, and three ratios: 0.25 has the longest seek (input latency plus output
        // latency times the playback rate 4), 1.5 is a typical stretch, 4 the shortest seek.
        for (double sr : { 48000.0, 192000.0 })
            for (bool shortWindow : { false, true })
            {
                // A two-second stereo noise loop with a fixed seed, so the seek has real content to analyse.
                juce::AudioBuffer<float> src(2, (int) (2.0 * sr));
                juce::Random rng(1234);
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < src.getNumSamples(); ++i) src.setSample(c, i, rng.nextFloat() - 0.5f);

                std::vector<std::unique_ptr<SlicePlayer>> players;
                for (int l = 0; l < kLayers; ++l)
                {
                    players.push_back(std::make_unique<SlicePlayer>());
                    players.back()->prepare(sr, kBlock, shortWindow);
                }
                const double deadlineMs = 1000.0 * kBlock / sr;
                juce::AudioBuffer<float> out(2, kBlock);

                for (float ratio : { 0.25f, 1.5f, 4.0f })
                {
                    SliceParams p = stretched(ratio);
                    p.strength = 0.0f;   // no dry head: the trigger primes at once
                    const SliceRange range { (int) (0.25 * sr), (int) (1.25 * sr) };

                    // Rounds of 16 back-to-back triggers (one per layer, as on one mu-Tronic step); the first round warms caches.
                    double single = 1.0e9, singleMax = 0.0, burstMin = 1.0e9, burstMax = 0.0;
                    for (int r = 0; r < kRounds; ++r)
                    {
                        const double b0 = nowMs();
                        for (auto& pl : players)
                        {
                            const double t0 = nowMs();
                            pl->trigger(&src, range, p);
                            const double dt = nowMs() - t0;
                            if (r > 0) { single = std::min(single, dt); singleMax = std::max(singleMax, dt); }
                        }
                        const double burst = nowMs() - b0;
                        if (r > 0) { burstMin = std::min(burstMin, burst); burstMax = std::max(burstMax, burst); }
                        for (auto& pl : players) pl->reset();
                    }

                    // A stretched voice rendering steadily: the mean and worst 64-sample block of one layer over 0.5 s.
                    auto& pl = *players[0];
                    pl.trigger(&src, range, p);
                    double sum = 0.0, worst = 0.0; int blocks = 0;
                    for (int pos = 0; pos < (int) (0.5 * sr); pos += kBlock)
                    {
                        const double t0 = nowMs();
                        pl.render(out, kBlock);
                        const double dt = nowMs() - t0;
                        sum += dt; worst = std::max(worst, dt); ++blocks;
                    }
                    pl.reset();

                    logMessage(juce::String::formatted("PERF sr=%.0f ratio=%.2f deadline64=%.3fms", sr, (double) ratio, deadlineMs)
                               + " window=" + (shortWindow ? "short" : "default")
                               + juce::String::formatted(" | trigger min %.3f max %.3f ms | 16 triggers min %.3f max %.3f ms (%.1fx deadline)",
                                                         single, singleMax, burstMin, burstMax, burstMin / deadlineMs)
                               + juce::String::formatted(" | render64 mean %.4f max %.3f ms, 16 layers mean %.3f ms",
                                                         sum / blocks, worst, 16.0 * sum / blocks));
                }
            }
        expect(true);   // a probe: it records numbers and never fails on load
    }
};

static StretchPrimePerfProbe stretchPrimePerfProbe;
