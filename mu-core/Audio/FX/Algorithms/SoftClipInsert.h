#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include "Audio/FX/Algorithms/Adaa1Tanh.h"
#include <cmath>

// insertAlgo = 1. Soft clipping via anti-derivative anti-aliased (ADAA) tanh (mu_audio::Adaa1Tanh).
class SoftClipInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int) override
    {
        // 15 ms ramps on preGain + outGain eliminate per-block step crackle on drive/output knob movement.
        smoothedPreGain.reset(sampleRate, 0.015);
        smoothedOutGain.reset(sampleRate, 0.015);
        reset();
    }
    void reset() override
    {
        // The first block after a reset starts at the knob values (a ramp from unity was a loud, undriven first hit).
        primed = false;
        adaa[0].reset();
        adaa[1].reset();
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& /*grOut*/) override
    {
        const int nChState = juce::jmin(nCh, 2);   // state is kept for two channels; extra channels pass through
        // Slot 0 = Drive 0..100, Slot 1 = Output -24..0 dB. Slot 3 (LPF) is
        // applied downstream by InsertProcessor's post-drive tone filter.
        const float drive   = insertSlot(p, 0);
        const float outputDb = insertSlot(p, 1);
        const float preGain = std::pow(10.0f, drive / 100.0f * 2.0f);
        // Square-root makeup, as the filter drive stage uses: full 1/preGain made loud drive settings ~40 dB quieter.
        const float outGain = std::pow(10.0f, outputDb / 20.0f) / std::sqrt(preGain);
        setSmoothed(smoothedPreGain, preGain, primed);
        setSmoothed(smoothedOutGain, outGain, primed);
        primed = true;
        // Sample-major: each smoothed gain advances once per sample and every channel uses it, so the right
        // channel ramps with the left (channel-major looping left the right one stepping per block).
        auto chans = buf.getArrayOfWritePointers();
        for (int i = 0; i < ns; ++i)
        {
            const float pg = smoothedPreGain.getNextValue();
            const float og = smoothedOutGain.getNextValue();
            for (int ch = 0; ch < nChState; ++ch)
                chans[ch][i] = adaa[ch].process(chans[ch][i] * pg) * og;
        }
    }

private:
    mu_audio::Adaa1Tanh adaa[2];
    bool primed = false;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedPreGain;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedOutGain;
};
