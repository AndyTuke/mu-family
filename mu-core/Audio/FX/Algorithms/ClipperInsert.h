#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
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
        smoothedThresh .reset(sampleRate, 0.015);  smoothedThresh .setCurrentAndTargetValue(1.0f);
        smoothedOutGain.reset(sampleRate, 0.015);  smoothedOutGain.setCurrentAndTargetValue(1.0f);
        reset();
    }
    void reset() override
    {
        // Snap the smoothers to their prepare() values so a reset slot ramps in exactly as a fresh one.
        smoothedThresh .setCurrentAndTargetValue(1.0f);
        smoothedOutGain.setCurrentAndTargetValue(1.0f);
        uPrev[0] = uPrev[1] = 0.0f;
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& grOut) override
    {
        // Slot 0 = Threshold 0..100 (encoded as 0..1 internal); Slot 1 = Output -24..0 dB.
        const float thresh   = juce::jlimit(0.001f, 1.0f, insertSlot(p, 0) / 100.0f);
        const float outputDb = insertSlot(p, 1);
        const float outGain  = std::pow(10.0f, outputDb / 20.0f);
        smoothedThresh .setTargetValue(thresh);
        smoothedOutGain.setTargetValue(outGain);
        // Sample-major: each smoothed value advances once per sample and every channel uses it, so the
        // right channel ramps with the left (channel-major looping left the right one stepping per block).
        auto chans = buf.getArrayOfWritePointers();
        float peakOver = 1.0f;   // the largest input / threshold ratio this block (1 = nothing clipped)
        for (int i = 0; i < ns; ++i)
        {
            const float t  = smoothedThresh .getNextValue();
            const float og = smoothedOutGain.getNextValue();
            for (int ch = 0; ch < nCh; ++ch)
            {
                // Clip u = x / t at +-1 (averaged over the step from the last u), then scale back by t.
                const float x = chans[ch][i];
                const float over = std::abs(x) / t;
                if (over > peakOver) peakOver = over;
                float& up = uPrev[ch < 2 ? ch : 0];
                const float u  = std::isfinite(x) ? x / t : 0.0f;
                const float du = u - up;
                const float y  = std::abs(du) < 1e-3f ? juce::jlimit(-1.0f, 1.0f, 0.5f * (u + up))
                                                      : (clipIntegral(u) - clipIntegral(up)) / du;
                up = u;
                chans[ch][i] = y * t * og;
            }
        }
        // How hard the clip bit this block, as the Compressor's meter reads: 0..1, 1 = 24 dB of reduction.
        // One log per block, and only when something clipped. A NaN sample never raises it (the compare is false).
        grOut = peakOver > 1.0f ? juce::jlimit(0.0f, 1.0f, 20.0f * std::log10(peakOver) / 24.0f) : 0.0f;
    }

private:
    // The antiderivative of a clip at +-1: x^2 / 2 inside, |x| - 1/2 outside.
    static float clipIntegral(float x) noexcept
    {
        if (x >  1.0f) return  x - 0.5f;
        if (x < -1.0f) return -x - 0.5f;
        return 0.5f * x * x;
    }

    float uPrev[2] = {};
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedThresh;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedOutGain;
};
