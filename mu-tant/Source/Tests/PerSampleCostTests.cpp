// Perf probe, not a check (category mu-tant-perf, run only by name: mu-tant-tests mu-tant-perf). Measures two per-sample costs
// in a mu-Tant layer flagged by the DSP audit, each against a cheaper form written here in the test:
//   1. The amplitude gate: GatePattern::gateAt runs fmod plus, on a bent envelope, two pow per sample (one gate per layer).
//   2. The voice's noise generator runs every sample even when the noise level is off (skipping it would shift the seeded
//      noise stream, so the mu-Tant hash pins would need a re-pin).
// The gate replica is a copy of gateAt's arithmetic with the beat wrap done by compare, the envelope's exponent worked out
// once per envelope, and optionally the target worked out every 16 samples and ramped. Each line logs how far the cheaper
// gate is from the real one. Nothing here can fail.

#include "Tests/PerfProbe.h"

#include "Audio/SynthVoice.h"
#include "Audio/Wavetable/WavetableBank.h"
#include "Sequencer/GatePattern.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
    using namespace mu_test::perf;

    constexpr double kSr = 48000.0;
    constexpr int    kBlock = 64;
    constexpr int    kLen = 48000;     // one second per timed round
    constexpr int    kRounds = 7;
    constexpr int    kWorstLayers = 16;   // mu-Tronic holding 16 mu-Tant layers: one gate and one voice engine each

    // The gate arithmetic of GatePattern::gateAt and GateEnvelope::value, with the exponent of each bend computed once.
    struct GateReplica
    {
        struct Env { int start = 0, len = 1; float split = 0, atkExp = 1, decExp = 1; bool atkBent = false, decBent = false, reverse = false; };
        std::vector<Env> envs;
        int cells = 32;
        double patBeats = 8.0, cellLen = 0.25;
        float level = 0.0f;
        int chunk = 0;   // 0: target per sample; N: target every N samples, ramped

        void build(const mu_tant::GatePattern& p)
        {
            cells = p.totalCells();
            patBeats = (double) p.patternLengthBars.load() * 4.0;
            cellLen = patBeats / (double) cells;
            envs.clear();
            // Every drawn envelope, with its bend exponents 2^(-2 bend) computed here instead of per sample.
            for (const auto& e : p.envelopes)
            {
                Env r;
                r.start = e.startCell; r.len = e.lengthCells; r.split = e.split; r.reverse = e.reverse;
                r.atkBent = e.attackBend != 0.0f; r.atkExp = std::exp2(-e.attackBend * 2.0f);
                r.decBent = e.decayBend != 0.0f;  r.decExp = std::exp2(-e.decayBend * 2.0f);
                envs.push_back(r);
            }
        }

        static float clamp01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }

        // The gate target at a wrapped position `pos` (0 <= pos < patBeats), as GateEnvelope::value with no gap.
        float target(double pos, int& cachedCell, const Env*& cachedEnv) const
        {
            int cell = (int) (pos / cellLen);
            cell = std::clamp(cell, 0, cells - 1);
            if (cell != cachedCell)
            {
                cachedCell = cell;
                cachedEnv = nullptr;
                for (const auto& e : envs) if (cell >= e.start && cell < e.start + e.len) { cachedEnv = &e; break; }
            }
            if (cachedEnv == nullptr) return 0.0f;
            const Env& e = *cachedEnv;
            float p = clamp01((float) ((pos - (double) e.start * cellLen) / ((double) e.len * cellLen)));
            if (e.reverse) p = 1.0f - p;
            const float s = clamp01(e.split);
            if (p <= s)
            {
                if (s <= 0.0f) return 1.0f;
                const float x = p / s;
                return e.atkBent ? std::pow(clamp01(x), e.atkExp) : x;
            }
            if (s >= 1.0f) return 1.0f;
            const float x = 1.0f - (p - s) / (1.0f - s);
            return e.decBent ? std::pow(clamp01(x), e.decExp) : x;
        }

        // One block of the Envelope-mode gater (applyGateBlock), slew limits included, applied to `buf`.
        void block(float* l, float* r, int n, double beatStart, double bps, float maxRise, float maxFall)
        {
            double pos = std::fmod(beatStart, patBeats);   // once per block; then advanced and wrapped by compare
            if (pos < 0.0) pos += patBeats;
            int cachedCell = -1;
            const Env* cachedEnv = nullptr;
            float t = 0.0f, tStep = 0.0f;
            // Each sample: the target (or its ramp), the slew limits, the gain.
            for (int i = 0; i < n; ++i)
            {
                if (chunk == 0) t = target(pos, cachedCell, cachedEnv);
                else if (i % chunk == 0)
                {
                    // Chunk start: ramp from the target here to the one at the chunk's end.
                    double endPos = pos + bps * (double) chunk;
                    if (endPos >= patBeats) endPos -= patBeats;
                    t = target(pos, cachedCell, cachedEnv);
                    int endCell = -1; const Env* endEnv = nullptr;
                    tStep = (target(endPos, endCell, endEnv) - t) / (float) chunk;
                }
                else t += tStep;
                level = t > level ? std::min(t, level + maxRise) : std::max(t, level - maxFall);
                l[i] *= level; r[i] *= level;
                pos += bps;
                if (pos >= patBeats) pos -= patBeats;
            }
        }
    };
}

struct MuTantPerSampleCostProbe : public juce::UnitTest
{
    MuTantPerSampleCostProbe() : juce::UnitTest("Per-sample cost of the gate and the idle noise (perf probe)", "mu-tant-perf") {}

    void runTest() override
    {
        beginTest(juce::String("perf probe: gate and noise per-sample costs, ") + config() + " (logs only)");
        juce::ScopedNoDenormals noDenormals;   // as on the audio thread
        gate();
        noise();
        expect(true);   // a probe: it records numbers and never fails on load
    }

    void gate()
    {
        using mu_tant::GatePattern;
        const double bps = 120.0 / 60.0 / kSr;   // 120 BPM
        const float maxRise = (float) (1.0 / ((double) GatePattern::kMinAttackMs * 0.001 * kSr));
        const float maxFall = (float) (1.0 / ((double) GatePattern::kMinReleaseMs * 0.001 * kSr));
        juce::AudioBuffer<float> work(2, kBlock), realLevel(1, kLen), repLevel(1, kLen);

        // Bent: eight one-beat envelopes over two bars of sixteenths, each with an attack and a decay bend (the pow path).
        // Straight: the same with no bends (the default gate), where gateAt does no pow.
        for (bool bent : { true, false })
        {
            GatePattern pat;
            pat.patternLengthBars.store(2);
            pat.subdivision = GatePattern::Subdivision::Sixteenth;
            // Eight envelopes of four cells each, filling the pattern.
            for (int k = 0; k < 8; ++k)
            {
                mu_tant::GateEnvelope e;
                e.startCell = k * 4; e.lengthCells = 4; e.split = 0.3f;
                e.attackBend = bent ? 0.6f : 0.0f; e.decayBend = bent ? -0.4f : 0.0f;
                pat.addEnvelope(e);
            }

            // Runs the real gater over one second, the per-sample gate level (a gate on a buffer of ones) left in `realLevel`.
            const double nsReal = bestNsPerSample(kLen, kRounds, [&]
            {
                pat.gateLevel = 0.0f;
                for (int s = 0; s < kLen; s += kBlock)
                {
                    std::fill(work.getWritePointer(0), work.getWritePointer(0) + kBlock, 1.0f);
                    std::fill(work.getWritePointer(1), work.getWritePointer(1) + kBlock, 1.0f);
                    mu_tant::applyGateBlock(pat, work.getWritePointer(0), work.getWritePointer(1), kBlock, 0.0f, false, true,
                                            bps * (double) s, bps, kSr);
                    realLevel.copyFrom(0, s, work, 0, 0, kBlock);
                }
            });
            const juce::String tag = juce::String("PERF1856 mu-Tant gate, ") + (bent ? "bent envelopes" : "straight envelopes");
            logMessage(costLine(tag + " real applyGateBlock (fmod" + (bent ? " + 2 pow" : "") + " per sample)", nsReal, kWorstLayers));

            for (int chunk : { 0, 16 })
            {
                GateReplica rep;
                rep.build(pat);
                rep.chunk = chunk;
                const double ns = bestNsPerSample(kLen, kRounds, [&]
                {
                    rep.level = 0.0f;
                    for (int s = 0; s < kLen; s += kBlock)
                    {
                        std::fill(work.getWritePointer(0), work.getWritePointer(0) + kBlock, 1.0f);
                        std::fill(work.getWritePointer(1), work.getWritePointer(1) + kBlock, 1.0f);
                        rep.block(work.getWritePointer(0), work.getWritePointer(1), kBlock, bps * (double) s, bps, maxRise, maxFall);
                        repLevel.copyFrom(0, s, work, 0, 0, kBlock);
                    }
                });
                // The largest gate-level difference from the real gater over the second.
                float diff = 0.0f;
                for (int i = 0; i < kLen; ++i) diff = std::max(diff, std::abs(realLevel.getSample(0, i) - repLevel.getSample(0, i)));
                const juce::String label = chunk == 0 ? juce::String("wrap by compare, exponent per envelope, one pow")
                                                     : juce::String("as before, target every 16 samples, ramped");
                logMessage(costLine(tag + " replica " + label, ns, kWorstLayers)
                           + juce::String::formatted(" | largest gate-level difference from real %.2e", (double) diff));
            }
        }
    }

    void noise()
    {
        // The whole voice with the noise off (-60 dB is gain 0): the context for the noise generator's share.
        mu_wavetable::WavetableBank bank;
        bank.loadFactoryBank();
        mu_tant::VoiceEngine v;
        v.setBank(&bank);
        v.prepare(kSr, kBlock);
        mu_tant::VoiceConfig c;
        c.noiseLevelDb = -60.0f;
        v.setConfig(c);
        juce::AudioBuffer<float> out(2, kBlock);
        const double nsVoice = bestNsPerSample(kLen, kRounds, [&]
        {
            for (int s = 0; s < kLen; s += kBlock) { out.clear(); v.process(out, kBlock); }
        });
        logMessage(costLine("PERF1856 mu-Tant VoiceEngine::process, noise off (whole voice, for context)", nsVoice, kWorstLayers));

        // The noise generator alone: what skipping it at noise gain 0 would save per voice.
        float sink = 0.0f;
        for (auto type : { mu_tant::NoiseGen::White, mu_tant::NoiseGen::Pink })
        {
            mu_tant::NoiseGen ng(7);
            const double ns = bestNsPerSample(kLen, kRounds, [&]
            {
                for (int i = 0; i < kLen; ++i) sink += ng.render(type) * 0.0f + 1.0e-30f;   // the voice multiplies it by gain 0
            });
            logMessage(costLine(juce::String("PERF1856 mu-Tant NoiseGen::render ") + (type == mu_tant::NoiseGen::White ? "White" : "Pink")
                                + " alone (the saving if skipped at gain 0)", ns, kWorstLayers));
        }
        logMessage(juce::String::formatted("PERF1856 (sink %g)", (double) sink));   // keeps the timed loop from being optimised away
    }
};

static MuTantPerSampleCostProbe muTantPerSampleCostProbe;
