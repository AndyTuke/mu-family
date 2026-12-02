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
        smoothedPreGain.reset(sampleRate, 0.015);
        smoothedOutGain.reset(sampleRate, 0.015);
        reset();
    }
    void reset() override
    {
        // The first block after a reset starts at the knob values (a ramp from unity was a quiet, unfolded first hit).
        primed = false;
        xPrev[0] = xPrev[1] = 0.0f;
    }

    // Triangle fold with period 4, closed form (no clamp, so a hard-driven input keeps folding):
    // t = (x + 1) mod 4 in [0, 4); rising 0..2 gives -1..+1, falling 2..4 gives +1..-1.
    // In double: the +1 offset would otherwise round away a quiet signal's detail.
    static double phase(double x) noexcept
    {
        const double t = std::fmod(x + 1.0, 4.0);
        return t < 0.0 ? t + 4.0 : t;
    }
    static double fold(double x) noexcept
    {
        const double t = phase(x);
        return t < 2.0 ? t - 1.0 : 3.0 - t;
    }
    // Its antiderivative: zero at every period start and zero-mean over a period, so it is periodic too.
    static double foldIntegral(double x) noexcept
    {
        const double t = phase(x);
        return t < 2.0 ? 0.5 * t * t - t : -0.5 * t * t + 3.0 * t - 4.0;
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
        setSmoothed(smoothedPreGain, preGain, primed);
        setSmoothed(smoothedOutGain, outGain, primed);
        primed = true;
        const int nChState = juce::jmin(nCh, 2);   // state is kept for two channels; extra channels pass through
        // Sample-major: each smoothed gain advances once per sample and every channel uses it, so the right
        // channel ramps with the left (channel-major looping left the right one stepping per block).
        auto chans = buf.getArrayOfWritePointers();
        for (int i = 0; i < ns; ++i)
        {
            const float pg = smoothedPreGain.getNextValue();
            const float og = smoothedOutGain.getNextValue();
            for (int ch = 0; ch < nChState; ++ch)
            {
                float& xp = xPrev[ch];
                const float x = chans[ch][i] * pg;
                float fx = 0.0f;
                if (std::isfinite(x))
                {
                    // A tiny step divides rounding error: use the fold at the step's midpoint instead.
                    const double dx = (double) x - (double) xp;
                    fx = (float) (std::abs(dx) < 1.0e-5 ? fold(0.5 * ((double) x + xp)) : (foldIntegral(x) - foldIntegral(xp)) / dx);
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
    bool  primed = false;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedPreGain;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedOutGain;
};
