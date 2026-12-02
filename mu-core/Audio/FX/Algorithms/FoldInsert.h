#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include <juce_dsp/juce_dsp.h>
#include <cmath>
#include <memory>

// insertAlgo = 3. Triangular foldback distortion — wraps the signal back inside [-1, +1] by reflecting whenever |x| exceeds 1.
// Folding at up to 40 dB of drive throws energy far above Nyquist, so the fold runs at twice the rate (a half-band polyphase IIR,
// as Tape Sat and the Waveshaper, a few samples of delay, not reported) and is first-order ADAA there (Parker et al. 2016): each
// output is the fold averaged over the step from the previous input, from the fold's exact antiderivative.
class FoldInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int blockSize) override
    {
        const double sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        maxBlock = juce::jmax(1, blockSize);
        // The Drive ramp runs once per oversampled sample, the output ramp once per sample; both keep 15 ms.
        smoothedPreGain.reset(2.0 * sr, 0.015);
        smoothedOutGain.reset(sr, 0.015);
        // Allocated here, never on the audio thread: 2 channels, one 2x stage, the half-band IIR.
        oversampling = std::make_unique<juce::dsp::Oversampling<float>>(
            2, 1, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true, false);
        oversampling->initProcessing((size_t) maxBlock);
        reset();
    }
    void reset() override
    {
        // The first block after a reset starts at the knob values (a ramp from unity was a quiet, unfolded first hit).
        primed = false;
        xPrev[0] = xPrev[1] = 0.0f;
        if (oversampling) oversampling->reset();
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
        const int nChState = juce::jmin(nCh, 2);   // state is kept for two channels; extra channels pass through
        if (nChState <= 0 || ns <= 0 || oversampling == nullptr) return;
        const float drive    = insertSlot(p, 0);
        const float outputDb = insertSlot(p, 1);
        const float preGain  = std::pow(10.0f, drive / 100.0f * 2.0f);
        // Folding keeps the signal inside +/-1 at any drive, so the output gain is the Output knob alone
        // (dividing by preGain made loud drive settings nearly silent).
        const float outGain  = std::pow(10.0f, outputDb / 20.0f);
        setSmoothed(smoothedPreGain, preGain, primed);
        setSmoothed(smoothedOutGain, outGain, primed);
        primed = true;

        auto chans = buf.getArrayOfWritePointers();
        // Chunks of at most the prepared block size, so the oversampler's buffers never need to grow.
        for (int start = 0; start < ns; start += maxBlock)
        {
            const int n = juce::jmin(maxBlock, ns - start);

            // A NaN or Inf must not reach the oversampler's filter states.
            for (int ch = 0; ch < nChState; ++ch)
                for (int i = start; i < start + n; ++i)
                    if (! std::isfinite(chans[ch][i])) chans[ch][i] = 0.0f;

            // Phase 1: Drive and the ADAA fold at twice the rate. Sample-major: the Drive ramp advances once per oversampled
            // sample and both channels use it.
            juce::dsp::AudioBlock<float> io(chans, (size_t) nChState, (size_t) start, (size_t) n);
            auto up = oversampling->processSamplesUp(io);
            const size_t m = up.getNumSamples();
            for (size_t i = 0; i < m; ++i)
            {
                const float pg = smoothedPreGain.getNextValue();
                for (int ch = 0; ch < nChState; ++ch)
                {
                    float* d = up.getChannelPointer((size_t) ch);
                    float& xp = xPrev[ch];
                    const float x = d[i] * pg;
                    // A tiny step divides rounding error: use the fold at the step's midpoint instead.
                    const double dx = (double) x - (double) xp;
                    d[i] = (float) (std::abs(dx) < 1.0e-5 ? fold(0.5 * ((double) x + xp)) : (foldIntegral(x) - foldIntegral(xp)) / dx);
                    xp = x;
                }
            }
            oversampling->processSamplesDown(io);

            // Phase 2: the Output gain at the sample rate.
            for (int i = start; i < start + n; ++i)
            {
                const float og = smoothedOutGain.getNextValue();
                for (int ch = 0; ch < nChState; ++ch)
                    chans[ch][i] *= og;
            }
        }
    }

private:
    float xPrev[2] = {};
    bool  primed = false;
    int   maxBlock = 512;
    std::unique_ptr<juce::dsp::Oversampling<float>> oversampling;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedPreGain;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedOutGain;
};
