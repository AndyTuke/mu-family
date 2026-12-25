#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include "Audio/MultiModeFilter.h"   // mu-core
#include "Audio/ExpDecay.h"          // mu-core: one-multiply exponential decay
#include "Audio/ChordVoicing.h"
#include "Audio/PolyBlep.h"
#include <cmath>

// ChordEngine — a chord player for dub-techno stabs and pads: up to six notes of one chord on band-limited oscillators
// (saw, square or a narrow pulse), summed into one low-pass MultiModeFilter (mu-core) with a drive on its input and its
// own A/D/S/R envelope on the cutoff, then one A/D/S/R amp envelope. A step names the chord (ChordVoicing.h); the notes
// are held to the end of the step and then released. A new step replaces the chord that is sounding.
//
// Block-rate filter envelope (the cutoff is set once per block); oscillators and the amp envelope are per-sample.
namespace mu_on
{

class ChordEngine
{
public:
    enum Wave { Saw = 0, Square = 1, Pulse = 2 };

    void prepare(double sr, int maxBlock)
    {
        sampleRate = sr > 0.0 ? sr : 44100.0;
        filter.prepare(sampleRate, maxBlock, 2);
        filter.setType(0);   // LP12
        carryMul = std::exp(-1.0f / (0.0015f * (float) sampleRate));   // the old chord fades out over about 1.5 ms at a retrigger
        waveStep = 1.0f / (0.005f * (float) sampleRate);
        active = false; carry = 0.0f;
    }

    // wave 0..2; cutHz; res 0..1; drv 0..1 (the filter's input drive); env 0..1 (filter envelope depth); edecMs the
    // filter envelope's decay; atkMs / decMs / relMs the amp times; sus 0..1; fatkMs / fsus / frelMs the filter envelope's
    // attack, sustain level and release; root 0..11 and scale: the master key.
    void setParams(int wave_, float cutHz, float res, float drv, float env_, float edecMs,
                   float atkMs, float decMs, float sus_, float relMs, float fatkMs, float fsus_, float frelMs,
                   int root, int scale) noexcept
    {
        fAtkSamples = juce::jmax(1.0f, fatkMs * 0.001f * (float) sampleRate);
        fSustain    = juce::jlimit(0.0f, 1.0f, fsus_);
        fRelSamples = juce::jmax(1.0f, frelMs * 0.001f * (float) sampleRate);
        waveWanted = juce::jlimit(0, 2, wave_);
        baseCut  = cutHz;
        envDepth = juce::jlimit(0.0f, 1.0f, env_);
        filterEnvInv = 1.0f / juce::jmax(1.0f, edecMs * 0.001f * (float) sampleRate);
        atkInv   = 1.0f / juce::jmax(1.0f, atkMs * 0.001f * (float) sampleRate);
        decayEnv.setTimeConstant(decMs * 0.001f * (float) sampleRate);
        sustain  = juce::jlimit(0.0f, 1.0f, sus_);
        relMul   = std::exp(-1.0f / juce::jmax(1.0f, relMs * 0.001f * (float) sampleRate));
        keyRoot  = root;
        keyScale = scale;
        filter.setResonance(juce::jlimit(0.0f, 1.0f, res));
        filter.setDrive(juce::jlimit(0.0f, 1.0f, drv));
    }

    // A chord at `onset` in the block, held `gateSamples` (0: until the next chord) and then released.
    void trigger(float velocity, int onset, const ChordHit& hit, int gateSamples = 0) noexcept
    {
        restart = true; pendingVel = velocity; pendingOnset = juce::jmax(0, onset);
        pendingGate = juce::jmax(0, gateSamples); pendingHit = hit;
    }

    void reset() noexcept { active = false; restart = false; carry = 0.0f; releasing = false; gateLeft = 0; feHold = 0.0f; feAtRelease = 0.0f; relT = 0.0f; filter.reset(); }
    void resetFilterSmoothing() noexcept { filter.resetSmoothers(); }

    void render(juce::AudioBuffer<float>& buf, int n)
    {
        const int chs = buf.getNumChannels();
        if (! active && carry <= 1.0e-5f) { wave = waveWanted; waveFade = 1.0f; }
        else if (waveFade >= 1.0f && wave != waveWanted) { waveFrom = wave; wave = waveWanted; waveFade = 0.0f; }

        // Block-rate filter envelope (A/D/S/R): the cutoff rises to base + depth over the attack, falls to the sustain level over the
        // decay, and after the gate falls away over the release; a new chord restarts it.
        float fEnv = 0.0f;
        if (active || restart)
        {
            if (releasing && ! restart)
            {
                fEnv = feAtRelease * std::exp(-relT / fRelSamples);   // from where it was when the gate ended
                relT += (float) n;
            }
            else
            {
                const float envT = (restart ? 0.0f : t) + (float) n;   // read at the block's end, so a quick attack has opened by its first block
                fEnv = envT < fAtkSamples ? envT / fAtkSamples
                                          : fSustain + (1.0f - fSustain) * std::exp(-(envT - fAtkSamples) * filterEnvInv);
                feHold = fEnv;
            }
        }
        filter.setCutoff(juce::jlimit(20.0f, (float) sampleRate * 0.45f, baseCut + fEnv * envDepth * 6000.0f));

        for (int i = 0; i < n; ++i)
        {
            // Sample-accurate onset: the chord's notes are worked out here, at the step's own sample.
            if (restart && i >= pendingOnset)
            {
                restart = false;
                // A chord still sounding keeps its oscillators and fades out under the new one's attack (carry), instead of
                // dropping to zero with every phase reset: a click on each stab otherwise.
                if (active)
                {
                    oldPhase = phase; oldInc = inc; oldVoices = voices;
                    carry = lastGain;
                }
                const auto notes = voiceChord(keyRoot, keyScale, pendingHit);
                voices = notes.count;
                for (int v = 0; v < voices; ++v)
                {
                    inc[(size_t) v] = mu_audio::midiToFreq((float) notes.midi[(size_t) v]) / (float) sampleRate;
                    phase[(size_t) v] = 0.0f;
                }
                active = true; t = 0.0f; amp = 0.0f; vel = pendingVel; decayEnv.reset(1.0f);
                releasing = false; relGain = 1.0f; gateLeft = pendingGate; relT = 0.0f; feAtRelease = 0.0f;
            }

            if (waveFade < 1.0f) waveFade = juce::jmin(1.0f, waveFade + waveStep);
            float s = 0.0f;
            if (active)
            {
                // Amp envelope: linear attack to 1, exponential decay to the sustain floor, then the release after the gate.
                if (t < attackSamples()) amp = t * atkInv;
                else                     amp = sustain + (1.0f - sustain) * decayEnv.next();
                if (gateLeft > 0 && --gateLeft == 0) releasing = true;
                if (releasing) relGain *= relMul;
                if (releasing && relT == 0.0f && feAtRelease == 0.0f) feAtRelease = feHold;   // the filter envelope releases from here

                float sum = 0.0f;
                for (int v = 0; v < voices; ++v)
                {
                    sum += osc(phase[(size_t) v], inc[(size_t) v]);
                    phase[(size_t) v] += inc[(size_t) v];
                    if (phase[(size_t) v] >= 1.0f) phase[(size_t) v] -= 1.0f;
                }
                lastGain = (0.55f / std::sqrt((float) juce::jmax(1, voices))) * amp * vel * relGain;
                s = sum * lastGain;

                t += 1.0f;
                if (releasing && relGain < 1.0e-4f) active = false;
            }
            if (carry > 1.0e-5f)
            {
                float old = 0.0f;
                for (int v = 0; v < oldVoices; ++v)
                {
                    old += osc(oldPhase[(size_t) v], oldInc[(size_t) v]);
                    oldPhase[(size_t) v] += oldInc[(size_t) v];
                    if (oldPhase[(size_t) v] >= 1.0f) oldPhase[(size_t) v] -= 1.0f;
                }
                s += old * carry;
                carry *= carryMul;
            }
            for (int c = 0; c < chs; ++c) buf.addSample(c, i, s);
        }

        filter.process(buf, n, chs);   // the drive and the low-pass shape the chord
    }

private:
    float attackSamples() const noexcept { return 1.0f / juce::jmax(1.0e-6f, atkInv); }

    // The wave in use; a change of wave crossfades from the last one over 5 ms.
    float osc(float x, float dt) const noexcept
    {
        const float now = shape(wave, x, dt);
        return waveFade >= 1.0f ? now : shape(waveFrom, x, dt) * (1.0f - waveFade) + now * waveFade;
    }

    static float shape(int wave, float x, float dt) noexcept
    {
        if (wave == Saw) return 2.0f * x - 1.0f - polyBlep(x, dt);
        const float width = wave == Pulse ? 0.25f : 0.5f;
        float y = x < width ? 1.0f : -1.0f;
        y += polyBlep(x, dt);
        float x2 = x - width; if (x2 < 0.0f) x2 += 1.0f;
        return y - polyBlep(x2, dt) - (2.0f * width - 1.0f);   // centred: a narrow pulse sits off zero, and that offset thumps with the envelope
    }

    MultiModeFilter filter;
    double sampleRate = 44100.0;
    int    wave = Saw, waveWanted = Saw, waveFrom = Saw;
    float  waveFade = 1.0f, waveStep = 0.01f;   // 1: settled on `wave`
    int    keyRoot = 0, keyScale = mu_audio::kNumScales - 1;
    float  fAtkSamples = 1.0f, fSustain = 0.0f, fRelSamples = 11025.0f, feHold = 0.0f, feAtRelease = 0.0f, relT = 0.0f;   // the filter envelope's A / S / R and where it stands
    float  baseCut = 900.0f, envDepth = 0.5f, filterEnvInv = 0.0005f, atkInv = 0.1f, sustain = 0.6f, relMul = 0.999f;
    mu_core::ExpDecay decayEnv;
    std::array<float, 6> phase {}, inc {};
    int    voices = 0;
    std::array<float, 6> oldPhase {}, oldInc {};   // the previous chord's oscillators while its carry fades out
    int    oldVoices = 0;
    float  carry = 0.0f, lastGain = 0.0f, carryMul = 0.99f;   // the previous chord's gain at a retrigger, fading out
    float  t = 0.0f, amp = 0.0f, vel = 1.0f, pendingVel = 1.0f, relGain = 1.0f;
    int    pendingOnset = 0, pendingGate = 0, gateLeft = 0;
    ChordHit pendingHit;
    bool   active = false, restart = false, releasing = false;
};

} // namespace mu_on
