// The slice player: native playback is the source exactly, a new slice cuts the old one through the declick
// fade (no step in the output), rate and reverse move the read position, and the slice's neighbours never leak in.

#include "Audio/SlicePlayer.h"

#include "Tests/AliasMeasure.h"   // mu-core: the shared alias measurement

#include <juce_core/juce_core.h>

#include <cmath>
#include <vector>

using namespace mu_tilate;

namespace
{
constexpr double kSr = 48000.0;

// A source whose sample i holds (i + 1) / 1000, so a position is readable from the value.
juce::AudioBuffer<float> ramp(int n, int channels = 1)
{
    juce::AudioBuffer<float> b(channels, n);
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < n; ++i) b.setSample(c, i, (float) (i + 1) / 1000.0f);
    return b;
}

SliceParams noFades()
{
    SliceParams p;
    p.fadeInMs = 0.0f; p.fadeOutMs = 0.0f;
    return p;
}
}

struct SlicePlayerTests : public juce::UnitTest
{
    SlicePlayerTests() : juce::UnitTest("Slice player", "mu-tilate") {}

    void runTest() override
    {
        beginTest("native rate with no fades plays the slice exactly, then stops");
        {
            auto src = ramp(100);
            SlicePlayer p; p.prepare(kSr);
            p.trigger(&src, { 10, 30 }, noFades());
            juce::AudioBuffer<float> out(1, 64); out.clear();
            p.render(out, 64);
            // The last slice sample is attenuated by the one-sample fade-out minimum only when fades are on; here it is exact.
            for (int i = 0; i < 20; ++i)
                expectWithinAbsoluteError(out.getSample(0, i), src.getSample(0, 10 + i), 1.0e-6f);
            for (int i = 20; i < 64; ++i) expectEquals(out.getSample(0, i), 0.0f);
            expect(! p.isActive());
        }

        beginTest("a mono source plays in both output channels");
        {
            auto src = ramp(50);
            SlicePlayer p; p.prepare(kSr);
            p.trigger(&src, { 0, 40 }, noFades());
            juce::AudioBuffer<float> out(2, 16); out.clear();
            p.render(out, 16);
            for (int i = 0; i < 16; ++i) expectEquals(out.getSample(0, i), out.getSample(1, i));
        }

        beginTest("the slice's neighbours never leak into the output");
        {
            auto src = ramp(100);
            SlicePlayer p; p.prepare(kSr);
            p.trigger(&src, { 40, 60 }, noFades());
            juce::AudioBuffer<float> out(1, 64); out.clear();
            p.render(out, 64);
            float lo = 1.0e9f, hi = -1.0e9f;
            for (int i = 0; i < 20; ++i) { lo = std::min(lo, out.getSample(0, i)); hi = std::max(hi, out.getSample(0, i)); }
            expectGreaterOrEqual(lo, 0.041f - 1.0e-6f);
            expectLessOrEqual(hi, 0.060f + 1.0e-6f);
        }

        beginTest("rate 2 reads every other sample, so the slice takes half as long");
        {
            auto src = ramp(100);
            SlicePlayer p; p.prepare(kSr);
            auto sp = noFades(); sp.rate = 2.0f;
            p.trigger(&src, { 0, 40 }, sp);
            juce::AudioBuffer<float> out(1, 40); out.clear();
            p.render(out, 40);
            // Above rate 1 the read is a windowed sinc reaching 4 zero crossings x speed 2 = 8 source samples each side. Where
            // that stays inside the slice (2i - 8 >= 0 and 2i + 8 <= 39) the symmetric kernel reads a ramp exactly.
            for (int i = 4; i <= 15; ++i)
                expectWithinAbsoluteError(out.getSample(0, i), src.getSample(0, 2 * i), 1.0e-5f);
            // Nearer the edges the kernel's outer taps repeat the clamped edge sample, which bends a ramp slightly: the read
            // stays within two source steps of the ideal and inside the slice's values.
            for (int i : { 0, 1, 2, 3, 16, 17 })
            {
                expectWithinAbsoluteError(out.getSample(0, i), src.getSample(0, 2 * i), 0.002f);
                expect(out.getSample(0, i) >= src.getSample(0, 0) - 1.0e-6f && out.getSample(0, i) <= src.getSample(0, 39) + 1.0e-6f,
                       "the edge read stays inside the slice's values");
            }
            expectEquals(out.getSample(0, 30), 0.0f);
        }

        beginTest("reverse plays the slice backwards");
        {
            auto src = ramp(100);
            SlicePlayer p; p.prepare(kSr);
            auto sp = noFades(); sp.reverse = true;
            p.trigger(&src, { 10, 30 }, sp);
            juce::AudioBuffer<float> out(1, 24); out.clear();
            p.render(out, 24);
            for (int i = 0; i < 20; ++i)
                expectWithinAbsoluteError(out.getSample(0, i), src.getSample(0, 29 - i), 1.0e-6f);
        }

        beginTest("fades: the first and last samples of a slice are attenuated, the middle is untouched");
        {
            juce::AudioBuffer<float> src(1, 4800);
            for (int i = 0; i < 4800; ++i) src.setSample(0, i, 1.0f);
            SlicePlayer p; p.prepare(kSr);
            p.trigger(&src, { 0, 4800 }, SliceParams {});
            juce::AudioBuffer<float> out(1, 4800); out.clear();
            p.render(out, 4800);
            expectLessThan(out.getSample(0, 0), 0.1f);
            expectWithinAbsoluteError(out.getSample(0, 2400), 1.0f, 1.0e-6f);
            expectLessThan(out.getSample(0, 4799), 0.1f);
        }

        beginTest("a new slice cuts the sounding one through the cut fade: no step larger than the fade allows");
        {
            juce::AudioBuffer<float> src(1, 48000);
            for (int i = 0; i < 48000; ++i) src.setSample(0, i, 1.0f);   // a constant, so any step is the fade
            SlicePlayer p; p.prepare(kSr);
            p.trigger(&src, { 0, 40000 }, noFades());
            juce::AudioBuffer<float> out(1, 1000); out.clear();
            p.render(out, 500);
            // The second slice is silent (empty range): the first must fall to 0 over kCutFadeMs, not at once.
            p.trigger(&src, { 0, 0 }, noFades());
            juce::AudioBuffer<float> tail(1, 500); tail.clear();
            p.render(tail, 500);
            float maxStep = std::abs(tail.getSample(0, 0) - 1.0f);
            for (int i = 1; i < 500; ++i) maxStep = std::max(maxStep, std::abs(tail.getSample(0, i) - tail.getSample(0, i - 1)));
            expectLessThan(maxStep, 2.0f / (float) (SlicePlayer::kCutFadeMs * 0.001 * kSr));
            expectEquals(tail.getSample(0, 499), 0.0f);
            expect(! p.isActive());
        }

        beginTest("a slice past the end of the loop is clamped; an empty one only cuts");
        {
            auto src = ramp(100);
            SlicePlayer p; p.prepare(kSr);
            p.trigger(&src, { 90, 500 }, noFades());
            juce::AudioBuffer<float> out(1, 32); out.clear();
            p.render(out, 32);
            expectWithinAbsoluteError(out.getSample(0, 9), src.getSample(0, 99), 1.0e-6f);
            expectEquals(out.getSample(0, 10), 0.0f);
            p.trigger(nullptr, { 0, 10 }, noFades());
            expect(! p.isActive());
        }
    }
};

static SlicePlayerTests slicePlayerTests;

// What re-pitching puts below Nyquist that is not a harmonic: a band-limited saw played at rate 1 to 4. Above rate 1 the
// player reads through a windowed sinc whose cutoff falls with the speed; a plain Catmull-Rom read, computed here, folds
// the source's top octave back. Above rate 1 the player's strongest alias below 15 kHz must sit kRepitchAliasMarginDb under
// the plain read's.
struct SlicePlayerAliasMeasure : public juce::UnitTest
{
    SlicePlayerAliasMeasure() : juce::UnitTest("Slice player: re-pitch alias measure", "mu-tilate") {}

    // Measured at rates 2 / 3 / 4: the player -58 / -59 / -52 dB below 15 kHz, the plain read -30 / -27 / -24 dB, so about
    // 28 dB better; 15 dB leaves room for small kernel changes but fails if the low-pass is lost.
    static constexpr double kRepitchAliasMarginDb = 15.0;

    // A plain 4-point Catmull-Rom read of src at pos (the player's read at and below rate 1), neighbours clamped to the buffer.
    static float catmullRom(const juce::AudioBuffer<float>& src, double pos)
    {
        const int n = src.getNumSamples();
        const int i0 = (int) std::floor(pos);
        const float f = (float) (pos - (double) i0);
        auto at = [&](int i) { return src.getSample(0, juce::jlimit(0, n - 1, i)); };
        const float y0 = at(i0 - 1), y1 = at(i0), y2 = at(i0 + 1), y3 = at(i0 + 2);
        return y1 + 0.5f * f * (y2 - y0 + f * (2.0f * y0 - 5.0f * y1 + 4.0f * y2 - y3 + f * (3.0f * (y1 - y2) + y3 - y0)));
    }

    void runTest() override
    {
        beginTest("a band-limited 523 Hz saw re-pitched at rate 1, 2, 3 and 4: above rate 1 it aliases well below a plain Catmull-Rom read");
        {
            constexpr int kOrder = 15, kLen = 1 << kOrder, kSettle = 2048;
            constexpr double kF0 = 523.0;   // sr / f0 is not a whole number at any of the rates, so folds fall between harmonics

            // The source: every saw harmonic below Nyquist (45 of them), so all of the source is legitimate and any fold is the player's.
            const int srcLen = (kSettle + kLen) * 4 + 64;
            juce::AudioBuffer<float> src(1, srcLen);
            for (int i = 0; i < srcLen; ++i)
            {
                double acc = 0.0;
                for (int k = 1; (double) k * kF0 < 0.5 * kSr; ++k)   // additive band-limited saw
                    acc += std::sin(6.283185307179586 * kF0 * (double) k * (double) i / kSr) / (double) k;
                src.setSample(0, i, (float) (0.5 * 2.0 / 3.141592653589793 * acc));
            }

            for (const float rate : { 1.0f, 2.0f, 3.0f, 4.0f })
            {
                SlicePlayer player; player.prepare(kSr);
                SliceParams sp; sp.rate = rate;
                player.trigger(&src, { 0, srcLen }, sp);
                // Render in 512-sample blocks; the player adds into the buffer, so each block starts cleared.
                std::vector<float> out((size_t) (kSettle + kLen));
                juce::AudioBuffer<float> buf(1, 512);
                for (int s = 0; s < (int) out.size(); s += 512)
                {
                    const int n = juce::jmin(512, (int) out.size() - s);
                    buf.clear();
                    player.render(buf, n);
                    for (int i = 0; i < n; ++i) out[(size_t) (s + i)] = buf.getSample(0, i);
                }
                const auto r = mu_test::alias::analyse(out, kSettle, kOrder, kF0 * (double) rate, kSr);
                logMessage("rate " + juce::String(rate, 0) + " (" + juce::String(kF0 * rate, 0) + " Hz): strongest "
                           + juce::String(r.strongestDb, 1) + " dB at " + juce::String(r.strongestHz / 1000.0, 2) + " kHz, below 15 kHz "
                           + juce::String(r.audibleDb, 1) + " dB at " + juce::String(r.audibleHz / 1000.0, 2) + " kHz, floor "
                           + juce::String(r.floorDb, 1) + " dB");
                expect(r.finite, "the re-pitched output is finite");
                if (rate <= 1.0f) continue;   // at rate 1 there is nothing to fold

                // The reference: the same saw read plainly at the same rate, position rate x n from the slice start.
                std::vector<float> ref(out.size());
                for (size_t n = 0; n < ref.size(); ++n) ref[n] = catmullRom(src, (double) rate * (double) n);
                const auto q = mu_test::alias::analyse(ref, kSettle, kOrder, kF0 * (double) rate, kSr);
                logMessage("  plain Catmull-Rom read: below 15 kHz " + juce::String(q.audibleDb, 1) + " dB at "
                           + juce::String(q.audibleHz / 1000.0, 2) + " kHz, floor " + juce::String(q.floorDb, 1) + " dB");
                expect(r.audibleDb <= q.audibleDb - kRepitchAliasMarginDb,
                       "rate " + juce::String(rate, 0) + ": the strongest alias below 15 kHz (" + juce::String(r.audibleDb, 1)
                           + " dB) is not " + juce::String(kRepitchAliasMarginDb, 0) + " dB below the plain read's ("
                           + juce::String(q.audibleDb, 1) + " dB)");
            }
        }
    }
};

static SlicePlayerAliasMeasure slicePlayerAliasMeasure;
