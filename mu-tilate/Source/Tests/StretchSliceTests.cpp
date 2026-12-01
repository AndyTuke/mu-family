// The stretched slice (SlicePlayer with a timeRatio): the output has the stretched length, starts as the source
// itself (the dry head), keeps the pitch and level through the stretch, never plays the next slice's audio in its
// tail, and allocates nothing on the audio thread.

#define MU_ALLOCATION_PROBE_DEFINE_OPERATORS
#include "AllocationProbe.h"   // mu-core/Tests: counts the audio-thread heap use (this exe's operators live here)

#include "Audio/SlicePlayer.h"
#include "Sequencer/PhrasePlayback.h"

#include "signalsmith-stretch.h"   // ThirdParty: the reference stretcher for the null test

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

using namespace mu_tilate;
using Stretch = signalsmith::stretch::SignalsmithStretch<float>;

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

namespace
{
// A stereo loop with both kinds of content a stretcher sees: a 220 Hz tone (left) / 330 Hz (right) under fixed-seed noise
// bursts every quarter second that decay over 60 ms, so the prime has transients and tone to analyse.
juce::AudioBuffer<float> drumLoop(double sr, double seconds, int channels = 2)
{
    const int n = (int) (seconds * sr);
    juce::AudioBuffer<float> b(channels, n);
    juce::Random rng(4321);
    const int period = (int) (0.25 * sr);
    for (int i = 0; i < n; ++i)
    {
        const float env = std::exp(-(float) (i % period) / (float) (0.015 * sr));   // a burst at every quarter second
        const float noise = rng.nextFloat() - 0.5f;
        for (int c = 0; c < channels; ++c)
        {
            const float f = c == 0 ? 220.0f : 330.0f;
            b.setSample(c, i, 0.3f * std::sin(2.0f * juce::MathConstants<float>::pi * f * (float) i / (float) sr) + 0.6f * env * noise);
        }
    }
    return b;
}

// The largest sample difference between two buffers of the same shape, and where it first goes above 0.
struct Diff { float worst = 0.0f; int first = -1; };
Diff compare(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    Diff d;
    for (int c = 0; c < std::min(a.getNumChannels(), b.getNumChannels()); ++c)
        for (int i = 0; i < std::min(a.getNumSamples(), b.getNumSamples()); ++i)
        {
            const float e = std::abs(a.getSample(c, i) - b.getSample(c, i));
            if (! (e <= d.worst)) { d.worst = e; if (d.first < 0 || i < d.first) d.first = i; }   // NaN counts as a difference
        }
    return d;
}

bool allFinite(const juce::AudioBuffer<float>& b)
{
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = 0; i < b.getNumSamples(); ++i)
            if (! std::isfinite(b.getSample(c, i))) return false;
    return true;
}

// Plays hit 0 at sample 0 and hit 1 at sample `at` on one player, in host blocks of `block` (cut at `at`, as the Phrase
// scheduler cuts a call at a trigger). With `early`, hit 1 goes to primeAhead after every block of the `lead` before it,
// as PhrasePlayback::primeNext does; without, the trigger primes it (the fallback).
juce::AudioBuffer<float> playTwo(const juce::AudioBuffer<float>& src, SliceRange r0, const SliceParams& p0, SliceRange r1, const SliceParams& p1,
                                 int at, int lead, int block, bool early, int total, bool shortWindow = false)
{
    SlicePlayer pl;
    pl.prepare(kSr, 512, shortWindow);
    juce::AudioBuffer<float> out(2, total);
    out.clear();
    pl.trigger(&src, r0, p0);
    // Walk the output in host blocks, the block that reaches the hit cut short at it.
    for (int pos = 0; pos < total;)
    {
        if (pos == at) pl.trigger(&src, r1, p1);
        int n = std::min(block, total - pos);
        if (pos < at) n = std::min(n, at - pos);
        juce::AudioBuffer<float> view(out.getArrayOfWritePointers(), 2, pos, n);
        pl.render(view, n);
        pos += n;
        if (early && pos < at && at - pos <= lead) pl.primeAhead(&src, r1, p1, at - pos, n);
    }
    return out;
}

// A Phrase in Stretch mode on its own loop and timeline: four quarter-second slices of drumLoop placed on beats 0 to 3
// (the loop is at 120 BPM, so each slice is one beat of it), played at `bpm` so every hit is stretched by 120 / bpm.
struct StretchRig
{
    juce::AudioBuffer<float> audio = drumLoop(kSr, 2.0, 1);
    SliceList slices { 96000 };
    Timeline timeline { 4.0 };
    PhraseLoop loop;
    PhraseSettings settings;
    PhrasePlayback playback;

    explicit StretchRig(float strength = 1.0f)
    {
        slices.divideEvenly(4);
        loop.audio = &audio; loop.fileSampleRate = kSr; loop.slices = &slices; loop.timeline = &timeline;
        settings.fadeInMs = 0.0f; settings.fadeOutMs = 0.0f;
        settings.mode = TempoMode::Match; settings.stretchMix = 1.0f; settings.loopTempo = 120.0;
        settings.holdMs = 10.0f; settings.strength = strength;
        for (int k = 0; k < 4; ++k) timeline.place(k, (double) k, 0.0);
        playback.prepare(kSr, 512);
    }

    // Renders `total` samples from `startBeat` in host blocks of `block` into out[from, from + total).
    void run(juce::AudioBuffer<float>& out, int from, int total, int block, double startBeat, double bpm)
    {
        for (int pos = 0; pos < total; pos += block)
        {
            const int n = std::min(block, total - pos);
            PhraseClock c;
            c.playing = true; c.bpm = bpm; c.sampleRate = kSr;
            c.beatsPerSample = bpm / 60.0 / kSr;
            c.startBeat = startBeat + (double) pos * c.beatsPerSample;
            juce::AudioBuffer<float> view(out.getArrayOfWritePointers(), 1, from + pos, n);
            playback.render(loop, settings, c, view, n);
        }
    }
};

// A Signalsmith Stretch set up as the slice player sets up its own (stereo, split computation on).
void configureLike(Stretch& st, double sr, bool shortWindow)
{
    if (shortWindow || sr > 96000.0) st.configure(2, (int) (0.03 * sr), (int) (0.0075 * sr), true);
    else                             st.presetDefault(2, (float) sr, true);
}
}

// The stretch prime made ahead of a hit (SlicePlayer::primeAhead, fed by PhrasePlayback::primeNext): it may only move when the
// work is done, never what is heard. Ratios stay at 2 or below: above 2 Signalsmith draws phases from each stretcher's own
// random generator, so two stretchers agree only statistically there.
struct StretchPrimeTests : public juce::UnitTest
{
    StretchPrimeTests() : juce::UnitTest("Stretched slice prime ahead", "mu-tilate") {}

    void runTest() override
    {
        const auto src = drumLoop(kSr, 2.0);
        const SliceRange r0 { 0, 24000 }, r1 { 36000, 60000 };

        beginTest("a hit primed ahead sounds exactly as one primed at its trigger (block sizes 1 / 64 / 480 / 4096, Strength 0 and 1)");
        {
            // Ratios 0.8, 1.5 and 2 with a +3 semitone transposition on one; the lead is a sixteenth at 120 BPM.
            struct Case { float ratio, semis, strength; };
            for (const Case cs : { Case { 1.5f, 0.0f, 0.0f }, Case { 1.5f, 0.0f, 1.0f }, Case { 0.8f, 3.0f, 0.0f }, Case { 2.0f, 0.0f, 1.0f } })
                for (int block : { 1, 64, 480, 4096 })
                {
                    SliceParams p0 = stretched(1.3f), p1 = stretched(cs.ratio);
                    p1.strength = cs.strength;
                    p1.own.pitchSemi = cs.semis;
                    const int at = 20000, total = at + 36000;
                    const auto early = playTwo(src, r0, p0, r1, p1, at, 6000, block, true, total);
                    const auto late  = playTwo(src, r0, p0, r1, p1, at, 6000, block, false, total);
                    const auto d = compare(early, late);
                    const juce::String what = juce::String::formatted("ratio %.2f, %+.0f st, Strength %.0f, block %d", (double) cs.ratio, (double) cs.semis, (double) cs.strength, block);
                    expect(d.worst == 0.0f, what + ": differs by " + juce::String(d.worst) + " from sample " + juce::String(d.first));
                    expectGreaterThan(rms(early, at + 12000, 4000), 0.05, what + ": the hit sounds");
                }
        }

        beginTest("a Phrase in Stretch mode renders the same at host blocks of 1 / 64 / 480 / 4096");
        {
            // 100 BPM stretches every hit by 1.2, 150 BPM squeezes it to 0.8, 60 BPM doubles it; one pass and the next downbeat.
            // 97 BPM puts every beat between two samples (a beat is 29690.7 samples), so a hit that starts less than one sample
            // before a call boundary is in the sweep too.
            for (double bpm : { 100.0, 150.0, 60.0, 97.0 })
                for (float strength : { 1.0f, 0.0f })
                {
                    const int total = (int) std::ceil(4.25 * 60.0 / bpm * kSr);
                    juce::AudioBuffer<float> ref(1, total);
                    ref.clear();
                    { StretchRig r(strength); r.run(ref, 0, total, 64, 0.0, bpm); }
                    for (int block : { 1, 480, 4096 })
                    {
                        juce::AudioBuffer<float> out(1, total);
                        out.clear();
                        StretchRig r(strength);
                        r.run(out, 0, total, block, 0.0, bpm);
                        const auto d = compare(ref, out);
                        logMessage(juce::String::formatted("Phrase block sweep: %.0f BPM, Strength %.0f, block %d against 64: worst %.3g from sample %d",
                                                           bpm, (double) strength, block, (double) d.worst, d.first));
                        expect(d.worst == 0.0f, juce::String::formatted("%.0f BPM, Strength %.0f, block %d differs from block 64 by %g from sample %d",
                                                                         bpm, (double) strength, block, (double) d.worst, d.first));
                    }
                    expectGreaterThan(rms(ref, (int) (2.5 * 60.0 / bpm * kSr), 2000), 0.02, "the third hit sounds");
                }
        }

        beginTest("a block whose beat falls inside the last sample of a call still fires (no stretch)");
        {
            // At 97 BPM beat 1 is at sample 29690.72: a call of one sample starting at 29690 holds the beat but its frame rounds
            // up to 29691, the next call's first. The hit must sound there, as it does with blocks of 64 (where the beat is inside).
            const double bpm = 97.0;
            const int total = 29691 + 2000;
            auto play = [&](int block)
            {
                StretchRig r;
                r.settings.mode = TempoMode::Off;
                juce::AudioBuffer<float> out(1, total);
                out.clear();
                r.run(out, 0, total, block, 0.0, bpm);
                return out;
            };
            const auto one = play(1), ref = play(64);
            expectGreaterThan(rms(ref, 29691, 1000), 0.02, "blocks of 64: the hit on beat 1 sounds");
            expectGreaterThan(rms(one, 29691, 1000), 0.02, "blocks of 1: the hit on beat 1 sounds");
            const auto d = compare(one, ref);
            expect(d.worst == 0.0f, "blocks of 1 differ from blocks of 64 by " + juce::String(d.worst) + " from sample " + juce::String(d.first));
        }

        beginTest("the chunked prime against Signalsmith's own outputSeek (one stretcher, same set-up; measured, logged)");
        {
            // Strength 0 (no dry head), so the player's output is the stretcher's from the first sample. The reference is a lone
            // Stretch given the same input by outputSeek and then fed exactly as renderStretched feeds it (blocks of 64, error-diffused).
            // The slice starts 2400 samples before a burst, so a smear of the burst ahead of its time (pre-echo) shows before it.
            const int block = 64;
            for (bool shortWindow : { false, true })
                for (float ratio : { 0.8f, 1.5f, 2.0f })
                {
                    const SliceRange r { 12000 - 2400, 12000 - 2400 + 24000 };   // the burst at 12000 (a quarter-second mark) is 2400 in
                    const int total = (int) std::lround(r.length() * (double) ratio);
                    SliceParams p = stretched(ratio);
                    p.strength = 0.0f; p.fadeOutMs = 0.0f;

                    // Ours: the slice player, stereo out, no pan or envelope in the way (a bare SliceParams is a flat gate).
                    SlicePlayer pl; pl.prepare(kSr, 512, shortWindow);
                    pl.trigger(&src, r, p);
                    juce::AudioBuffer<float> ours(2, total);
                    ours.clear();
                    for (int pos = 0; pos < total; pos += block)
                    {
                        juce::AudioBuffer<float> view(ours.getArrayOfWritePointers(), 2, pos, std::min(block, total - pos));
                        pl.render(view, view.getNumSamples());
                    }
                    juce::AudioBuffer<float> panned(2, total);   // the player's centre pan is equal power: undo it for the comparison
                    float gl = 1.0f, gr = 1.0f;
                    mu_core::equalPowerPan(0.0f, gl, gr);
                    for (int i = 0; i < total; ++i) { panned.setSample(0, i, ours.getSample(0, i) / gl); panned.setSample(1, i, ours.getSample(1, i) / gr); }

                    // The reference: outputSeek with the slice's input (zero outside it), then process in the same blocks.
                    Stretch st(1L);
                    configureLike(st, kSr, shortWindow);
                    st.setTransposeFactor(1.0f);
                    const int seekLen = st.outputSeekLength(1.0f / ratio);
                    std::vector<std::vector<float>> in(2, std::vector<float>((size_t) std::max(seekLen, 4096), 0.0f));
                    auto feed = [&](int from, int count)
                    {
                        for (int c = 0; c < 2; ++c)
                            for (int i = 0; i < count; ++i)
                                in[(size_t) c][(size_t) i] = (from + i >= r.start && from + i < r.end) ? src.getSample(c, from + i) : 0.0f;
                    };
                    feed(r.start, seekLen);
                    { const float* ch[2] = { in[0].data(), in[1].data() }; st.outputSeek(ch, seekLen); }
                    juce::AudioBuffer<float> ref(2, total);
                    ref.clear();
                    int inPos = r.start + seekLen; double inAcc = (double) inPos;
                    for (int pos = 0; pos < total; pos += block)
                    {
                        const int n = std::min(block, total - pos);
                        inAcc += (double) n / (double) ratio;
                        const int nIn = (int) std::lround(inAcc) - inPos;
                        feed(inPos, nIn);
                        const float* ich[2] = { in[0].data(), in[1].data() };
                        float* och[2] = { ref.getWritePointer(0, pos), ref.getWritePointer(1, pos) };
                        st.process(ich, nIn, och, n);
                        inPos += nIn;
                    }

                    // Closeness over the whole hit and over the overlay (the first outputLatency samples), and pre-echo: the
                    // loudest 64-sample RMS before the burst's stretched time, against the burst's own, in dB, for both.
                    double num = 0.0, den = 0.0;
                    for (int c = 0; c < 2; ++c)
                        for (int i = 0; i < total; ++i)
                        {
                            const double e = (double) panned.getSample(c, i) - ref.getSample(c, i);
                            num += e * e; den += (double) ref.getSample(c, i) * ref.getSample(c, i);
                        }
                    const double relDb = 10.0 * std::log10(std::max(1.0e-30, num) / std::max(1.0e-30, den));
                    const int lat = st.outputLatency();
                    float overlayWorst = 0.0f;
                    for (int c = 0; c < 2; ++c)
                        for (int i = 0; i < std::min(lat, total); ++i) overlayWorst = std::max(overlayWorst, std::abs(panned.getSample(c, i) - ref.getSample(c, i)));
                    const int burstAt = (int) std::lround(2400.0 * ratio);
                    auto preEchoDb = [&](const juce::AudioBuffer<float>& b)
                    {
                        auto win = [&](int from) { double s = 0.0; for (int i = from; i < from + 64; ++i) s += (double) b.getSample(0, i) * b.getSample(0, i); return std::sqrt(s / 64.0); };
                        double before = 0.0, tone = 0.0, burst = 0.0;
                        for (int i = 512; i + 64 <= burstAt - 256; i += 32) before = std::max(before, win(i));
                        tone = win(256);
                        for (int i = burstAt - 64; i < burstAt + 512; i += 32) burst = std::max(burst, win(i));
                        return std::array<double, 2> { 20.0 * std::log10(std::max(1.0e-9, before) / std::max(1.0e-9, burst)),
                                                       20.0 * std::log10(std::max(1.0e-9, before) / std::max(1.0e-9, tone)) };
                    };
                    const auto po = preEchoDb(panned), pr = preEchoDb(ref);
                    logMessage("NULL window=" + juce::String(shortWindow ? "short" : "default") + juce::String::formatted(" ratio=%.2f: difference %.1f dB below the reference, worst %.4f overall,"
                                                       " %.4f in the overlay (%d samples); before the burst, loudest window vs burst ours %.1f dB, reference %.1f dB;"
                                                       " vs the steady tone ours %+.1f dB, reference %+.1f dB",
                                                       (double) ratio, -relDb, (double) compare(panned, ref).worst,
                                                       (double) overlayWorst, lat, po[0], pr[0], po[1], pr[1]));
                    // Close, not bit-exact: the pre-roll is rendered in 64-sample chunks, not one call, so each hop reads its input a
                    // sample earlier or later than outputSeek's. No more pre-echo than the library's own seek.
                    expectLessThan(relDb, -20.0, "the chunked prime is within 20 dB of outputSeek");
                    expectLessThan(po[0], pr[0] + 3.0, "the chunked prime adds no pre-echo before the burst");
                }
        }

        beginTest("the prime's overlay against outputSeek's, split computation off and on (measured, logged)");
        {
            // outputSeek adds the reversed, negated pre-roll into the synthesis buffer weighted by the window products there, and
            // the read divides by the products as they are by then; the player adds the same pre-roll to the output at full level.
            // Three lone stretchers, fed alike after the seek: outputSeek; the player's prime with the pre-roll in one call (so only
            // the overlay's weighting differs); and the player's prime in 64-sample chunks (what it does). The difference is
            // logged in eight equal parts of the first outputLatency samples (dB under the reference's RMS there) and after it.
            const int block = 64;
            for (bool split : { false, true })
                for (float ratio : { 0.8f, 1.5f })
                {
                    const SliceRange r { 9600, 9600 + 24000 };
                    const int total = (int) std::lround(r.length() * (double) ratio);
                    std::array<Stretch, 3> st { Stretch(1L), Stretch(1L), Stretch(1L) };
                    for (auto& x : st) { x.presetDefault(2, (float) kSr, split); x.setTransposeFactor(1.0f); }
                    const int seekLen = st[0].outputSeekLength(1.0f / ratio), lat = st[0].outputLatency();
                    std::vector<std::vector<float>> in(2, std::vector<float>((size_t) std::max(seekLen, 4096), 0.0f));
                    auto feed = [&](int from, int count)
                    {
                        for (int c = 0; c < 2; ++c)
                            for (int i = 0; i < count; ++i)
                                in[(size_t) c][(size_t) i] = (from + i >= r.start && from + i < r.end) ? src.getSample(c, from + i) : 0.0f;
                    };

                    // Stretcher 0: outputSeek. Stretchers 1 and 2: the player's prime (reset, seek over the input latency, pre-roll
                    // from the surplus, reversed and negated), one call or 64-sample chunks with the input error-diffused.
                    feed(r.start, seekLen);
                    { const float* ch[2] = { in[0].data(), in[1].data() }; st[0].outputSeek(ch, seekLen); }
                    std::array<std::vector<std::vector<float>>, 3> overlay;
                    for (int k = 1; k < 3; ++k)
                    {
                        const int seek = std::min(st[(size_t) k].inputLatency(), seekLen), surplus = seekLen - seek;
                        st[(size_t) k].reset();
                        const float* ch[2] = { in[0].data(), in[1].data() };
                        st[(size_t) k].seek(ch, seek, (double) surplus / (double) lat);
                        auto& roll = overlay[(size_t) k];
                        roll.assign(2, std::vector<float>((size_t) lat, 0.0f));
                        // The pre-roll: in one call, or chunk by chunk, each chunk's input its share of the surplus.
                        for (int done = 0, inDone = 0; done < lat;)
                        {
                            const int nOut = k == 1 ? lat : std::min(64, lat - done);
                            const int inTo = (int) std::lround((double) surplus * (double) (done + nOut) / (double) lat);
                            const float* ich[2] = { in[0].data() + seek + inDone, in[1].data() + seek + inDone };
                            float* och[2] = { roll[0].data() + done, roll[1].data() + done };
                            st[(size_t) k].process(ich, inTo - inDone, och, nOut);
                            inDone = inTo; done += nOut;
                        }
                        for (auto& c : roll) { std::reverse(c.begin(), c.end()); for (auto& v : c) v = -v; }
                    }

                    // All three fed alike from the end of the seek input, in blocks of 64; 1 and 2 get their overlay added.
                    std::array<juce::AudioBuffer<float>, 3> outs;
                    for (int k = 0; k < 3; ++k)
                    {
                        outs[(size_t) k].setSize(2, total);
                        outs[(size_t) k].clear();
                        int inPos = r.start + seekLen; double inAcc = (double) inPos;
                        for (int pos = 0; pos < total; pos += block)
                        {
                            const int n = std::min(block, total - pos);
                            inAcc += (double) n / (double) ratio;
                            const int nIn = (int) std::lround(inAcc) - inPos;
                            feed(inPos, nIn);
                            const float* ich[2] = { in[0].data(), in[1].data() };
                            float* och[2] = { outs[(size_t) k].getWritePointer(0, pos), outs[(size_t) k].getWritePointer(1, pos) };
                            st[(size_t) k].process(ich, nIn, och, n);
                            inPos += nIn;
                        }
                        if (k > 0)
                            for (int c = 0; c < 2; ++c)
                                for (int i = 0; i < std::min(lat, total); ++i) outs[(size_t) k].addSample(c, i, overlay[(size_t) k][(size_t) c][(size_t) i]);
                    }

                    // The difference to outputSeek in eight parts of the overlay span and after it, in dB under the reference's level.
                    auto part = [&](int k, int from, int to)
                    {
                        double e = 0.0, ref = 0.0;
                        for (int c = 0; c < 2; ++c)
                            for (int i = from; i < to; ++i)
                            {
                                const double d = (double) outs[(size_t) k].getSample(c, i) - outs[0].getSample(c, i);
                                e += d * d; ref += (double) outs[0].getSample(c, i) * outs[0].getSample(c, i);
                            }
                        return 10.0 * std::log10(std::max(1.0e-30, e) / std::max(1.0e-30, ref));
                    };
                    for (int k = 1; k < 3; ++k)
                    {
                        juce::String parts;
                        for (int q = 0; q < 8; ++q) parts << juce::String(part(k, q * lat / 8, (q + 1) * lat / 8), 1) << (q < 7 ? " " : "");
                        const double afterDb = part(k, lat, total);
                        float afterWorst = 0.0f;
                        for (int c = 0; c < 2; ++c)
                            for (int i = lat; i < total; ++i) afterWorst = std::max(afterWorst, std::abs(outs[(size_t) k].getSample(c, i) - outs[0].getSample(c, i)));
                        logMessage(juce::String("OVERLAY split=") + (split ? "on" : "off") + juce::String::formatted(" ratio=%.2f", (double) ratio)
                                   + (k == 1 ? " one-call pre-roll" : " chunked pre-roll") + ": difference by eighths of the " + juce::String(lat)
                                   + "-sample span (dB re reference) " + parts + juce::String::formatted(" | after it %.1f dB, worst %.2g", afterDb, (double) afterWorst));
                        // The one-call model differs from outputSeek only in how the overlay is weighted, and that ends with the span.
                        if (k == 1 && ! split) expectEquals(afterWorst, 0.0f, "split off: the overlay difference is confined to the first outputLatency samples");
                    }
                }
        }

        beginTest("a loop swapped while a prime is in flight: nothing reads the old audio and the next hit is the new loop's");
        {
            // The hit on beat 1 starts priming in the sixteenth before it; at 100 BPM a beat is 28800 samples, so the swap at
            // 26880 (56 blocks of 480) lands with the prime part done, four blocks before the hit. The Phrase layer drops its voices
            // (hardReset) when the audio's identity changes; the old audio is then filled with NaN, as freed memory might be.
            const double bpm = 100.0;
            const int block = 480, swapAt = 480 * 56, total = 28800 * 2;
            for (bool sliceEdit : { false, true })
            {
                StretchRig r(0.0f);
                r.timeline.setBlockLength(0, 0.5, 0.0);   // the first hit has ended long before, so nothing else differs
                juce::AudioBuffer<float> out(1, total);
                out.clear();
                r.run(out, 0, swapAt, block, 0.0, bpm);

                juce::AudioBuffer<float> fresh = drumLoop(kSr, 2.0, 1);
                fresh.applyGain(0.5f);
                SliceList moved { 96000 };
                moved.divideEvenly(5);   // other slice edges: the in-flight prime is for a range that no longer exists
                if (sliceEdit) r.loop.slices = &moved;
                else
                {
                    r.loop.audio = &fresh;
                    r.playback.hardReset();
                    for (int i = 0; i < r.audio.getNumSamples(); ++i) r.audio.setSample(0, i, std::numeric_limits<float>::quiet_NaN());
                }
                const double beatsPerSample = bpm / 60.0 / kSr;
                r.run(out, swapAt, total - swapAt, block, swapAt * beatsPerSample, bpm);
                expect(allFinite(out), sliceEdit ? "a slice edit: the output stays finite" : "a loop swap: the old audio is never read");

                // The reference: a rig that had the new loop (or slices) all along, started at the swap point.
                StretchRig q(0.0f);
                q.timeline.setBlockLength(0, 0.5, 0.0);
                if (sliceEdit) q.loop.slices = &moved; else q.loop.audio = &fresh;
                juce::AudioBuffer<float> want(1, total);
                want.clear();
                q.run(want, swapAt, total - swapAt, block, swapAt * beatsPerSample, bpm);
                juce::AudioBuffer<float> got(1, total - swapAt), ref(1, total - swapAt);
                got.copyFrom(0, 0, out, 0, swapAt, total - swapAt);
                ref.copyFrom(0, 0, want, 0, swapAt, total - swapAt);
                const auto d = compare(got, ref);
                expect(d.worst == 0.0f, juce::String(sliceEdit ? "slice edit" : "loop swap") + ": the next hit differs from a clean start by "
                                        + juce::String(d.worst) + " from sample " + juce::String(swapAt + d.first));
                expectGreaterThan(rms(out, 28800 + 6000, 4000), 0.02, "the next hit sounds");
            }
        }
    }
};

static StretchPrimeTests stretchPrimeTests;

// Perf probe, not a check (category mu-tilate-perf, run by name): 16 Phrase layers, as many as a mu-Tronic can hold, all with
// a stretched hit on the same beat, through the real scheduler, so each primes its stretcher ahead in the sixteenth before
// it. Logs the worst 64-sample block (all 16 layers) against the deadline, at 48 kHz and 192 kHz, both windows, Strength 0
// and 1, and the same with the transport started on the hit itself, where nothing can be primed ahead (every layer falls back
// to the trigger). Then again with a 3 Hz LFO on Pitch (+/-2 semitones), one on Hold (5 to 15 ms) and a tempo ramp (+20 BPM a
// second): each changes the hit's key from call to call, so the prime should fall back to the trigger. A layer counts as a
// fallback when its own cost in the hit's block is over half the median of the forced ones (meaningful for Strength 0 only:
// with a dry head the fallback is spread over the hold).
struct StretchPrimeAheadPerfProbe : public juce::UnitTest
{
    StretchPrimeAheadPerfProbe() : juce::UnitTest("Stretched slice prime ahead, 16 layers (perf probe)", "mu-tilate-perf") {}

    static double nowMs() { return juce::Time::getMillisecondCounterHiRes(); }

    void runTest() override
    {
        beginTest("perf probe: 16 Phrase layers hitting one beat, prime ahead against the trigger fallback (logs only)");
        constexpr int kLayers = 16, kBlock = 64;
        const double bpm = 100.0;   // every hit is stretched by 1.2

        for (double sr : { 48000.0, 192000.0 })
        {
            // One loop, slice list and timeline, read by all 16 layers: slice 1 on beat 1 of a 4-beat timeline.
            juce::AudioBuffer<float> audio = drumLoop(sr, 2.0, 2);
            SliceList slices { audio.getNumSamples() };
            slices.divideEvenly(4);
            Timeline timeline { 4.0 };
            timeline.place(1, 1.0, 0.0);
            PhraseLoop loop;
            loop.audio = &audio; loop.fileSampleRate = sr; loop.slices = &slices; loop.timeline = &timeline;
            const double bps = bpm / 60.0 / sr;
            const double deadlineMs = 1000.0 * kBlock / sr;
            juce::AudioBuffer<float> out(2, kBlock);

            for (bool shortWindow : { false, true })
                for (float strength : { 0.0f, 1.0f })
                {
                    PhraseSettings s;
                    s.mode = TempoMode::Match; s.stretchMix = 1.0f; s.loopTempo = 120.0; s.holdMs = 10.0f; s.strength = strength;
                    std::vector<std::unique_ptr<PhrasePlayback>> layers;
                    for (int l = 0; l < kLayers; ++l)
                    {
                        layers.push_back(std::make_unique<PhrasePlayback>());
                        layers.back()->prepare(sr, kBlock, shortWindow);
                    }

                    // Runs every layer from `startBeat` for `blocks` blocks with modulation `mod`; returns the worst whole block and
                    // each layer's cost in the block holding the hit (beat 1).
                    enum class Mod { none, pitchLfo, holdLfo, tempoRamp };
                    int worstFromHit = 0;   // the worst block's place, in blocks after the one holding the hit
                    auto run = [&](double startBeat, int blocks, Mod mod, std::vector<double>& hitCost)
                    {
                        for (auto& l : layers) l->hardReset();
                        hitCost.assign((size_t) kLayers, 0.0);
                        double worst = 0.0, beat = startBeat;
                        int hitBlock = -1, worstBlock = 0;
                        // Block by block: the modulated settings and tempo for this block, then all 16 layers, each timed.
                        for (int b = 0; b < blocks; ++b)
                        {
                            const double t = (double) (b * kBlock) / sr;
                            const double lfo = std::sin(2.0 * juce::MathConstants<double>::pi * 3.0 * t);   // a 3 Hz LFO
                            PhraseSettings m = s;
                            if (mod == Mod::pitchLfo) m.pitchSemi = (float) (2.0 * lfo);         // +/-2 semitones
                            if (mod == Mod::holdLfo)  m.holdMs    = (float) (10.0 + 5.0 * lfo);  // 5 to 15 ms
                            const double tempo = mod == Mod::tempoRamp ? bpm + 20.0 * t : bpm;   // +20 BPM a second
                            PhraseClock c;
                            c.playing = true; c.bpm = tempo; c.sampleRate = sr; c.beatsPerSample = tempo / 60.0 / sr;
                            c.startBeat = beat;
                            // The hit's frame in this block, worked out as the scheduler does (the beat summed block by block drifts by
                            // rounding, so a beat-range test can pick the block before).
                            const double toHit = (1.0 - beat) / c.beatsPerSample;
                            const bool holdsHit = toHit > -1.0e-9 && std::ceil(toHit - 1.0e-9) < (double) kBlock;
                            beat += (double) kBlock * c.beatsPerSample;
                            double total = 0.0;
                            for (int l = 0; l < kLayers; ++l)
                            {
                                out.clear();
                                const double t0 = nowMs();
                                layers[(size_t) l]->render(loop, m, c, out, kBlock);
                                const double dt = nowMs() - t0;
                                total += dt;
                                if (holdsHit) hitCost[(size_t) l] = dt;
                            }
                            if (holdsHit) hitBlock = b;
                            if (total > worst) { worst = total; worstBlock = b; }
                        }
                        worstFromHit = worstBlock - hitBlock;
                        return worst;
                    };

                    // Forced: started on the hit, nothing primed ahead; its per-layer hit-block median is the fallback yardstick.
                    const int after = (int) std::ceil(0.03 * sr / kBlock);
                    const int aheadBlocks = (int) std::ceil(0.5 / bps / kBlock) + after;   // from beat 0.5 to 30 ms past the hit
                    std::vector<double> forcedCost, scratch;
                    run(0.5, aheadBlocks, Mod::none, scratch);   // warm-up
                    double forcedWorst = 1.0e9;
                    for (int round = 0; round < 3; ++round)   // the best of three, so one preemption does not set the figure
                    {
                        std::vector<double> f;
                        const double wf = run(1.0, after, Mod::none, f);
                        if (wf < forcedWorst) { forcedWorst = wf; forcedCost = f; }
                    }
                    std::vector<double> sorted = forcedCost;
                    std::sort(sorted.begin(), sorted.end());
                    const double median = sorted[(size_t) kLayers / 2];

                    // Ahead: unmodulated, then with each kind of modulation that changes the hit's key from call to call.
                    for (Mod mod : { Mod::none, Mod::pitchLfo, Mod::holdLfo, Mod::tempoRamp })
                    {
                        std::vector<double> aheadCost;
                        double aheadWorst = 1.0e9;
                        int worstAt = 0;
                        for (int round = 0; round < 3; ++round)
                        {
                            std::vector<double> a;
                            const double wa = run(0.5, aheadBlocks, mod, a);
                            if (wa < aheadWorst) { aheadWorst = wa; aheadCost = a; worstAt = worstFromHit; }
                        }
                        int fallbacks = 0;
                        for (double c : aheadCost) if (c > 0.5 * median) ++fallbacks;
                        const char* label = mod == Mod::none ? "steady" : mod == Mod::pitchLfo ? "pitch-LFO" : mod == Mod::holdLfo ? "hold-LFO" : "tempo-ramp";
                        logMessage(juce::String::formatted("PERF16 sr=%.0f", sr) + " window=" + (shortWindow ? "short" : "default") + " " + label
                                   + juce::String::formatted(" strength=%.0f deadline64=%.3fms | primed ahead: worst block (16 layers) %.3f ms (%.2fx deadline) at hit%+d"
                                                             " | started on the hit: worst block %.3f ms (%.2fx) | fallbacks %d of %d (hit-block cost over half the forced median %.3f ms)",
                                                             (double) strength, deadlineMs, aheadWorst, aheadWorst / deadlineMs, worstAt,
                                                             forcedWorst, forcedWorst / deadlineMs, fallbacks, kLayers, median));
                    }
                }
        }
        expect(true);   // a probe: it records numbers and never fails on load
    }
};

static StretchPrimeAheadPerfProbe stretchPrimeAheadPerfProbe;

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
