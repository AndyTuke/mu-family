#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include "Audio/AudioFilters.h"
#include <cmath>

// insertAlgo = 4. Bitcrusher — bit-depth quantisation + sample-rate
// reduction + TPDF dither. A one-pole low-pass before the hold softens the top end; it does not stop the
// sample-and-hold's fold-back (the aliasing is part of the sound). Per-channel counters track the position within each
// hold cell.
class BitcrusherInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int) override
    {
        currentSampleRate = sampleRate;
        reset();
    }
    void reset() override
    {
        bitAaFilter[0].reset();
        bitAaFilter[1].reset();
        cnt [0] = cnt [1] = 0.0f;
        held[0] = held[1] = 0.0f;
        seedRngs();   // a per-slot fixed seed keeps the dither repeatable, so a reset slot equals a fresh one of the same index
    }
    void setSlotIndex(int slotIndex) override
    {
        slotIndexSeed = slotIndex;
        seedRngs();
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& /*grOut*/) override
    {
        // Slot 0 = Bits 1..16 (int step), Slot 1 = Rate 100..48000 Hz (log),
        // Slot 2 = Dither 0..100 %, Slot 3 (LPF) is applied downstream.
        const float bits    = juce::jlimit(1.0f, 16.0f, insertSlot(p, 0));
        const float rateHz  = juce::jmax(100.0f, insertSlot(p, 1));
        const float ditherP = insertSlot(p, 2);
        const float q       = std::pow(2.0f, bits - 1.0f);
        const float ratioF  = juce::jmax(1.0f,
            (float)(currentSampleRate / (double) rateHz));
        const float dither  = ditherP / 100.0f * (1.0f / q);   // TPDF over +-1 LSB (one step is 1/q) at 100 %
        const float aaCut   = juce::jmin(rateHz * 0.45f,
                                         (float)currentSampleRate * 0.49f);

        // State is kept for two channels; extra channels pass through.
        const int nChState = juce::jmin(nCh, 2);
        for (int ch = 0; ch < nChState; ++ch)
            bitAaFilter[ch].prepare(aaCut, (float)currentSampleRate);

        // Each channel has its own dither sequence, so how many values one channel draws never moves the other's (block-size independent).
        for (int ch = 0; ch < nChState; ++ch)
        {
            auto*  data = buf.getWritePointer(ch);
            float& c    = cnt [ch];
            float& h    = held[ch];
            auto&  rng  = rngs[ch];

            for (int i = 0; i < ns; ++i)
            {
                // At full rate the filter is skipped but follows the signal, so lowering Rate later starts it warm (no step).
                float filtered = data[i];
                if (ratioF > 1.0f) filtered = bitAaFilter[ch].process(data[i]);
                else               bitAaFilter[ch].setState(data[i]);
                c += 1.0f;
                if (c >= ratioF)
                {
                    const float r1 = rng.nextFloat();
                    const float r2 = rng.nextFloat();
                    h = std::round((filtered + (r1 - r2) * dither) * q) / q;
                    c -= ratioF;
                }
                data[i] = h;
            }
        }
    }

private:
    double       currentSampleRate = 44100.0;
    OnePoleLP    bitAaFilter[2];
    float        cnt [2] = {};
    float        held[2] = {};
    static constexpr juce::int64 kDitherSeed = 0x6D75426974;
    static juce::int64 seedFor(int slot) noexcept { return kDitherSeed ^ (juce::int64) slot; }
    int slotIndexSeed = 0;
    juce::Random rngs[2] { juce::Random { kDitherSeed }, juce::Random { kDitherSeed } };
    void seedRngs() noexcept { for (int ch = 0; ch < 2; ++ch) rngs[ch].setSeed(seedFor(slotIndexSeed) ^ ((juce::int64) ch << 32)); }
};
