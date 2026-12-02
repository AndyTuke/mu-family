#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include <cmath>

// insertAlgo = 7 (Compressor) and 8 (Limiter). One class at both dispatch indices: the ratio (4:1 or 100:1) and, for the
// Limiter, a brick-wall peak stage after it are picked from p.insertAlgo at process time.
// Feed-forward design after Giannoulis, Massberg & Reiss 2012, "Digital dynamic range compressor design — a tutorial and
// analysis": the channels are linked (the louder one sets one gain, so the stereo image holds still), the gain computer has a
// 6 dB soft knee (the Limiter's is hard), and the detector runs in the log domain on the gain reduction, with the smooth decoupled peak form (release
// then attack), so bass does not ripple the gain at audio rate as a linear-level follower does.
class CompressorLimiterInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int) override
    {
        currentSampleRate = sampleRate;
        smoothedAtt     .reset(sampleRate, 0.015);  // 15 ms — eliminates att/rel knob crackle
        smoothedRel     .reset(sampleRate, 0.015);
        smoothedThreshDb.reset(sampleRate, 0.015);  // 15 ms — eliminates threshold knob crackle
        smoothedOut     .reset(sampleRate, 0.015);  // 15 ms — same pattern, applied to output gain
        reset();
    }
    void reset() override
    {
        grRelease = grSmooth = 0.0f;
        limGain = 1.0f;
        // The first block after a reset starts at the knob values (a ramp from defaults let the first hit through uncompressed).
        primed = false;
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& grOut) override
    {
        const int   nChState  = juce::jmin(nCh, 2);   // two channels are linked; extra channels pass through
        if (nChState <= 0) return;
        const float sr        = (float)currentSampleRate;
        // Slot 0 = Threshold 0..100 (mapped to 0..-40 dB), Slot 1 = Output -24..24 dB,
        // Slot 2 = Attack 0..100 ms, Slot 3 = Release 20..2000 ms (log).
        const float threshDb   = -(insertSlot(p, 0) / 100.0f) * 40.0f;
        const float outGain    = juce::Decibels::decibelsToGain(insertSlot(p, 1));
        const float attackMs   = juce::jmax(0.1f, insertSlot(p, 2));   // the knob is in ms, as labelled
        const float relMs      = juce::jmax(1.0f, insertSlot(p, 3));
        const bool  isLimiter  = (p.insertAlgo == 8);
        const float ratio      = isLimiter ? 100.0f : 4.0f;
        const float slope      = 1.0f / ratio - 1.0f;   // dB of gain change per dB over threshold (negative)
        const float kneeDb     = isLimiter ? 0.0f : kKneeDb;   // a limiter leaves everything under its ceiling alone
        setSmoothed(smoothedAtt,      std::exp(-2.2f / (attackMs * 0.001f * sr)), primed);
        setSmoothed(smoothedRel,      std::exp(-2.2f / (relMs    * 0.001f * sr)), primed);
        setSmoothed(smoothedThreshDb, threshDb, primed);
        setSmoothed(smoothedOut,      outGain,  primed);
        primed = true;
        const float targetCeiling = juce::Decibels::decibelsToGain(threshDb);

        float minGain = 1.0f;  // lowest gain this block (compressor x limiter) — fed back to the UI meter via grOut
        auto chans = buf.getArrayOfWritePointers();
        for (int i = 0; i < ns; ++i)
        {
            const float attCoeff = smoothedAtt     .getNextValue();
            const float relCoeff = smoothedRel     .getNextValue();
            const float thrDb    = smoothedThreshDb.getNextValue();
            const float og       = smoothedOut     .getNextValue();

            // Linked detector input: the louder channel. A NaN or inf sample is treated as silence (it would stick in the state).
            float x[2] = { 0.0f, 0.0f };
            float level = 0.0f;
            for (int ch = 0; ch < nChState; ++ch)
            {
                x[ch] = std::isfinite(chans[ch][i]) ? chans[ch][i] : 0.0f;
                level = juce::jmax(level, std::abs(x[ch]));
            }

            // Gain computer: the wanted reduction in dB, with a soft knee kKneeDb wide around the threshold.
            float wantDb = 0.0f;
            if (level > 1.0e-6f)
            {
                const float over = juce::Decibels::gainToDecibels(level) - thrDb;
                if (over >= 0.5f * kneeDb)       wantDb = -slope * over;
                else if (over > -0.5f * kneeDb)  { const float k = over + 0.5f * kneeDb; wantDb = -slope * k * k / (2.0f * kneeDb); }
            }

            // Smooth decoupled peak detector on the reduction (dB): release follows downward, attack smooths the result.
            grRelease = juce::jmax(wantDb, relCoeff * grRelease + (1.0f - relCoeff) * wantDb);
            grSmooth  = attCoeff * grSmooth + (1.0f - attCoeff) * grRelease;
            if (grSmooth < 1.0e-9f) grSmooth = 0.0f;
            float gain = grSmooth > 0.0f ? juce::Decibels::decibelsToGain(-grSmooth) : 1.0f;

            // Limiter only: a brick-wall stage after the 100:1 stage. The detector cannot react inside its attack time, so a
            // transient would pass the ceiling; this gain is set from the sample itself (instant attack, linked) so no output
            // sample exceeds the ceiling, and it releases over the Release time so the gain does not pump at audio rate.
            if (isLimiter)
            {
                // The lower of the smoothed and the target threshold: a threshold that drops takes effect at once; one that rises
                // is still approached smoothly.
                const float ceiling = juce::jmin(juce::Decibels::decibelsToGain(thrDb), targetCeiling);
                const float a    = level * gain;
                const float need = (a > ceiling && a > 1e-9f) ? ceiling / a : 1.0f;
                limGain = juce::jmin(need, limGain + (1.0f - limGain) * (1.0f - relCoeff));
                gain *= limGain;
            }

            if (gain < minGain) minGain = gain;
            for (int ch = 0; ch < nChState; ++ch)
                chans[ch][i] = x[ch] * gain * og;
        }
        // Normalise to 0..1 (1 ≡ 24 dB GR) for the UI meter.
        const float peakGainDb = juce::Decibels::gainToDecibels(minGain, -100.0f);
        grOut = juce::jlimit(0.0f, 1.0f, -peakGainDb / 24.0f);
    }

private:
    static constexpr float kKneeDb = 6.0f;

    double currentSampleRate = 44100.0;
    float  grRelease = 0.0f, grSmooth = 0.0f;   // the detector's two stages, dB of reduction (>= 0)
    float  limGain   = 1.0f;                    // the limiter's instant-attack peak stage, 0..1, linked
    bool   primed    = false;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedAtt;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedRel;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedThreshDb;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedOut;
};
