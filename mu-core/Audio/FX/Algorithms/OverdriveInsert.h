#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include "Audio/AudioFilters.h"
#include "Audio/FX/Algorithms/Adaa1Tanh.h"
#include <juce_dsp/juce_dsp.h>
#include <cmath>
#include <memory>

// insertAlgo = 14. Tube-style overdrive: pre-gain → biased tanh → DC block → tone LP → output trim.
// Bias shifts the signal off the curve's centre before the soft clip, so the clipping is asymmetric and adds even
// harmonics, the warm part of a tube stage; Bias 0 is the symmetric curve. The saturator is first-order
// anti-derivative anti-aliased (ADAA) like SoftClip, on the biased input (Parker et al. 2016, "Reducing the aliasing
// of nonlinear waveshaping using continuous-time convolution"). The static offset tanh(bias) and any drift from the
// asymmetry are removed, the first by subtraction and the rest by the DC block. The Drive, bias and curve run at twice the rate
// (a half-band polyphase IIR, as Tape Sat, a few samples of delay, not reported): up to 40 dB of drive aliased with ADAA alone.
class OverdriveInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int blockSize) override
    {
        currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
        maxBlock = juce::jmax(1, blockSize);
        // Drive and Bias ramp once per oversampled sample, the output once per sample; all keep 15 ms.
        smoothedPreGain.reset(2.0 * currentSampleRate, 0.015);
        smoothedBias.reset(2.0 * currentSampleRate, 0.015);
        smoothedOutGain.reset(currentSampleRate, 0.015);
        // Allocated here, never on the audio thread: 2 channels, one 2x stage, the half-band IIR.
        oversampling = std::make_unique<juce::dsp::Oversampling<float>>(
            2, 1, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true, false);
        oversampling->initProcessing((size_t) maxBlock);
        reset();
    }
    void reset() override
    {
        toneFilter[0].reset();
        toneFilter[1].reset();
        dcIn [0] = dcIn [1] = 0.0f;
        dcOut[0] = dcOut[1] = 0.0f;
        if (oversampling) oversampling->reset();
        // The first block after a reset starts at the knob values (a ramp from unity was a loud, undriven first hit).
        primed = false;
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& /*grOut*/) override
    {
        const int nChState = juce::jmin(nCh, 2);   // state is kept for two channels; extra channels pass through
        if (nChState <= 0 || ns <= 0 || oversampling == nullptr) return;
        // Slot 0 = Drive 0..100, Slot 1 = Output -24..0 dB, Slot 2 = Bias 0..100 %, Slot 3 = Tone 200..20000 Hz (log).
        const float drive    = insertSlot(p, 0);
        const float outputDb = insertSlot(p, 1);
        const float bias     = juce::jlimit(0.0f, 100.0f, insertSlot(p, 2)) / 100.0f * kMaxBias;
        const float toneHz   = juce::jlimit(200.0f, 20000.0f, insertSlot(p, 3));
        const float preGain  = std::pow(10.0f, drive / 100.0f * 2.0f);   // 1..100× (0..40 dB), as SoftClip
        // Square-root makeup, as SoftClip: full 1/preGain would make loud drive settings far quieter.
        const float outGain  = std::pow(10.0f, outputDb / 20.0f) / std::sqrt(preGain);
        const float dcCoeff  = 1.0f - (2.0f * juce::MathConstants<float>::pi * 20.0f / (float) currentSampleRate);
        if (! primed)
            for (auto& a : adaa) a.reset(bias);   // the curve starts at its resting point for this bias, so no first-sample step
        setSmoothed(smoothedPreGain, preGain, primed);
        setSmoothed(smoothedOutGain, outGain, primed);
        setSmoothed(smoothedBias,    bias,    primed);
        primed = true;
        // Tone fully open bypasses the low-pass, as the post-drive tone of the other drive inserts does.
        const bool toneOpen = toneHz >= 19000.0f;
        if (! toneOpen)
            for (int ch = 0; ch < nChState; ++ch)
                toneFilter[ch].prepare(toneHz, (float) currentSampleRate);

        auto chans = buf.getArrayOfWritePointers();
        // Chunks of at most the prepared block size, so the oversampler's buffers never need to grow.
        for (int start = 0; start < ns; start += maxBlock)
        {
            const int n = juce::jmin(maxBlock, ns - start);

            // A NaN or Inf must not latch in the filter states, nor a huge sample overflow them.
            for (int ch = 0; ch < nChState; ++ch)
                for (int i = start; i < start + n; ++i)
                {
                    const float in = chans[ch][i];
                    chans[ch][i] = std::isfinite(in) ? juce::jlimit(-1.0e4f, 1.0e4f, in) : 0.0f;
                }

            // Phase 1: Drive, bias and the ADAA tanh at twice the rate, the resting offset taken off. Sample-major: the ramps
            // advance once per oversampled sample and both channels use them.
            juce::dsp::AudioBlock<float> io(chans, (size_t) nChState, (size_t) start, (size_t) n);
            auto up = oversampling->processSamplesUp(io);
            const size_t m = up.getNumSamples();
            for (size_t i = 0; i < m; ++i)
            {
                const float pg = smoothedPreGain.getNextValue();
                const bool  biasMoving = smoothedBias.isSmoothing();
                const float b  = smoothedBias.getNextValue();
                if (biasMoving || b != lastBias) { lastBias = b; restingOffset = std::tanh(b); }   // the curve's output for silence
                for (int ch = 0; ch < nChState; ++ch)
                {
                    float* d = up.getChannelPointer((size_t) ch);
                    d[i] = adaa[ch].process(d[i] * pg + b) - restingOffset;
                }
            }
            oversampling->processSamplesDown(io);

            // Phase 2: DC block, Tone and Output at the sample rate.
            for (int i = start; i < start + n; ++i)
            {
                const float og = smoothedOutGain.getNextValue();
                for (int ch = 0; ch < nChState; ++ch)
                {
                    const float centred = chans[ch][i];
                    float& di   = dcIn [ch];
                    float& dout = dcOut[ch];
                    const float dc = centred - di + dcCoeff * dout;
                    di   = centred;
                    dout = dc;
                    float y = dc;
                    if (toneOpen) toneFilter[ch].setState(dc);   // bypassed: follow the signal, so closing the tone has no step
                    else          y = toneFilter[ch].process(dc);
                    chans[ch][i] = y * og;
                }
            }
        }
    }

private:
    static constexpr float kMaxBias = 0.6f;   // the offset at Bias 100 %, in units of the curve's knee

    double    currentSampleRate = 44100.0;
    int       maxBlock = 512;
    std::unique_ptr<juce::dsp::Oversampling<float>> oversampling;
    OnePoleLP toneFilter[2];
    float     dcIn [2] = {};
    float     dcOut[2] = {};
    mu_audio::Adaa1Tanh adaa[2];
    bool  primed = false;
    float lastBias = 0.0f, restingOffset = 0.0f;   // tanh(lastBias), taken again only when the bias moves
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedPreGain;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedOutGain;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedBias;
};
