#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include <cmath>

// insertAlgo = 3. Triangular foldback distortion — wraps the signal
// back inside [-1, +1] by reflecting whenever |x| exceeds 1. First-order ADAA (Parker et al. 2016): each output is the
// fold averaged over the step from the previous input, from the fold's exact antiderivative, which cuts the aliasing
// the folds' sharp corners throw back at high drive.
class FoldInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int) override
    {
        smoothedPreGain.reset(sampleRate, 0.015);  smoothedPreGain.setCurrentAndTargetValue(1.0f);
        smoothedOutGain.reset(sampleRate, 0.015);  smoothedOutGain.setCurrentAndTargetValue(1.0f);
        reset();
    }
    void reset() override
    {
        // Snap the gain smoothers to their prepare() values so a reset slot ramps in exactly as a fresh one.
        smoothedPreGain.setCurrentAndTargetValue(1.0f);
        smoothedOutGain.setCurrentAndTargetValue(1.0f);
        xPrev[0] = xPrev[1] = 0.0f;
    }

    // Triangle fold with period 4, closed form (no clamp, so a hard-driven input keeps folding):
    // t = (x + 1) mod 4 in [0, 4); rising 0..2 gives -1..+1, falling 2..4 gives +1..-1.
    static float phase(float x) noexcept
    {
        float t = std::fmod(x + 1.0f, 4.0f);
        return t < 0.0f ? t + 4.0f : t;
    }
    static float fold(float x) noexcept
    {
        const float t = phase(x);
        return t < 2.0f ? t - 1.0f : 3.0f - t;
    }
    // Its antiderivative: zero at every period start and zero-mean over a period, so it is periodic too.
    static float foldIntegral(float x) noexcept
    {
        const float t = phase(x);
        return t < 2.0f ? 0.5f * t * t - t : -0.5f * t * t + 3.0f * t - 4.0f;
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& /*grOut*/) override
    {
        const float drive    = insertSlot(p, 0);
        const float outputDb = insertSlot(p, 1);
        const float preGain  = std::pow(10.0f, drive / 100.0f * 2.0f);
        // Folding keeps the signal inside +/-1 at any drive, so the output gain is the Output knob alone
        // (dividing by preGain made loud drive settings nearly silent).
        const float outGain  = std::pow(10.0f, outputDb / 20.0f);
        smoothedPreGain.setTargetValue(preGain);
        smoothedOutGain.setTargetValue(outGain);
        // Sample-major: each smoothed gain advances once per sample and every channel uses it, so the right
        // channel ramps with the left (channel-major looping left the right one stepping per block).
        auto chans = buf.getArrayOfWritePointers();
        for (int i = 0; i < ns; ++i)
        {
            const float pg = smoothedPreGain.getNextValue();
            const float og = smoothedOutGain.getNextValue();
            for (int ch = 0; ch < nCh; ++ch)
            {
                float& xp = xPrev[ch < 2 ? ch : 0];
                const float x = chans[ch][i] * pg;
                float fx = 0.0f;
                if (std::isfinite(x))
                {
                    // A tiny step divides rounding error: use the fold at the step's midpoint instead.
                    const float dx = x - xp;
                    fx = std::abs(dx) < 1e-3f ? fold(0.5f * (x + xp)) : (foldIntegral(x) - foldIntegral(xp)) / dx;
                    xp = x;
                }
                else
                    xp = 0.0f;   // a NaN / Inf burst leaves no trace
                chans[ch][i] = fx * og;
            }
        }
    }

private:
    float xPrev[2] = {};
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedPreGain;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedOutGain;
};
