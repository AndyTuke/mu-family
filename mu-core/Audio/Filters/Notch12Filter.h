#pragma once

#include "FilterAlgorithmBase.h"
#include <juce_dsp/juce_dsp.h>

// type 3 — 12 dB/oct notch synthesised as dry minus bandpass via the
// JUCE StateVariableTPTFilter. The dry signal is staged in a scratch buffer
// before the SVF mutates it in place, then subtracted on the way out.
class Notch12Filter : public FilterAlgorithmBase
{
public:
    void prepare(double sampleRate, int blockSize, int numChannels) override
    {
        const auto chans = static_cast<juce::uint32>(juce::jlimit(1, 2, numChannels));
        svf.prepare({ sampleRate, static_cast<juce::uint32>(blockSize), chans });
        svf.setType(juce::dsp::StateVariableTPTFilterType::bandpass);
        dryScratch.setSize(2, juce::jmax(1, blockSize), false, true, false);
    }
    void reset() override { svf.reset(); lastCutoffHz = -1.0f; lastResonance = -1.0f; }

    void process(juce::AudioBuffer<float>& buf, int numSamples, int numChannels,
                 float cutoffHz, float resonance) override
    {
        // Skip the coefficient recompute when cutoff/resonance are unchanged.
        if (cutoffHz != lastCutoffHz || resonance != lastResonance)
        {
            const float q = mu_filter::svfResonanceToQ(resonance);
            svf.setCutoffFrequency(cutoffHz);
            svf.setResonance(q);
            bandpassGain = 1.0f / q;
            lastCutoffHz = cutoffHz; lastResonance = resonance;
        }

        // In pieces of at most the scratch size, so a block longer than the prepared one cannot overrun it.
        const int nCh   = juce::jmin(numChannels, 2);
        const int piece = dryScratch.getNumSamples();
        if (piece <= 0) return;   // not prepared
        for (int start = 0; start < numSamples; start += piece)
        {
            const int n = juce::jmin(piece, numSamples - start);
            for (int ch = 0; ch < nCh; ++ch)
                dryScratch.copyFrom(ch, 0, buf, ch, start, n);

            juce::dsp::AudioBlock<float> block(buf.getArrayOfWritePointers(), static_cast<size_t>(nCh),
                                               static_cast<size_t>(start), static_cast<size_t>(n));
            juce::dsp::ProcessContextReplacing<float> ctx(block);
            svf.process(ctx);

            for (int ch = 0; ch < nCh; ++ch)
            {
                auto*       data = buf.getWritePointer(ch) + start;
                const auto* dry  = dryScratch.getReadPointer(ch);
                // The SVF bandpass has centre gain Q, so subtract the 0 dB version (x 1/Q): the notch then nulls
                // the centre at every resonance instead of only where Q happens to be 1.
                for (int i = 0; i < n; ++i)
                    data[i] = dry[i] - data[i] * bandpassGain;
            }
        }
    }

private:
    juce::dsp::StateVariableTPTFilter<float> svf;
    float bandpassGain = 1.0f;   // 1/Q
    juce::AudioBuffer<float> dryScratch;
    float lastCutoffHz = -1.0f, lastResonance = -1.0f;
};
