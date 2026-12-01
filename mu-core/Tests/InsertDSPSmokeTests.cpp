// Insert algorithm DSP smoke tests.
//
// Verify two regression-prone properties for all 14 insert algorithms:
//   1. process() runs without crash or NaN/Inf output.
//   2. KarplusStrongInsert output level responds when the engine carries
//      audible energy (the prior insertOutput-trim check is now redundant
//      since Stage 36 removed the per-algorithm gain stage on Karplus).
//
// These are not golden-master tests - exact DSP output is not asserted.
// The goals are: (a) no crash, (b) no NaN/Inf in output buffer, (c) the
// Karplus loop produces non-zero output when fed an impulse.

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>
#include <vector>
#include "Audio/FX/Algorithms/NoneInsert.h"
#include "Audio/FX/Algorithms/SoftClipInsert.h"
#include "Audio/FX/Algorithms/HardClipInsert.h"
#include "Audio/FX/Algorithms/FoldInsert.h"
#include "Audio/FX/Algorithms/BitcrusherInsert.h"
#include "Audio/FX/Algorithms/ClipperInsert.h"
#include "Audio/FX/Algorithms/EqInsert.h"
#include "Audio/FX/Algorithms/CompressorLimiterInsert.h"
#include "Audio/FX/Algorithms/RingModInsert.h"
#include "Audio/FX/Algorithms/TapeSatInsert.h"
#include "Audio/FX/Algorithms/OverdriveInsert.h"
#include "Audio/FX/Algorithms/TapeDelayInsert.h"
#include "Audio/FX/Algorithms/TapeSpringInsert.h"
#include "Audio/FX/Algorithms/KarplusStrongInsert.h"
#include "Audio/FX/Algorithms/VocoderInsert.h"
#include "Audio/VoiceParams.h"
#include "Audio/InsertSlotConfig.h"
#include "Audio/InsertProcessor.h"
static float rmsOf(const juce::AudioBuffer<float>& buf, int ns)
{
    float sum = 0.0f;
    const float* data = buf.getReadPointer(0);
    for (int i = 0; i < ns; ++i) sum += data[i] * data[i];
    return std::sqrt(sum / (float)juce::jmax(1, ns));
}

static bool hasNaN(const juce::AudioBuffer<float>& buf, int nCh, int ns)
{
    for (int ch = 0; ch < nCh; ++ch)
    {
        const float* data = buf.getReadPointer(ch);
        for (int i = 0; i < ns; ++i)
            if (!std::isfinite(data[i])) return true;
    }
    return false;
}

// Stage 36: helper to set a slot using ACTUAL value (test reads more clearly
// than the normalised 0..1 storage). Routes through actualToNorm for the
// active algorithm's slot range.
static void setSlot(VoiceParams& p, int slot, float actual)
{
    p.insertParam[slot] = mu_ui::actualToNorm(actual, p.insertAlgo, slot);
}

class InsertDSPSmokeTest : public juce::UnitTest
{
public:
    InsertDSPSmokeTest() : juce::UnitTest ("Insert DSP smoke", "DSP") {}

    void runTest() override
    {
        constexpr double kSR = 48000.0;
        constexpr int    kNs = 512;

        // ── KarplusStrongInsert ───────────────────────────────────────────────
        beginTest ("Karplus: no crash, no NaN");
        {
            KarplusStrongInsert k;
            k.prepare(kSR, kNs);

            juce::AudioBuffer<float> buf(2, kNs);
            buf.clear();
            buf.setSample(0, 0, 1.0f);
            buf.setSample(1, 0, 1.0f);

            VoiceParams p;
            p.insertAlgo = 11;       // Karplus
            setSlot(p, 0, 0.0f);     // Note C
            setSlot(p, 1, 1.0f);     // Octave 1
            setSlot(p, 2, 80.0f);    // Feedback 80%
            setSlot(p, 3, 5000.0f);  // LPF 5 kHz

            float gr = 0.0f;
            k.process(buf, kNs, 2, p, gr);
            expect (!hasNaN(buf, 2, kNs), "Karplus produced NaN/Inf");
        }

        beginTest ("Karplus: high feedback produces non-zero output on impulse");
        {
            KarplusStrongInsert k;
            k.prepare(kSR, kNs);
            juce::AudioBuffer<float> buf(1, kNs);
            buf.clear();
            buf.setSample(0, 0, 0.5f);

            VoiceParams p;
            p.insertAlgo = 11;
            setSlot(p, 0, 0.0f);
            setSlot(p, 1, 2.0f);
            setSlot(p, 2, 90.0f);
            setSlot(p, 3, 10000.0f);

            float gr = 0.0f;
            k.process(buf, kNs, 1, p, gr);
            const float rms = rmsOf(buf, kNs);
            expect (rms > 1e-6f, "Karplus produced no output - feedback may be broken (RMS=" + juce::String(rms) + ")");
        }

        beginTest ("Karplus: a sustained sine and a DC offset stay bounded at 75 % and 100 % feedback");
        {
            // The feedback term is soft-limited, so the resonant part cannot run away whatever the input holds.
            for (const float feedback : { 75.0f, 100.0f })
                for (const bool dc : { false, true })
                {
                    KarplusStrongInsert k;
                    k.prepare(kSR, kNs);
                    VoiceParams p;
                    p.insertAlgo = 11;
                    setSlot(p, 0, 0.0f);
                    setSlot(p, 1, 2.0f);
                    setSlot(p, 2, feedback);
                    setSlot(p, 3, 10000.0f);

                    constexpr float inPeak = 0.5f;
                    float outPeak = 0.0f;
                    bool finite = true;
                    long n = 0;
                    for (int block = 0; block < 200; ++block)
                    {
                        juce::AudioBuffer<float> buf(1, kNs);
                        for (int i = 0; i < kNs; ++i, ++n)
                            buf.setSample(0, i, dc ? inPeak : inPeak * std::sin(2.0f * juce::MathConstants<float>::pi * 1000.0f * (float) n / (float) kSR));
                        float gr = 0.0f;
                        k.process(buf, kNs, 1, p, gr);
                        for (int i = 0; i < kNs; ++i)
                        {
                            finite = finite && std::isfinite(buf.getSample(0, i));
                            outPeak = juce::jmax(outPeak, std::abs(buf.getSample(0, i)));
                        }
                    }
                    const auto what = juce::String(dc ? "DC" : "1 kHz sine") + " at " + juce::String((int) feedback) + " % feedback";
                    expect (finite, what + ": non-finite output");
                    expect (outPeak <= inPeak + 1.0f, what + ": output peak " + juce::String(outPeak, 3) + " exceeds input peak + 1");
                }
        }

        beginTest ("InsertProcessor: the post-drive tone filter has no step when the tone knob leaves the fully-open end");
        {
            // While the tone is open (19 kHz or more) the filter follows the signal, so switching it on starts from the
            // signal rather than from a stale value.
            InsertProcessor ip;
            ip.prepare(kSR, kNs);
            VoiceParams p;
            p.insertAlgo = 1;                 // SoftClip, Drive 0 = near passthrough
            setSlot(p, 0, 0.0f);
            setSlot(p, 3, 20000.0f);          // tone open
            auto sineBlock = [&](long start)
            {
                juce::AudioBuffer<float> b(2, kNs);
                for (int i = 0; i < kNs; ++i)
                    for (int c = 0; c < 2; ++c)
                        b.setSample(c, i, 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * 200.0f * (float) (start + i) / (float) kSR));
                return b;
            };
            long pos = 0;
            float last = 0.0f;
            for (int block = 0; block < 4; ++block)
            {
                auto b = sineBlock(pos);
                ip.process(b, kNs, 2, p);
                last = b.getSample(0, kNs - 1);
                pos += kNs;
            }
            setSlot(p, 3, 5000.0f);           // tone closes to 5 kHz
            auto b = sineBlock(pos);
            ip.process(b, kNs, 2, p);
            // A 200 Hz sine at 0.5 moves at most about 0.013 per sample; a stale filter would step by about 0.25.
            expect (std::abs(b.getSample(0, 0) - last) < 0.05f,
                    "tone switch-on stepped by " + juce::String(std::abs(b.getSample(0, 0) - last), 4));
        }

        beginTest ("InsertProcessor: an algorithm left with feedback in it starts silent when selected again (Tape Delay, off and back)");
        {
            // Plays a tone into Tape Delay (Time 250 ms, Feedback 90 %), optionally switches to None for one block, then
            // feeds silence on Tape Delay for a second; returns the largest output sample over that second.
            auto tailAfter = [&](bool switchAway)
            {
                InsertProcessor ip;
                ip.prepare(kSR, kNs);
                VoiceParams p;
                p.insertAlgo = 15;
                setSlot(p, 0, 250.0f);
                setSlot(p, 1, 90.0f);
                setSlot(p, 2, 100.0f);
                setSlot(p, 3, 0.0f);
                long pos = 0;
                // Phase 1: half a second of a 300 Hz tone fills the delay line and its feedback loop.
                for (int b = 0; b < 48; ++b, pos += kNs)
                {
                    juce::AudioBuffer<float> buf(2, kNs);
                    for (int i = 0; i < kNs; ++i)
                        for (int c = 0; c < 2; ++c)
                            buf.setSample(c, i, 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * 300.0f * (float) (pos + i) / (float) kSR));
                    ip.process(buf, kNs, 2, p);
                }
                // Phase 2: one silent block on None, then back to Tape Delay.
                if (switchAway)
                {
                    VoiceParams none;
                    none.insertAlgo = 0;
                    juce::AudioBuffer<float> buf(2, kNs); buf.clear();
                    ip.process(buf, kNs, 2, none);
                }
                // Phase 3: a second of silence; any output is what the delay still held.
                float peak = 0.0f;
                for (int b = 0; b < 94; ++b)
                {
                    juce::AudioBuffer<float> buf(2, kNs); buf.clear();
                    ip.process(buf, kNs, 2, p);
                    peak = juce::jmax(peak, buf.getMagnitude(0, kNs));
                }
                return peak;
            };
            const float kept = tailAfter(false), switched = tailAfter(true);
            expect (kept > 0.05f, "control: without a switch the echoes ring on (peak " + juce::String(kept, 4) + ")");
            expect (switched < 1.0e-4f, "after the switch the old echoes came back (peak " + juce::String(switched, 6) + ")");
        }

        // ── VocoderInsert (mono) ─────────────────────────────────────────────
        beginTest ("Vocoder mono: no crash, no NaN on impulse");
        {
            VocoderInsert v(false);
            v.prepare(kSR, kNs);

            juce::AudioBuffer<float> buf(2, kNs);
            buf.clear();
            buf.setSample(0, 0, 1.0f);
            buf.setSample(1, 0, 1.0f);

            VoiceParams p;
            p.insertAlgo = 12;
            setSlot(p, 0, 0.0f);   // Wave: Saw
            setSlot(p, 1, 0.0f);   // Unison index 0 (1 voice)
            setSlot(p, 2, 1.0f);   // Octave 1
            setSlot(p, 3, 3.0f);   // Note D (idx 3 -> "D")

            float gr = 0.0f;
            v.process(buf, kNs, 2, p, gr);
            expect (!hasNaN(buf, 2, kNs), "Vocoder produced NaN/Inf");
        }

        // ── VocoderInsert (stereo) ────────────────────────────────────────────
        beginTest ("VocoderSt: no crash, no NaN on impulse");
        {
            VocoderInsert v(true);
            v.prepare(kSR, kNs);

            juce::AudioBuffer<float> buf(2, kNs);
            buf.clear();
            buf.setSample(0, 0, 1.0f);
            buf.setSample(1, 0, 1.0f);

            VoiceParams p;
            p.insertAlgo = 13;
            setSlot(p, 0, 0.0f);
            setSlot(p, 1, 0.0f);
            setSlot(p, 2, 1.0f);
            setSlot(p, 3, 3.0f);

            float gr = 0.0f;
            v.process(buf, kNs, 2, p, gr);
            expect (!hasNaN(buf, 2, kNs), "VocoderSt produced NaN/Inf");
        }

        // ── Noise carriers are seeded per slot ───────────────────────────────
        beginTest ("Vocoder white-noise carrier: slots 0 and 1 decorrelate, equal indices match, reset equals fresh");
        {
            constexpr int kLen = 8192;
            VoiceParams p;
            p.insertAlgo = 12;
            setSlot(p, 0, 2.0f);   // Wave: White noise

            // Renders kLen samples of a fixed two-sine modulator through a vocoder serving `slot`.
            auto render = [&](VocoderInsert& v, int slot, bool resetFirst)
            {
                v.prepare(kSR, kLen);
                v.setSlotIndex(slot);
                if (resetFirst) { juce::AudioBuffer<float> junk(2, 256); junk.clear(); float g = 0.0f; v.process(junk, 256, 2, p, g); v.reset(); }
                juce::AudioBuffer<float> buf(2, kLen);
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < kLen; ++i)
                        buf.setSample(ch, i, 0.4f * std::sin(0.031f * (float) i) + 0.3f * std::sin(0.173f * (float) i));
                float gr = 0.0f;
                v.process(buf, kLen, 2, p, gr);
                std::vector<float> out((size_t) kLen);
                for (int i = 0; i < kLen; ++i) out[(size_t) i] = buf.getSample(0, i);
                return out;
            };

            VocoderInsert a(false), b(false), c(false), d(false);
            const auto s0  = render(a, 0, false);
            const auto s1  = render(b, 1, false);
            const auto s0b = render(c, 0, false);
            const auto s0r = render(d, 0, true);

            double dot = 0.0, na = 0.0, nb = 0.0;
            for (int i = 0; i < kLen; ++i)
            {
                dot += (double) s0[(size_t) i] * s1[(size_t) i];
                na  += (double) s0[(size_t) i] * s0[(size_t) i];
                nb  += (double) s1[(size_t) i] * s1[(size_t) i];
            }
            const double corr = dot / std::sqrt(juce::jmax(1.0e-30, na * nb));
            expect (na > 1.0e-6 && nb > 1.0e-6, "the vocoder rendered silence");
            expect (std::abs(corr) < 0.5, "slots 0 and 1 produce correlated noise carriers (corr=" + juce::String(corr) + ")");
            expect (s0 == s0b, "two slots of the same index must render identically");
            expect (s0 == s0r, "a reset slot must render like a fresh slot of the same index");
        }

        // ── Bitcrusher dither is seeded per slot ─────────────────────────────
        beginTest ("Bitcrusher dither: slots 0 and 1 decorrelate, equal indices match, reset equals fresh");
        {
            constexpr int kLen = 8192;
            VoiceParams p;
            p.insertAlgo = 4;
            setSlot(p, 0, 2.0f);     // 2 bits: a step of 0.5
            setSlot(p, 1, 48000.0f); // full rate: every sample is quantised
            setSlot(p, 2, 100.0f);   // full dither

            // A DC input on the quantiser's decision threshold, so the dither alone picks each output level.
            auto render = [&](BitcrusherInsert& b, int slot, bool resetFirst)
            {
                b.prepare(kSR, kLen);
                b.setSlotIndex(slot);
                if (resetFirst) { juce::AudioBuffer<float> junk(2, 256); junk.clear(); float g = 0.0f; b.process(junk, 256, 2, p, g); b.reset(); }
                juce::AudioBuffer<float> buf(2, kLen);
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < kLen; ++i)
                        buf.setSample(ch, i, 0.25f);
                float gr = 0.0f;
                b.process(buf, kLen, 2, p, gr);
                std::vector<float> out((size_t) kLen);
                for (int i = 0; i < kLen; ++i) out[(size_t) i] = buf.getSample(0, i);
                return out;
            };

            BitcrusherInsert a, b, c, d;
            const auto s0  = render(a, 0, false);
            const auto s1  = render(b, 1, false);
            const auto s0b = render(c, 0, false);
            const auto s0r = render(d, 0, true);

            // Correlation of the zero-mean parts: the shared DC level would otherwise read as similarity.
            double m0 = 0.0, m1 = 0.0;
            for (int i = 0; i < kLen; ++i) { m0 += s0[(size_t) i]; m1 += s1[(size_t) i]; }
            m0 /= kLen; m1 /= kLen;
            double dot = 0.0, na = 0.0, nb = 0.0;
            for (int i = 0; i < kLen; ++i)
            {
                const double x = s0[(size_t) i] - m0, y = s1[(size_t) i] - m1;
                dot += x * y; na += x * x; nb += y * y;
            }
            const double corr = dot / std::sqrt(juce::jmax(1.0e-30, na * nb));
            expect (na > 1.0e-6 && nb > 1.0e-6, "the dither did not move the output");
            expect (std::abs(corr) < 0.2, "slots 0 and 1 produce correlated dither (corr=" + juce::String(corr) + ")");
            expect (s0 == s0b, "two slots of the same index must render identically");
            expect (s0 == s0r, "a reset slot must render like a fresh slot of the same index");
        }
    }
};

static InsertDSPSmokeTest insertDSPSmokeTest;

// ── All-algorithm smoke test ──────────────────────────────────────────────────
// Verifies every insert algorithm (0-13) runs without crash or NaN on a
// stereo impulse, using each algorithm's per-slot configuration via the
// generic insertParam[N] storage.
class InsertAllAlgosSmokeTest : public juce::UnitTest
{
public:
    InsertAllAlgosSmokeTest() : juce::UnitTest ("Insert all-algos smoke", "DSP") {}

    void smokeAlgo (InsertAlgorithmBase& algo, const char* algoName,
                    VoiceParams p, double sr = 48000.0, int ns = 512)
    {
        algo.prepare(sr, ns);

        juce::AudioBuffer<float> buf(2, ns);
        buf.clear();
        buf.setSample(0, 0, 0.5f);
        buf.setSample(1, 0, 0.5f);

        float gr = 0.0f;
        algo.process(buf, ns, 2, p, gr);

        expect (!hasNaN(buf, 2, ns),
                juce::String(algoName) + " produced NaN/Inf");
        expect (std::isfinite(gr),
                juce::String(algoName) + " grOut is non-finite");
    }

    // Build a VoiceParams configured for `algo` with sensible per-slot values,
    // storing them as normalised 0..1 via the per-algo config table.
    VoiceParams makeParams(int algo, std::initializer_list<float> actualSlotValues)
    {
        VoiceParams p;
        p.insertAlgo = algo;
        int s = 0;
        for (float v : actualSlotValues)
        {
            if (s >= mu_ui::kInsertSlotCount) break;
            p.insertParam[s] = mu_ui::actualToNorm(v, algo, s);
            ++s;
        }
        return p;
    }

    void runTest() override
    {
        beginTest ("algo 0: NoneInsert - no crash, no NaN");
        { NoneInsert a; smokeAlgo(a, "NoneInsert", makeParams(0, {})); }

        beginTest ("algo 1: SoftClipInsert - no crash, no NaN");
        { SoftClipInsert a; smokeAlgo(a, "SoftClipInsert", makeParams(1, { 30.0f, 0.0f, 0.0f, 20000.0f })); }

        beginTest ("algo 2: HardClipInsert - no crash, no NaN");
        { HardClipInsert a; smokeAlgo(a, "HardClipInsert", makeParams(2, { 30.0f, 0.0f, 0.0f, 20000.0f })); }

        beginTest ("algo 3: FoldInsert - no crash, no NaN");
        { FoldInsert a; smokeAlgo(a, "FoldInsert", makeParams(3, { 30.0f, 0.0f, 0.0f, 20000.0f })); }

        beginTest ("algo 4: BitcrusherInsert - no crash, no NaN");
        { BitcrusherInsert a; smokeAlgo(a, "BitcrusherInsert", makeParams(4, { 8.0f, 8000.0f, 20.0f, 20000.0f })); }

        beginTest ("algo 5: ClipperInsert - no crash, no NaN");
        { ClipperInsert a; smokeAlgo(a, "ClipperInsert", makeParams(5, { 30.0f, 0.0f, 0.0f, 20000.0f })); }

        beginTest ("algo 6: EqInsert - no crash, no NaN");
        {
            EqInsert a;
            smokeAlgo(a, "EqInsert", makeParams(6, { 0.0f, 6.0f, 1000.0f, 0.0f }));
        }

        beginTest ("algo 7: CompressorInsert - no crash, no NaN");
        {
            VoiceParams cmp = makeParams(7, { 50.0f, 0.0f, 5.0f, 100.0f });
            CompressorLimiterInsert a;
            smokeAlgo(a, "CompressorInsert", cmp);
        }

        beginTest ("algo 8: LimiterInsert - no crash, no NaN");
        {
            VoiceParams lim = makeParams(8, { 50.0f, 0.0f, 1.0f, 50.0f });
            CompressorLimiterInsert a;
            smokeAlgo(a, "LimiterInsert", lim);
        }

        beginTest ("algo 9: RingModInsert - no crash, no NaN");
        {
            VoiceParams rm = makeParams(9, { 100.0f, 0.0f, 0.0f, 200.0f });
            RingModInsert a;
            smokeAlgo(a, "RingModInsert", rm);
        }

        beginTest ("algo 10: TapeSatInsert - no crash, no NaN");
        { TapeSatInsert a; smokeAlgo(a, "TapeSatInsert", makeParams(10, { 30.0f, 0.0f, 0.0f, 5000.0f })); }

        beginTest ("algo 14: OverdriveInsert - no crash, no NaN");
        { OverdriveInsert a; smokeAlgo(a, "OverdriveInsert", makeParams(14, { 60.0f, 0.0f, 50.0f, 5000.0f })); }

        beginTest ("algo 15: TapeDelayInsert - no crash, no NaN, even at runaway feedback and full wear");
        { TapeDelayInsert a; smokeAlgo(a, "TapeDelayInsert", makeParams(15, { 250.0f, 110.0f, 60.0f, 100.0f })); }

        beginTest ("algo 16: TapeSpringInsert - no crash, no NaN, in every mode and at full intensity");
        {
            for (float mode : { 1.0f, 4.0f, 7.0f, 11.0f, 12.0f })
            { TapeSpringInsert a; smokeAlgo(a, "TapeSpringInsert", makeParams(16, { mode, 80.0f, 100.0f, 100.0f })); }
        }

        beginTest ("algo 15: TapeDelayInsert - an impulse echoes at Time, each repeat is quieter, and runaway feedback stays bounded");
        {
            const double sr = 48000.0;
            const int total = (int) (sr * 1.6), block = 256;
            auto run = [&](float fbPct, float wearPct)
            {
                TapeDelayInsert a; a.prepare(sr, block);
                auto p = makeParams(15, { 250.0f, fbPct, 100.0f, wearPct });
                std::vector<float> out;
                float gr = 0.0f;
                for (int done = 0; done < total; done += block)
                {
                    juce::AudioBuffer<float> b(2, block); b.clear();
                    if (done == 0) { b.setSample(0, 0, 1.0f); b.setSample(1, 0, 1.0f); }
                    a.process(b, block, 2, p, gr);
                    for (int i = 0; i < block; ++i) out.push_back(b.getSample(0, i));
                }
                return out;
            };
            auto peakNear = [](const std::vector<float>& o, int centre, int half)
            {
                float m = 0.0f;
                for (int i = juce::jmax(0, centre - half); i < juce::jmin((int) o.size(), centre + half); ++i) m = juce::jmax(m, std::abs(o[(size_t) i]));
                return m;
            };
            const auto o = run(60.0f, 0.0f);
            const int t1 = (int) (0.25 * sr), t2 = 2 * t1;
            const float e1 = peakNear(o, t1, 40), e2 = peakNear(o, t2, 40), gap = peakNear(o, t1 / 2, 40);
            expect (e1 > 0.2f, "the first echo is missing at Time");
            expect (e2 > 0.02f && e2 < e1, "the second echo is missing or not quieter than the first");
            expect (gap < 0.05f, "there is signal between the echoes where a clean delay has none");

            const auto r = run(110.0f, 100.0f);
            float mx = 0.0f; bool finite = true;
            for (float v : r) { mx = juce::jmax(mx, std::abs(v)); finite = finite && std::isfinite(v); }
            expect (finite && mx < 2.0f, "runaway feedback grew without bound");
        }

        beginTest ("tempo sync: Tape Delay Time and Tape Spring Rate become sixteenth-note steps of the tempo");
        {
            const double sr = 48000.0;
            const int total = (int) (sr * 1.6), block = 256;
            // An impulse through the insert at `bpm`; returns the left channel.
            auto impulse = [&](InsertAlgorithmBase& a, VoiceParams p, double bpm)
            {
                a.prepare(sr, block);
                a.tempoBpm = bpm;
                std::vector<float> out;
                float gr = 0.0f;
                for (int done = 0; done < total; done += block)
                {
                    juce::AudioBuffer<float> b(2, block); b.clear();
                    if (done == 0) { b.setSample(0, 0, 1.0f); b.setSample(1, 0, 1.0f); }
                    a.process(b, block, 2, p, gr);
                    for (int i = 0; i < block; ++i) out.push_back(b.getSample(0, i));
                }
                return out;
            };
            // The index of the largest sample after `from`.
            auto peakAfter = [](const std::vector<float>& o, int from)
            {
                int best = from; float m = 0.0f;
                for (int i = from; i < (int) o.size(); ++i) if (std::abs(o[(size_t) i]) > m) { m = std::abs(o[(size_t) i]); best = i; }
                return best;
            };

            // Tape Delay, 4 sixteenths at 120 bpm = 0.5 s, whatever the Time knob's ms value would have been.
            auto pd = makeParams(15, { 250.0f, 0.0f, 100.0f, 0.0f });
            pd.insertSync = true;
            pd.insertParam[0] = mu_ui::insertSyncStepToNorm(4);
            const auto d = impulse(*std::make_unique<TapeDelayInsert>(), pd, 120.0);
            expect (std::abs(peakAfter(d, 2000) - (int) (0.5 * sr)) < 40, "the synced Tape Delay echo is not 4 sixteenths after the input");

            // The same step at 60 bpm is twice as long.
            const auto d60 = impulse(*std::make_unique<TapeDelayInsert>(), pd, 60.0);
            expect (std::abs(peakAfter(d60, 2000) - (int) (1.0 * sr)) < 40, "the synced Tape Delay echo does not follow the tempo");

            // Sync off: Time in ms as before, the tempo and the step position ignored.
            pd.insertSync = false;
            pd.insertParam[0] = mu_ui::actualToNorm(250.0f, 15, 0);
            const auto du = impulse(*std::make_unique<TapeDelayInsert>(), pd, 77.0);
            expect (std::abs(peakAfter(du, 2000) - (int) (0.25 * sr)) < 40, "the unsynced Tape Delay echo moved");

            // Tape Spring, mode 1 (head 1 only), Rate step 2 = 2 sixteenths = 0.25 s at 120 bpm.
            auto ps = makeParams(16, { 1.0f, 50.0f, 0.0f, 100.0f });
            ps.insertSync = true;
            ps.insertParam[1] = mu_ui::insertSyncStepToNorm(2);
            const auto sp = impulse(*std::make_unique<TapeSpringInsert>(), ps, 120.0);
            expect (std::abs(peakAfter(sp, 3000) - (int) (0.25 * sr)) < 60, "the synced Tape Spring first head is not 2 sixteenths after the input");
        }

        beginTest ("algo 14: OverdriveInsert - silence stays silent at any bias, and Bias adds even harmonics");
        {
            // Magnitude of `harmonic` x the test tone in a settled one-second render (Goertzel).
            auto harmonicLevel = [&](float biasPercent, int harmonic, bool silentInput)
            {
                constexpr double sr = 48000.0;
                constexpr int n = 48000;
                const double f0 = 1000.0;
                OverdriveInsert a;
                a.prepare(sr, n);
                juce::AudioBuffer<float> buf(2, n);
                for (int i = 0; i < n; ++i)
                    for (int c = 0; c < 2; ++c)
                        buf.setSample(c, i, silentInput ? 0.0f : 0.25f * (float) std::sin(2.0 * juce::MathConstants<double>::pi * f0 * i / sr));
                float gr = 0.0f;
                a.process(buf, n, 2, makeParams(14, { 50.0f, 0.0f, biasPercent, 20000.0f }), gr);
                if (silentInput)
                {
                    float peak = 0.0f;
                    for (int i = 0; i < n; ++i) peak = juce::jmax(peak, std::abs(buf.getSample(0, i)));
                    return (double) peak;
                }
                const double w = 2.0 * juce::MathConstants<double>::pi * f0 * harmonic / sr;
                double re = 0.0, im = 0.0;
                for (int i = n / 2; i < n; ++i)   // the second half: past the gain and DC-block settling
                {
                    re += buf.getSample(0, i) * std::cos(w * i);
                    im += buf.getSample(0, i) * std::sin(w * i);
                }
                return std::sqrt(re * re + im * im) / (n / 2);
            };
            for (const float bias : { 0.0f, 50.0f, 100.0f })
                expect(harmonicLevel(bias, 1, true) < 1.0e-3, "silence in gives silence out at bias " + juce::String(bias));
            // A loud low note at full drive: the clipped top is flat, not noisy (the ADAA large-|x| form's rounding error).
            {
                constexpr double sr = 48000.0;
                constexpr int n = 24000;
                OverdriveInsert a;
                a.prepare(sr, n);
                juce::AudioBuffer<float> buf(2, n);
                for (int i = 0; i < n; ++i)
                    for (int c = 0; c < 2; ++c)
                        buf.setSample(c, i, (float) std::sin(2.0 * juce::MathConstants<double>::pi * 50.0 * i / sr));
                float gr = 0.0f;
                a.process(buf, n, 2, makeParams(14, { 100.0f, 0.0f, 0.0f, 20000.0f }), gr);
                float worst = 0.0f;   // the largest sample-to-sample step inside the flat top
                for (int i = 4990; i < 5090; ++i)   // around the crest, a quarter of the way into the fifth cycle
                    worst = juce::jmax(worst, std::abs(buf.getSample(0, i) - buf.getSample(0, i - 1)));
                expect(worst < 0.05f, "the flat top is smooth (largest step " + juce::String(worst) + ")");
            }
            const double second0 = harmonicLevel(0.0f, 2, false), second100 = harmonicLevel(100.0f, 2, false);
            expect(second0 < 1.0e-3, "no second harmonic from the symmetric curve");
            expect(second100 > 20.0 * juce::jmax(second0, 1.0e-6), "Bias 100 % puts a clear second harmonic in");
        }
    }

private:
    static bool hasNaN(const juce::AudioBuffer<float>& buf, int nCh, int ns)
    {
        for (int ch = 0; ch < nCh; ++ch)
        {
            const float* d = buf.getReadPointer(ch);
            for (int i = 0; i < ns; ++i)
                if (!std::isfinite(d[i])) return true;
        }
        return false;
    }
};

static InsertAllAlgosSmokeTest insertAllAlgosSmokeTest;

// Inserts keep per-channel state for two channels. A buffer of more than two channels must leave channels 0
// and 1 exactly as a stereo buffer would, rather than the extra channels sharing (and corrupting) their state.
class InsertMultiChannelStateTest : public juce::UnitTest
{
public:
    InsertMultiChannelStateTest() : juce::UnitTest ("Insert state with more than two channels", "DSP") {}

    void runTest() override
    {
        constexpr double kSR = 48000.0;
        constexpr int    kNs = 512;

        for (const int algo : { 7, 8, 10 })   // Compressor, Limiter, TapeSat
        {
            beginTest ("algo " + juce::String(algo) + ": channels 2 and 3 do not disturb channels 0 and 1");

            VoiceParams p;
            p.insertAlgo = algo;
            if (algo == 10)
            {
                p.insertParam[0] = mu_ui::actualToNorm(60.0f,   algo, 0);   // Drive
                p.insertParam[3] = mu_ui::actualToNorm(4000.0f, algo, 3);   // Tone
            }
            else
            {
                p.insertParam[0] = mu_ui::actualToNorm(80.0f,   algo, 0);   // Threshold
                p.insertParam[2] = mu_ui::actualToNorm(5.0f,    algo, 2);   // Attack
                p.insertParam[3] = mu_ui::actualToNorm(100.0f,  algo, 3);   // Release
            }

            // Quiet sines on channels 0 and 1; a hard loud signal on the extra channels.
            auto fill = [&](juce::AudioBuffer<float>& b)
            {
                for (int ch = 0; ch < b.getNumChannels(); ++ch)
                    for (int i = 0; i < kNs; ++i)
                        b.setSample(ch, i, ch < 2 ? 0.2f * std::sin(0.05f * (float) i * (float) (ch + 1))
                                                  : (((i / 8) & 1) ? 0.95f : -0.95f));
            };
            auto run = [&](juce::AudioBuffer<float>& b)
            {
                std::unique_ptr<InsertAlgorithmBase> ins;
                if (algo == 10) ins = std::make_unique<TapeSatInsert>();
                else            ins = std::make_unique<CompressorLimiterInsert>();
                ins->prepare(kSR, kNs);
                float gr = 0.0f;
                for (int block = 0; block < 4; ++block)   // several blocks so the carried state matters
                {
                    fill(b);
                    ins->process(b, kNs, b.getNumChannels(), p, gr);
                }
            };

            juce::AudioBuffer<float> stereo(2, kNs), quad(4, kNs);
            run(stereo);
            run(quad);
            bool same = true;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < kNs; ++i)
                    same = same && quad.getSample(ch, i) == stereo.getSample(ch, i);
            expect(same, "channels 0 and 1 differ from the stereo result");
        }
    }
};

static InsertMultiChannelStateTest insertMultiChannelStateTest;
