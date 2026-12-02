#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include "InsertSupport.h"
#include <cmath>

// insertAlgo = 21. Tremolo: the level is multiplied by a low-frequency wave, so the sound pulses.
//   - Rate    0.1..20 Hz (log). With the insert's Sync on it is the length of one pulse in 1/64..64 sixteenth notes of the
//             tempo instead (the shortest steps reach audio rate at fast tempos, an AM effect); the rate follows the tempo but is
//             not locked to the song position.
//   - Depth   0..100 %: how deep the dips go (100 % dips to silence). At 0 % the sound is untouched, so Depth is also the mix.
//   - Shape   Sine, Triangle or Square. The square is rounded over about 2 ms so it does not click.
//   - Phase   0..100 %: how far the right channel's wave is behind the left; 100 % is opposite, which pans the sound
//             left and right (auto-pan).
class TremoloInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int) override
    {
        sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        depthSm.reset(sr, 0.02);
        offsSm.reset(sr, 0.02);
        for (auto& w : wave) w.prepare(sr);
        reset();
    }

    void reset() override
    {
        phase = 0.0;
        for (auto& w : wave) w.reset();
        primed = false;   // the smoothers snap to their targets on the next block, as a fresh instance does
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& /*grOut*/) override
    {
        const int nChState = juce::jmin(nCh, 2);
        // Slot 0 = Rate 0.1..20 Hz (log), 1 = Depth 0..100 %, 2 = Shape 0..2, 3 = Phase 0..100 %.
        float rate = juce::jlimit(0.1f, 20.0f, insertSlot(p, 0));
        if (p.insertSync)
        {
            const double n = mu_ui::rateSyncSixteenthsFromNorm(p.insertParam[0]);
            rate = (float) (1.0 / (n * mu_ui::insertSixteenthSeconds(tempoBpm)));
        }
        const float depth = juce::jlimit(0.0f, 1.0f, insertSlot(p, 1) * 0.01f);
        const int   shape = juce::jlimit(0, 2, (int) std::round(insertSlot(p, 2)));
        const float offs  = juce::jlimit(0.0f, 1.0f, insertSlot(p, 3) * 0.01f) * 0.5f;   // 100 % = half a turn
        setSmoothed(depthSm, depth, primed);   // Depth and Phase glide (20 ms): a stepped gain or wave position clicks
        setSmoothed(offsSm,  offs,  primed);
        primed = true;
        const double inc = rate / sr;   // the phase is double: in float a slow rate at a high sample rate ran up to 15 % off
        auto chans = buf.getArrayOfWritePointers();
        for (int i = 0; i < ns; ++i)
        {
            const float d = depthSm.getNextValue();
            const float o = offsSm.getNextValue();
            for (int ch = 0; ch < nChState; ++ch)
            {
                const float w = wave[ch].next(phase + (ch == 0 ? 0.0 : (double) o), shape);   // -1..1
                chans[ch][i] *= 1.0f - d * 0.5f * (1.0f - w);
            }
            phase += inc;
            if (phase >= 1.0) phase -= 1.0;
        }
    }

private:
    double sr = 44100.0;
    double phase = 0.0;
    bool   primed = false;
    mu_audio::insert_support::ShapedWave wave[2];
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> depthSm, offsSm;
};
