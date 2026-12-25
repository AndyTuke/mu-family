#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include "Audio/ExpDecay.h"   // mu-core: one-multiply exponential decay
#include <cmath>

// KickEngine — a synthesized 909-style kick: a sine body with an exponential PITCH
// envelope (start tune → base) for the thump, an exponential AMP envelope, and a tanh
// drive for click/punch. Mono; rendered (additively) into every channel of the buffer.
// Sample-accurate onset: trigger() takes the step's sample offset within the block.
// Allocation-free.
namespace mu_on
{

class KickEngine
{
public:
    void prepare(double sr) noexcept
    {
        sampleRate = sr > 0.0 ? sr : 44100.0; active = false; carry = 0.0f;
        driveCoef = 1.0f - std::exp(-1.0f / (0.003f * (float) sampleRate));
        carryMul = std::exp(-1.0f / (0.0015f * (float) sampleRate));   // the old hit fades out over about 1.5 ms at a retrigger
    }

    // baseFreq Hz, pitch amount Hz (added at the attack), pitch/amp decays in ms, drive 0..1.
    void setParams(float baseHz, float pitchAmtHz, float pitchDecMs, float ampDecMs, float drv) noexcept
    {
        baseFreq = baseHz;
        pitchAmt = pitchAmtHz;
        pitchEnv.setTimeConstant(pitchDecMs * 0.001f * (float) sampleRate);
        ampEnv  .setTimeConstant(ampDecMs   * 0.001f * (float) sampleRate);
        drive    = juce::jlimit(0.0f, 1.0f, drv);
    }

    // `semitones` transposes the hit from the Tune (the Step panel's Octave and Note).
    void trigger(float velocity, int onset = 0, float semitones = 0.0f) noexcept
    {
        restart = true; pendingVel = velocity; pendingOnset = juce::jmax(0, onset); pendingMul = std::exp2(semitones * (1.0f / 12.0f));
    }

    // Silence the voice immediately (e.g. transport stop). Allocation-free.
    void reset() noexcept { active = false; restart = false; carry = 0.0f; }

    void render(juce::AudioBuffer<float>& buf, int n) noexcept
    {
        const int chs = buf.getNumChannels();
        if (! active && carry <= 1.0e-5f) { driveNow = drive; shaped = juce::jmin(1.0f, drive * 20.0f); }
        for (int i = 0; i < n; ++i)
        {
            // Sample-accurate onset: a step landing mid-block starts the voice at its offset.
            if (restart && i >= pendingOnset)
            {
                // A kick still ringing keeps its oscillator and fades out under the new hit (carry), instead of jumping to the
                // new hit's phase 0: a click on a long decay otherwise.
                if (active) { oldPhase = phase; oldInc = twoPi * lastFreq / (float) sampleRate; carry = lastGain; }
                active = true; phase = 0.0f; t = 0.0f; restart = false; stepMul = pendingMul;
                pitchEnv.reset(1.0f);
                ampEnv.reset(pendingVel);
            }

            float s = 0.0f;
            if (active)
            {
                const float pEnv = pitchEnv.next();
                const float freq = (baseFreq + pitchAmt * pEnv) * stepMul;
                const float aEnv = ampEnv.next();   // starts at the velocity
                s = std::sin(phase) * aEnv;
                lastGain = aEnv; lastFreq = freq;

                phase += twoPi * freq / (float) sampleRate;
                if (phase > twoPi) phase -= twoPi;
                t += 1.0f;
                if (aEnv < 1.0e-4f && t > 16.0f) active = false;
            }
            if (carry > 1.0e-5f)
            {
                s += std::sin(oldPhase) * carry;
                oldPhase += oldInc; if (oldPhase > twoPi) oldPhase -= twoPi;
                carry *= carryMul;
            }
            driveNow += (drive - driveNow) * driveCoef;
            shaped   += (juce::jmin(1.0f, drive * 20.0f) - shaped) * driveCoef;
            if (shaped > 1.0e-5f && (active || carry > 1.0e-5f))
            {
                // The shaper is not a straight wire at Drive 0, so the first twentieth of the knob brings it in.
                const float wet = std::tanh(s * (1.0f + driveNow * 4.0f)) / (1.0f + driveNow * 0.5f);
                s += (wet - s) * shaped;
            }
            for (int c = 0; c < chs; ++c) buf.addSample(c, i, s);
        }
    }

private:
    static constexpr float twoPi = 6.28318530718f;

    double sampleRate = 44100.0;
    float  baseFreq = 50.0f, pitchAmt = 220.0f, drive = 0.2f, driveNow = 0.2f, driveCoef = 0.01f, shaped = 1.0f;
    float  phase = 0.0f, t = 0.0f, pendingVel = 1.0f, stepMul = 1.0f, pendingMul = 1.0f;
    mu_core::ExpDecay pitchEnv, ampEnv;   // pitch sweep (start tune → base) and amp decay
    int    pendingOnset = 0;
    bool   active = false, restart = false;
    float  oldPhase = 0.0f, oldInc = 0.0f, carry = 0.0f, carryMul = 0.99f, lastGain = 0.0f, lastFreq = 0.0f;   // the previous hit while it fades
};

} // namespace mu_on
