#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include <cmath>

// insertAlgo = 7 (Compressor) and 8 (Limiter). Same envelope-follower
// algorithm; the differences are the ratio (4:1 vs 100:1) and, for the Limiter, a
// brick-wall peak stage after it, both selected from p.insertAlgo at process time. Sharing one class avoids duplicating
// ~25 lines of identical code; storing one instance at both array indices 7
// and 8 of InsertProcessor's dispatch table is fine because the instance reads
// the ratio per-call from its parameters.
class CompressorLimiterInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int) override
    {
        currentSampleRate = sampleRate;
        smoothedAtt   .reset(sampleRate, 0.015);  // 15 ms — eliminates att/rel knob crackle
        smoothedRel   .reset(sampleRate, 0.015);
        smoothedThresh.reset(sampleRate, 0.015);  // 15 ms — eliminates threshold knob crackle
        smoothedOut   .reset(sampleRate, 0.015);  // 15 ms — same pattern, applied to output gain
        smoothedAtt   .setCurrentAndTargetValue(1.0f);
        smoothedRel   .setCurrentAndTargetValue(1.0f);
        smoothedThresh.setCurrentAndTargetValue(1.0f);
        smoothedOut   .setCurrentAndTargetValue(1.0f);
        reset();
    }
    void reset() override
    {
        envelope[0] = envelope[1] = 0.0f;
        limGain[0] = limGain[1] = 1.0f;
        // Snap the smoothers to their prepare() values so a reset slot ramps in exactly as a fresh one.
        smoothedAtt   .setCurrentAndTargetValue(1.0f);
        smoothedRel   .setCurrentAndTargetValue(1.0f);
        smoothedThresh.setCurrentAndTargetValue(1.0f);
        smoothedOut   .setCurrentAndTargetValue(1.0f);
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& grOut) override
    {
        const int   nChState  = juce::jmin(nCh, 2);   // state is kept for two channels; extra channels pass through
        const float sr        = (float)currentSampleRate;
        // Slot 0 = Threshold 0..100 (mapped to 0..-40 dB), Slot 1 = Output -24..24 dB,
        // Slot 2 = Attack 0..100 ms, Slot 3 = Release 20..2000 ms (log).
        const float threshKnob = insertSlot(p, 0);
        const float outputDb   = insertSlot(p, 1);
        const float attackKnob = insertSlot(p, 2);
        const float relMs      = juce::jmax(1.0f, insertSlot(p, 3));
        const float threshLin  = juce::Decibels::decibelsToGain(-(threshKnob / 100.0f) * 40.0f);
        const float outGain    = juce::Decibels::decibelsToGain(outputDb);
        const float attackMs   = juce::jmax(0.1f, attackKnob);   // the knob is in ms, as labelled
        const bool  isLimiter  = (p.insertAlgo == 8);
        const float ratio      = isLimiter ? 100.0f : 4.0f;
        smoothedAtt   .setTargetValue(std::exp(-2.2f / (attackMs * 0.001f * sr)));
        smoothedRel   .setTargetValue(std::exp(-2.2f / (relMs    * 0.001f * sr)));
        smoothedThresh.setTargetValue(threshLin);
        smoothedOut   .setTargetValue(outGain);

        // Over threshold the gain is (env / thr)^-(1 - 1/ratio), the dB law in one pow; the meter's dB is taken once per block.
        const float slope = -(1.0f - 1.0f / ratio);
        float minGain = 1.0f;  // lowest gain this block (compressor x limiter) — fed back to the UI meter via grOut
        // Sample-major: the four smoothed values advance once per sample and every channel uses them, so the
        // channels' thresholds and gains ramp together (channel-major looping left the right channel stepping).
        auto chans = buf.getArrayOfWritePointers();
        for (int i = 0; i < ns; ++i)
        {
            const float attCoeff = smoothedAtt   .getNextValue();
            const float relCoeff = smoothedRel   .getNextValue();
            const float thr      = smoothedThresh.getNextValue();
            const float og       = smoothedOut   .getNextValue();
            for (int ch = 0; ch < nChState; ++ch)
            {
                float& env = envelope[ch];
                // A NaN or inf sample would stick in the envelope (and inf x a zero gain is NaN): treat it as silence.
                const float xin   = std::isfinite(chans[ch][i]) ? chans[ch][i] : 0.0f;
                const float level = std::abs(xin);
                env = level > env ? attCoeff * env + (1.0f - attCoeff) * level
                                  : relCoeff * env + (1.0f - relCoeff) * level;

                float gain = 1.0f;
                if (env > thr && thr > 1e-8f)
                    gain = std::pow(env / thr, slope);
                float y = xin * gain;

                // Limiter only: a brick-wall stage after the 100:1 envelope stage. The envelope follower cannot react
                // inside its attack time, so a transient would pass the ceiling; this gain is set from the sample
                // itself (instant attack) so no output sample exceeds the ceiling, and it releases over the Release
                // time so the gain does not pump at audio rate.
                if (isLimiter)
                {
                    float& lim = limGain[ch];
                    // The lower of the smoothed and the target threshold: a threshold that drops takes effect at
                    // once (the smoother would otherwise leave the ceiling high for its 15 ms ramp, and at the
                    // start after prepare()); one that rises is still approached smoothly.
                    const float ceiling = juce::jmin(thr, threshLin);
                    const float a    = std::abs(y);
                    const float need = (a > ceiling && a > 1e-9f) ? ceiling / a : 1.0f;
                    lim = juce::jmin(need, lim + (1.0f - lim) * (1.0f - relCoeff));
                    y  *= lim;
                    gain *= lim;
                }

                if (gain < minGain) minGain = gain;
                chans[ch][i] = y * og;
            }
        }
        // Normalise to 0..1 (1 ≡ 24 dB GR) for the UI meter.
        const float peakGainDb = juce::Decibels::gainToDecibels(minGain, -100.0f);
        grOut = juce::jlimit(0.0f, 1.0f, -peakGainDb / 24.0f);
    }

private:
    double currentSampleRate = 44100.0;
    float  envelope[2] = {};
    float  limGain[2]  = { 1.0f, 1.0f };   // the limiter's instant-attack peak stage, 0..1 per channel
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedAtt;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedRel;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedThresh;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedOut;
};
