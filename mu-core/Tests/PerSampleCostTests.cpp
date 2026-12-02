// Perf probe, not a check (category mu-core-perf, run only by name: mu-core-tests mu-core-perf). Measures the per-sample cost
// of three shared FX paths flagged by the DSP audit, each against a cheaper equivalent written here in the test, so the
// saving can be weighed before the product code changes:
//   1. Compressor / Limiter insert: log10 + pow per sample per channel for the gain (the pow runs even under threshold).
//   2. PhaserCore: sin + exp + tan per sample per channel for the swept all-pass coefficient.
//   3. TapeSpringEcho: the spring reverb runs in the four modes that have none.
// Each replica is a copy of the shipping loop with only the named part changed; the "now" replica is timed too, so the saving
// is measured replica against replica and the replica's faithfulness is visible against the real class. Each line also logs
// how far the cheaper form's output is from the real one. Nothing here can fail.
// A second group weighs the cost the effects follow-ups added: the Vocoder's 4th-order bands (two biquads each) and unvoiced
// band, mono and stereo, at 48 and 192 kHz, against its old one-biquad bank and a bank with one section above 4 kHz; and Fold
// and Overdrive at Drive 100 with their 2x oversampler, against the same curves at the base rate and the oversampler alone.

#include "Tests/PerfProbe.h"

#include "Audio/AudioFilters.h"
#include "Audio/FX/Algorithms/Adaa1Tanh.h"
#include "Audio/FX/Algorithms/CompressorLimiterInsert.h"
#include "Audio/FX/Algorithms/FoldInsert.h"
#include "Audio/FX/Algorithms/OverdriveInsert.h"
#include "Audio/FX/Algorithms/PhaserCore.h"
#include "Audio/FX/Algorithms/TapeSatInsert.h"
#include "Audio/FX/Algorithms/VocoderInsert.h"
#include "Audio/FX/Engines/SpringReverb.h"
#include "Audio/FX/Engines/TapeSpringEcho.h"
#include "Audio/InsertSlotConfig.h"
#include "Audio/VoiceParams.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace
{
    using namespace mu_test::perf;

    constexpr double kSr = 48000.0;
    constexpr int    kBlock = 64;
    constexpr int    kLen = 48000;       // one second of audio per timed round
    constexpr int    kRounds = 7;
    constexpr int    kWorstInserts = 32; // mu-Tronic: 16 layer inserts plus 16 bus inserts, all on the same algorithm

    // A fixed stereo test signal: a 220 Hz sine plus seeded noise at `level`, so every run sees the same samples.
    juce::AudioBuffer<float> testSignal(float level)
    {
        juce::AudioBuffer<float> b(2, kLen);
        juce::Random rng(1856);
        for (int i = 0; i < kLen; ++i)
        {
            const float s = level * (0.7f * std::sin(2.0f * juce::MathConstants<float>::pi * 220.0f * (float) i / (float) kSr)
                                     + 0.3f * (rng.nextFloat() * 2.0f - 1.0f));
            b.setSample(0, i, s);
            b.setSample(1, i, -s);
        }
        return b;
    }

    // Peak of |a - b| over both channels, in dB under the peak of `a` (more negative is closer).
    double diffDb(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
    {
        float peak = 0.0f, diff = 0.0f;
        // Every sample of both channels: the largest output and the largest difference.
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < a.getNumSamples(); ++i)
            {
                peak = std::max(peak, std::abs(a.getSample(c, i)));
                diff = std::max(diff, std::abs(a.getSample(c, i) - b.getSample(c, i)));
            }
        if (diff == 0.0f) return -999.0;
        return 20.0 * std::log10((double) diff / std::max(1.0e-30, (double) peak));
    }

    // ── 1. Compressor ────────────────────────────────────────────────────────────────────────────────────────────────
    // A copy of CompressorLimiterInsert's compressor path (ratio 4, no limiter stage) with three ways to make the gain:
    //   now      20 log10(env / thr), then decibelsToGain (a pow) on every sample, as shipped;
    //   onePow   gain = (env / thr)^-(1 - 1/ratio) over threshold, 1 under, and the meter's dB from the block's lowest gain;
    //   every16  the one-pow gain worked out every 16 samples and ramped linearly to it (lags the envelope by 16 samples).
    struct CompReplica
    {
        enum class Gain { now, onePow, every16 };
        Gain mode = Gain::now;
        float attC = 0, relC = 0, thrLin = 0, outLin = 1, ratio = 4.0f;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> att, rel, thrS, outS;
        float env[2] = {}, gPrev[2] = { 1.0f, 1.0f }, gStep[2] = {};

        void prepare(float attMs, float relMs, float threshDb, float outDb)
        {
            for (auto* s : { &att, &rel, &thrS, &outS }) { s->reset(kSr, 0.015); s->setCurrentAndTargetValue(1.0f); }
            attC = std::exp(-2.2f / (attMs * 0.001f * (float) kSr));
            relC = std::exp(-2.2f / (relMs * 0.001f * (float) kSr));
            thrLin = juce::Decibels::decibelsToGain(threshDb);
            outLin = juce::Decibels::decibelsToGain(outDb);
        }

        float process(juce::AudioBuffer<float>& buf, int ns)
        {
            att.setTargetValue(attC); rel.setTargetValue(relC); thrS.setTargetValue(thrLin); outS.setTargetValue(outLin);
            const float expo = -(1.0f - 1.0f / ratio);
            float peakGainDb = 0.0f, minGain = 1.0f;
            auto chans = buf.getArrayOfWritePointers();
            // Sample-major, as the shipping loop: the smoothers advance once per sample and both channels use them.
            for (int i = 0; i < ns; ++i)
            {
                const float a = att.getNextValue(), r = rel.getNextValue(), thr = thrS.getNextValue(), og = outS.getNextValue();
                for (int ch = 0; ch < 2; ++ch)
                {
                    float& e = env[ch];
                    const float xin = std::isfinite(chans[ch][i]) ? chans[ch][i] : 0.0f;
                    const float level = std::abs(xin);
                    e = level > e ? a * e + (1.0f - a) * level : r * e + (1.0f - r) * level;
                    float g = 1.0f;
                    if (mode == Gain::now)
                    {
                        float gainDb = 0.0f;
                        if (e > thr && thr > 1e-8f) gainDb = -20.0f * std::log10(e / thr) * (1.0f - 1.0f / ratio);
                        g = juce::Decibels::decibelsToGain(gainDb);
                        if (gainDb < peakGainDb) peakGainDb = gainDb;
                    }
                    else if (mode == Gain::onePow)
                    {
                        if (e > thr && thr > 1e-8f) g = std::pow(e / thr, expo);
                        minGain = std::min(minGain, g);
                    }
                    else
                    {
                        // Every 16th sample: the target gain from the current envelope, reached by a linear ramp over the next 16.
                        if ((i & 15) == 0)
                        {
                            const float target = (e > thr && thr > 1e-8f) ? std::pow(e / thr, expo) : 1.0f;
                            gStep[ch] = (target - gPrev[ch]) * (1.0f / 16.0f);
                        }
                        gPrev[ch] += gStep[ch];
                        g = gPrev[ch];
                        minGain = std::min(minGain, g);
                    }
                    chans[ch][i] = xin * g * og;
                }
            }
            if (mode != Gain::now) peakGainDb = juce::Decibels::gainToDecibels(minGain, -100.0f);   // once per block
            return juce::jlimit(0.0f, 1.0f, -peakGainDb / 24.0f);
        }
    };

    // ── 2. Phaser ────────────────────────────────────────────────────────────────────────────────────────────────────
    // A copy of PhaserCore::tick. `chunk` 0 makes the coefficient per sample, as shipped; 16 makes it at every 16th sample
    // (sin, exp, tan there only) and ramps each channel's coefficient linearly to the value for the end of the chunk.
    struct PhaserReplica
    {
        int chunk = 0;
        double sr = kSr;
        std::array<float, 12> state[2] = {};
        float fbState[2] = {}, phase = 0.0f, offset = 0.0f, a[2] = {}, aStep[2] = {};
        int numStages = 6, n = 0;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> rate, depth, feedback;

        void prepare(const mu_audio::PhaserCore::Params& p)
        {
            for (auto* s : { &rate, &depth, &feedback }) s->reset(sr, 0.015);
            rate.setCurrentAndTargetValue(p.rateHz); depth.setCurrentAndTargetValue(p.depth); feedback.setCurrentAndTargetValue(p.feedback);
            numStages = juce::jlimit(2, 12, 2 * juce::roundToInt((float) p.stages * 0.5f));
            offset = p.stereoOffset;
        }

        float coeff(float ph, float depthNow) const
        {
            static constexpr float fMin = 200.0f, logRange = 2.9957323f;
            const float lfo = std::sin(juce::MathConstants<float>::twoPi * ph);
            const float hz = std::clamp(fMin * std::exp((0.5f + 0.5f * lfo * depthNow) * logRange), 20.0f, 0.45f * (float) sr);
            const float t = std::tan(juce::MathConstants<float>::pi * hz / (float) sr);
            return (t - 1.0f) / (t + 1.0f);
        }

        void tick(float inL, float inR, float& wetL, float& wetR)
        {
            const float rateNow = rate.getNextValue(), depthNow = depth.getNextValue();
            const float fb = feedback.getNextValue() * 0.99f;
            if (chunk > 0 && n == 0)
            {
                // Chunk start: each channel ramps from its current coefficient to the one at the chunk's end phase.
                const float endPhase = phase + rateNow * (float) chunk / (float) sr;
                for (int c = 0; c < 2; ++c)
                {
                    if (! started) a[c] = coeff(phase + (c == 0 ? 0.0f : offset), depthNow);
                    aStep[c] = (coeff(endPhase + (c == 0 ? 0.0f : offset), depthNow) - a[c]) / (float) chunk;
                }
                started = true;
            }
            if (chunk > 0 && ++n >= chunk) n = 0;
            const float in[2] = { inL, inR };
            float out[2];
            // Each channel: its coefficient, the soft-limited feedback, then the all-pass chain.
            for (int c = 0; c < 2; ++c)
            {
                float ac;
                if (chunk == 0) ac = coeff(phase + (c == 0 ? 0.0f : offset), depthNow);
                else { a[c] += aStep[c]; ac = a[c]; }
                float x = in[c] + std::tanh(fbState[c] * fb);
                for (int s = 0; s < numStages; ++s)
                {
                    const float y = ac * x + state[c][(size_t) s];
                    state[c][(size_t) s] = x - ac * y;
                    x = y;
                }
                fbState[c] = x;
                out[c] = x;
            }
            phase += rateNow / (float) sr;
            if (phase >= 1.0f) phase -= 1.0f;
            wetL = out[0];
            wetR = out[1];
        }
        bool started = false;
    };

    // ── 3. Vocoder band bank ─────────────────────────────────────────────────────────────────────────────────────────
    // A copy of VocoderInsert's stereo band loop (analysis per channel, envelope followers, one shared synthesis bank) fed a
    // ready-made carrier, so the bank's cost is seen without the oscillators. Each band has `sections` biquads in series:
    //   old     1 section per band (Q 5), no unvoiced band, as before the effects follow-ups;
    //   now     2 sections per band (Q 2.6) and the unvoiced band (three 4th-order high-passes), as shipped;
    //   hybrid  as now, but 1 section (Q 4.06, the same -3 dB width) for the bands above 4 kHz.
    struct VocoderBankReplica
    {
        static constexpr int kBands = 20;
        int   sections[kBands] = {};
        bool  unvoiced = true;
        BiquadFilter ana[2][kBands][2], syn[kBands][2], hfAna[2][2], hfNoise[2];
        float env[2][kBands] = {}, atk[kBands] = {}, rel[kBands] = {}, hfEnv[2] = {}, hfAtk = 1, hfRel = 1;
        juce::uint32 rng = 1859;

        void prepare(double sampleRate, int sectionsLow, int sectionsHigh, float splitHz, bool withUnvoiced)
        {
            const float sr = (float) sampleRate;
            unvoiced = withUnvoiced;
            // The shipped band layout: log-spaced 80 Hz .. 10 kHz, envelope times from 8 / 60 ms (lows) to 2 / 15 ms (highs).
            for (int b = 0; b < kBands; ++b)
            {
                const float t = (float) b / (float) (kBands - 1);
                const float fc = juce::jmin(80.0f * std::pow(125.0f, t), 0.45f * sr);
                sections[b] = fc >= splitHz ? sectionsHigh : sectionsLow;
                const float q = sections[b] == 2 ? 2.6f : (sectionsLow == 1 && sectionsHigh == 1 ? 5.0f : 4.06f);
                for (int s = 0; s < 2; ++s)
                {
                    ana[0][b][s].setBandPass(fc, q, sr); ana[1][b][s].setBandPass(fc, q, sr); syn[b][s].setBandPass(fc, q, sr);
                }
                atk[b] = 1.0f - std::exp(-1.0f / (8.0f  * std::pow(0.25f, t) * 0.001f * sr));
                rel[b] = 1.0f - std::exp(-1.0f / (60.0f * std::pow(0.25f, t) * 0.001f * sr));
            }
            // The unvoiced band's 4th-order Butterworth high-passes at 8 kHz, as in VocoderInsert::Hp4.
            for (auto* f : { hfAna[0], hfAna[1], hfNoise })
            {
                f[0].setHighPass(juce::jmin(8000.0f, 0.4f * sr), 0.5412f, sr);
                f[1].setHighPass(juce::jmin(8000.0f, 0.4f * sr), 1.3066f, sr);
            }
            hfAtk = 1.0f - std::exp(-1.0f / (2.0f  * 0.001f * sr));
            hfRel = 1.0f - std::exp(-1.0f / (15.0f * 0.001f * sr));
        }

        float band(BiquadFilter* f, int b, float x) noexcept
        {
            x = f[0].process(x);
            return sections[b] == 2 ? f[1].process(x) : x;
        }

        void process(const float* inL, const float* inR, const float* carrier, float* outL, float* outR, int n)
        {
            // Every sample: the unvoiced band, then each band's two analyses and envelopes and its one shared synthesis.
            for (int i = 0; i < n; ++i)
            {
                const float in[2] = { inL[i], inR[i] };
                float out[2] = {};
                if (unvoiced)
                {
                    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
                    const float noise = hfNoise[1].process(hfNoise[0].process((float) (juce::int32) rng * 4.656613e-10f));
                    for (int c = 0; c < 2; ++c)
                    {
                        const float lvl = std::abs(hfAna[c][1].process(hfAna[c][0].process(in[c])));
                        hfEnv[c] += (lvl > hfEnv[c] ? hfAtk : hfRel) * (lvl - hfEnv[c]);
                        out[c] = noise * hfEnv[c] * 0.25f;
                    }
                }
                for (int b = 0; b < kBands; ++b)
                {
                    const float s = band(syn[b], b, carrier[i]);
                    for (int c = 0; c < 2; ++c)
                    {
                        const float lvl = std::abs(band(ana[c][b], b, in[c]));
                        env[c][b] += (lvl > env[c][b] ? atk[b] : rel[b]) * (lvl - env[c][b]);
                        out[c] += s * env[c][b];
                    }
                }
                outL[i] = mu_dsp::softLimit(out[0] * 5.0f, 0.8f);
                outR[i] = mu_dsp::softLimit(out[1] * 5.0f, 0.8f);
            }
        }
    };

    // One log line at any sample rate: the cost per sample and the share of a core for one instance and for `instances`.
    juce::String costLineAt(const juce::String& label, double nsPerSample, double sampleRate, int instances)
    {
        const double pct = nsPerSample * sampleRate / 1.0e9 * 100.0;
        return label + juce::String::formatted(": %.2f ns/sample, %.3f %% of a core per instance at %.0f kHz, %.2f %% for %d",
                                               nsPerSample, pct, sampleRate / 1000.0, pct * (double) instances, instances);
    }
}

struct PerSampleCostProbe : public juce::UnitTest
{
    PerSampleCostProbe() : juce::UnitTest("Per-sample cost of the compressor, phaser, tape spring, vocoder and drives (perf probe)", "mu-core-perf") {}

    void runTest() override
    {
        beginTest(juce::String("perf probe: per-sample costs against cheaper forms, ") + config() + " (logs only)");
        juce::ScopedNoDenormals noDenormals;   // as on the audio thread (LayerBlock)
        compressor();
        phaser();
        tapeSpring();
        vocoder();
        drives();
        expect(true);   // a probe: it records numbers and never fails on load
    }

    void compressor()
    {
        // Threshold knob 60 = -24 dB, output 0 dB, attack 5 ms, release 100 ms. Loud input is over threshold throughout; quiet is
        // under it throughout (where the shipped loop still runs decibelsToGain(0), a pow).
        for (bool loud : { true, false })
        {
            const auto src = testSignal(loud ? 0.5f : 0.01f);
            juce::AudioBuffer<float> work(2, kBlock), out(2, kLen);

            // Runs `proc` over the whole signal in 64-sample blocks, the result left in `out`.
            auto renderAll = [&](auto&& proc)
            {
                for (int s = 0; s < kLen; s += kBlock)
                {
                    for (int c = 0; c < 2; ++c) work.copyFrom(c, 0, src, c, s, kBlock);
                    proc(work);
                    for (int c = 0; c < 2; ++c) out.copyFrom(c, s, work, c, 0, kBlock);
                }
            };

            VoiceParams p;
            p.insertAlgo = 7;
            const float actual[4] = { 60.0f, 0.0f, 5.0f, 100.0f };
            for (int s = 0; s < 4; ++s) p.insertParam[s] = mu_ui::actualToNorm(actual[s], 7, s);

            CompressorLimiterInsert real;
            float gr = 0.0f;
            const double nsReal = bestNsPerSample(kLen, kRounds, [&] { real.prepare(kSr, kBlock); renderAll([&](auto& b) { real.process(b, kBlock, 2, p, gr); }); });
            const auto realOut = out;

            // The replica gets the values the real insert derives from the same knobs.
            const float thrDb = -(insertSlot(p, 0) / 100.0f) * 40.0f;
            double ns[3];
            juce::AudioBuffer<float> outs[3];
            const char* names[3] = { "now (log10 + pow)", "one pow over threshold", "one pow every 16 samples" };
            for (int m = 0; m < 3; ++m)
            {
                CompReplica rep;
                rep.mode = (CompReplica::Gain) m;
                ns[m] = bestNsPerSample(kLen, kRounds, [&]
                {
                    rep = CompReplica(); rep.mode = (CompReplica::Gain) m;
                    rep.prepare(juce::jmax(0.1f, insertSlot(p, 2)), juce::jmax(1.0f, insertSlot(p, 3)), thrDb, insertSlot(p, 1));
                    renderAll([&](auto& b) { rep.process(b, kBlock); });
                });
                outs[m] = out;
            }
            const juce::String tag = juce::String("PERF1856 compressor ") + (loud ? "over threshold" : "under threshold") + " (stereo)";
            logMessage(costLine(tag + " real CompressorLimiterInsert", nsReal, kWorstInserts));
            for (int m = 0; m < 3; ++m)
                logMessage(costLine(tag + " replica " + names[m], ns[m], kWorstInserts)
                           + juce::String::formatted(" | output vs real %.1f dB", diffDb(realOut, outs[m])));
        }

        // The limiter for reference: its brick-wall stage adds another log10 per sample per channel while it is holding the peak.
        {
            const auto src = testSignal(0.5f);
            juce::AudioBuffer<float> work(2, kBlock);
            VoiceParams p;
            p.insertAlgo = 8;
            const float actual[4] = { 60.0f, 0.0f, 1.0f, 50.0f };
            for (int s = 0; s < 4; ++s) p.insertParam[s] = mu_ui::actualToNorm(actual[s], 8, s);
            CompressorLimiterInsert real;
            float gr = 0.0f;
            const double ns = bestNsPerSample(kLen, kRounds, [&]
            {
                real.prepare(kSr, kBlock);
                for (int s = 0; s < kLen; s += kBlock)
                {
                    for (int c = 0; c < 2; ++c) work.copyFrom(c, 0, src, c, s, kBlock);
                    real.process(work, kBlock, 2, p, gr);
                }
            });
            logMessage(costLine("PERF1856 limiter over threshold (stereo) real CompressorLimiterInsert", ns, kWorstInserts));
        }
    }

    void phaser()
    {
        const auto src = testSignal(0.3f);
        for (int stages : { 6, 12 })
        {
            mu_audio::PhaserCore::Params prm;
            prm.rateHz = 0.5f; prm.depth = 1.0f; prm.stages = stages; prm.feedback = 0.5f; prm.stereoOffset = 0.25f;
            juce::AudioBuffer<float> realOut(2, kLen), repOut(2, kLen);

            // Runs `core` (the real one or a replica) over the signal, one stereo frame at a time, into `dst`.
            auto renderAll = [&](auto& core, juce::AudioBuffer<float>& dst)
            {
                const float* l = src.getReadPointer(0); const float* r = src.getReadPointer(1);
                float* ol = dst.getWritePointer(0); float* orr = dst.getWritePointer(1);
                for (int i = 0; i < kLen; ++i) core.tick(l[i], r[i], ol[i], orr[i]);
            };

            mu_audio::PhaserCore real;
            const double nsReal = bestNsPerSample(kLen, kRounds, [&] { real.prepare(kSr); real.setParams(prm); renderAll(real, realOut); });
            const juce::String tag = juce::String::formatted("PERF1856 phaser %d stages (stereo frame)", stages);
            logMessage(costLine(tag + " real PhaserCore", nsReal, kWorstInserts));
            for (int chunk : { 0, 8, 16 })
            {
                PhaserReplica rep;
                const double ns = bestNsPerSample(kLen, kRounds, [&] { rep = PhaserReplica(); rep.chunk = chunk; rep.prepare(prm); renderAll(rep, repOut); });
                const juce::String label = chunk == 0 ? juce::String("now (sin + exp + tan per sample)")
                                                     : juce::String::formatted("coefficient every %d samples, ramped", chunk);
                logMessage(costLine(tag + " replica " + label, ns, kWorstInserts)
                           + juce::String::formatted(" | output vs real %.1f dB", diffDb(realOut, repOut)));
            }
        }
    }

    void tapeSpring()
    {
        const auto src = testSignal(0.3f);
        const float* in = src.getReadPointer(0);
        float sinkL = 0.0f, sinkR = 0.0f;

        // The whole echo in mode 1 (one head, no spring), mode 4 (two heads, no spring) and mode 5 (one head with the spring).
        for (int mode : { 1, 4, 5 })
        {
            mu_core::TapeSpringEcho e;
            mu_core::TapeSpringEcho::Params p;
            p.mode = mode;
            e.setParameters(p);
            e.prepare(kSr);   // once, outside the timing: it allocates and clears six seconds of tape
            const double ns = bestNsPerSample(kLen, kRounds, [&]
            {
                // One sample at a time, as TapeSpringInsert drives it.
                for (int i = 0; i < kLen; ++i) { float l, r; e.process(in[i], l, r); sinkL += l; sinkR += r; }
            });
            // Joined, not formatted: juce::String::formatted takes wide %s arguments on Windows.
            logMessage(costLine("PERF1856 tape echo mode " + juce::String(mode)
                                + (mu_core::TapeSpringEcho::modeReverb(mode) ? " (spring)" : " (no spring)") + ", whole process()", ns, kWorstInserts));
        }

        // The spring alone, fed silence, as it runs in a mode without one: the saving if it were skipped there.
        mu_core::SpringReverb spring;
        spring.prepare(kSr);
        spring.setParameters(2.2f, 0.55f, 0.6f, 0.5f);
        const double nsSpring = bestNsPerSample(kLen, kRounds, [&]
        {
            for (int i = 0; i < kLen; ++i) { float l, r; spring.process(0.0f, l, r); sinkL += l; sinkR += r; }
        });
        logMessage(costLine("PERF1856 tape echo: SpringReverb::process(0) alone (the cost a no-spring mode could skip)", nsSpring, kWorstInserts));
        logMessage(juce::String::formatted("PERF1856 (sink %g)", (double) (sinkL + sinkR)));   // keeps the timed loops from being optimised away
    }

    // Runs a real insert over `src` in 64-sample blocks at `sr` and returns its best ns per sample. Prepared once outside the
    // timing (the oversamplers allocate there), reset before each round so every round starts from the same state.
    template <typename Insert>
    double timeInsert(Insert& ins, const VoiceParams& p, const juce::AudioBuffer<float>& src, double sr)
    {
        juce::AudioBuffer<float> work(2, kBlock);
        float gr = 0.0f;
        ins.prepare(sr, kBlock);
        return bestNsPerSample(kLen, kRounds, [&]
        {
            ins.reset();
            for (int s = 0; s < kLen; s += kBlock)
            {
                for (int c = 0; c < 2; ++c) work.copyFrom(c, 0, src, c, s, kBlock);
                ins.process(work, kBlock, 2, p, gr);
            }
        });
    }

    static VoiceParams insertParams(int algo, std::array<float, 4> actual)
    {
        VoiceParams p;
        p.insertAlgo = algo;
        for (int s = 0; s < 4; ++s) p.insertParam[s] = mu_ui::actualToNorm(actual[(size_t) s], algo, s);
        return p;
    }

    void vocoder()
    {
        constexpr int kLayers = 16;   // worst realistic case: every mu-Tronic layer on a Vocoder insert
        const auto src = testSignal(0.3f);

        // The real insert, mono (12) and stereo (13), Saw carrier at one and at 13 unison voices, at 48 and 192 kHz.
        for (double sr : { kSr, 4.0 * kSr })
            for (bool stereo : { false, true })
                for (int unison : { 0, 6 })
                {
                    VocoderInsert voc(stereo);
                    const auto p = insertParams(stereo ? 13 : 12, { 0.0f, (float) unison, 3.0f, 1.0f });
                    const double ns = timeInsert(voc, p, src, sr);
                    logMessage(costLineAt(juce::String("PERF1859 vocoder real VocoderInsert(") + (stereo ? "true" : "false") + "), Saw, "
                                          + (unison == 0 ? "1 voice" : "13 voices"), ns, sr, kLayers));
                }

        // The band bank alone (stereo layout), old / now / hybrid, at 48 kHz, on a fixed saw carrier.
        juce::AudioBuffer<float> carrier(1, kLen), outs[3];
        for (auto& o : outs) o.setSize(2, kLen);
        for (int i = 0; i < kLen; ++i) carrier.setSample(0, i, 2.0f * std::fmod((float) i * 130.8f / (float) kSr, 1.0f) - 1.0f);
        const char* names[3] = { "old: 1 biquad per band, no unvoiced band", "now: 2 biquads per band + unvoiced band",
                                 "hybrid: 1 biquad per band above 4 kHz + unvoiced band" };
        double ns[3];
        for (int m = 0; m < 3; ++m)
        {
            VocoderBankReplica bank;
            ns[m] = bestNsPerSample(kLen, kRounds, [&]
            {
                bank = VocoderBankReplica();
                if (m == 0) bank.prepare(kSr, 1, 1, 1.0e9f, false);
                else        bank.prepare(kSr, 2, m == 1 ? 2 : 1, 4000.0f, true);
                bank.process(src.getReadPointer(0), src.getReadPointer(1), carrier.getReadPointer(0),
                             outs[m].getWritePointer(0), outs[m].getWritePointer(1), kLen);
            });
        }
        for (int m = 0; m < 3; ++m)
            logMessage(costLineAt(juce::String("PERF1859 vocoder stereo band bank replica ") + names[m], ns[m], kSr, kLayers)
                       + (m == 2 ? juce::String::formatted(" | output vs now %.1f dB", diffDb(outs[1], outs[2])) : juce::String()));
    }

    void drives()
    {
        const auto src = testSignal(0.5f);
        juce::AudioBuffer<float> work(2, kBlock);

        // The real inserts at Drive 100, Output 0 (Overdrive Bias 50 %, Tone open; Tape Sat Head Bump 30 %, Tone open).
        {
            FoldInsert fold;
            OverdriveInsert od;
            TapeSatInsert tape;
            logMessage(costLine("PERF1858 Fold Drive 100 (stereo) real FoldInsert, 2x oversampled",
                                timeInsert(fold, insertParams(3, { 100.0f, 0.0f, 0.0f, 20000.0f }), src, kSr), kWorstInserts));
            logMessage(costLine("PERF1858 Overdrive Drive 100 (stereo) real OverdriveInsert, 2x oversampled",
                                timeInsert(od, insertParams(14, { 100.0f, 0.0f, 50.0f, 20000.0f }), src, kSr), kWorstInserts));
            logMessage(costLine("PERF1858 Tape Sat Drive 100 (stereo) real TapeSatInsert, 2x oversampled (reference)",
                                timeInsert(tape, insertParams(10, { 100.0f, 0.0f, 30.0f, 20000.0f }), src, kSr), kWorstInserts));
        }

        // The 2x half-band oversampler alone, up and down with nothing between: the fixed cost the follow-ups added to each.
        {
            juce::dsp::Oversampling<float> os(2, 1, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true, false);
            os.initProcessing((size_t) kBlock);
            const double ns = bestNsPerSample(kLen, kRounds, [&]
            {
                os.reset();
                for (int s = 0; s < kLen; s += kBlock)
                {
                    for (int c = 0; c < 2; ++c) work.copyFrom(c, 0, src, c, s, kBlock);
                    juce::dsp::AudioBlock<float> io(work);
                    os.processSamplesUp(io);
                    os.processSamplesDown(io);
                }
            });
            logMessage(costLine("PERF1858 2x half-band IIR oversampler alone, up + down (stereo)", ns, kWorstInserts));
        }

        // The old base-rate forms: the same ADAA fold and ADAA tanh (with DC block and output) at the sample rate, Drive 100.
        {
            constexpr float pg = 100.0f, bias = 0.3f;
            const float restOffset = std::tanh(bias), dcCoeff = 1.0f - juce::MathConstants<float>::twoPi * 20.0f / (float) kSr;
            float sink = 0.0f;
            const double nsFold = bestNsPerSample(kLen, kRounds, [&]
            {
                float xPrev[2] = {};
                // Every sample of both channels: the fold averaged over the step from the previous input.
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < kLen; ++i)
                    {
                        const float x = src.getSample(c, i) * pg;
                        const double dx = (double) x - (double) xPrev[c];
                        sink += (float) (std::abs(dx) < 1.0e-5 ? FoldInsert::fold(0.5 * ((double) x + xPrev[c]))
                                                               : (FoldInsert::foldIntegral(x) - FoldInsert::foldIntegral(xPrev[c])) / dx);
                        xPrev[c] = x;
                    }
            });
            const double nsOd = bestNsPerSample(kLen, kRounds, [&]
            {
                mu_audio::Adaa1Tanh adaa[2];
                float dcIn[2] = {}, dcOut[2] = {};
                // Every sample of both channels: biased ADAA tanh, the resting offset off, then the DC block.
                for (int c = 0; c < 2; ++c)
                {
                    adaa[c].reset(bias);
                    for (int i = 0; i < kLen; ++i)
                    {
                        const float y = adaa[c].process(src.getSample(c, i) * pg + bias) - restOffset;
                        const float dc = y - dcIn[c] + dcCoeff * dcOut[c];
                        dcIn[c] = y; dcOut[c] = dc;
                        sink += dc;
                    }
                }
            });
            logMessage(costLine("PERF1858 Fold Drive 100 (stereo) replica old: ADAA fold at the base rate", nsFold, kWorstInserts));
            logMessage(costLine("PERF1858 Overdrive Drive 100 (stereo) replica old: ADAA tanh + DC block at the base rate", nsOd, kWorstInserts));
            logMessage(juce::String::formatted("PERF1858 (sink %g)", (double) sink));
        }
    }
};

static PerSampleCostProbe perSampleCostProbe;
