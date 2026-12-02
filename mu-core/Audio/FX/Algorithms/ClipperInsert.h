#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include "Audio/FX/Algorithms/Adaa1Tanh.h"
#include <cmath>

// insertAlgo = 5. Hard-clip at a user-set threshold + post-output gain.
// Distinct from HardClipInsert (unity threshold, with a Drive knob); Clipper exposes the threshold as a knob so the user
// can sculpt sustain. The same first-order ADAA (Parker et al. 2016) on x / threshold cuts the clip's aliasing.
class ClipperInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int) override
    {
        smoothedThresh .reset(sampleRate, 0.015);
        smoothedOutGain.reset(sampleRate, 0.015);
        reset();
    }
    void reset() override
    {
        // The first block after a reset starts at the knob values (a ramp from unity let the first hit through unclipped).
        primed = false;
        adaa[0].reset();
        adaa[1].reset();
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& grOut) override
    {
        // Slot 0 = Threshold 0..100 (encoded as 0..1 internal); Slot 1 = Output -24..0 dB.
        const float thresh   = juce::jlimit(0.001f, 1.0f, insertSlot(p, 0) / 100.0f);
        const float outputDb = insertSlot(p, 1);
        const float outGain  = std::pow(10.0f, outputDb / 20.0f);
        setSmoothed(smoothedThresh,  thresh,  primed);
        setSmoothed(smoothedOutGain, outGain, primed);
        primed = true;
        const int nChState = juce::jmin(nCh, 2);   // state is kept for two channels; extra channels pass through
        // Sample-major: each smoothed value advances once per sample and every channel uses it, so the
        // right channel ramps with the left (channel-major looping left the right one stepping per block).
        auto chans = buf.getArrayOfWritePointers();
        float peakOver = 1.0f;   // the largest input / threshold ratio this block (1 = nothing clipped)
        for (int i = 0; i < ns; ++i)
        {
            const float t  = smoothedThresh .getNextValue();
            const float og = smoothedOutGain.getNextValue();
            for (int ch = 0; ch < nChState; ++ch)
            {
                // Clip u = x / t at +-1 (averaged over the step from the last u), then scale back by t.
                const float x = chans[ch][i];
                const float over = std::abs(x) / t;
                if (over > peakOver) peakOver = over;
                const float u = std::isfinite(x) ? x / t : 0.0f;
                chans[ch][i] = adaa[ch].process(u) * t * og;
            }
        }
        // How hard the clip bit this block, as the Compressor's meter reads: 0..1, 1 = 24 dB of reduction.
        // One log per block, and only when something clipped. A NaN sample never raises it (the compare is false).
        grOut = peakOver > 1.0f ? juce::jlimit(0.0f, 1.0f, 20.0f * std::log10(peakOver) / 24.0f) : 0.0f;
    }

private:
    mu_audio::Adaa1Clip adaa[2];
    bool primed = false;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedThresh;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedOutGain;
};
