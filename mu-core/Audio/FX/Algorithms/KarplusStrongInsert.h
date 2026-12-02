#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include "Audio/AudioFilters.h"
#include "Audio/SoftLimit.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <vector>
#include <cmath>

// Karplus-Strong physical-modelling plucked-string synthesis.
//
// Classic K-S loop: a short delay line + one-pole low-pass in the feedback
// path. Each input sample excites the delay line; the loop self-sustains
// based on the feedback gain, with the low-pass progressively damping high
// frequencies for the characteristic decaying-pluck tone.
//
// Controls (insertAlgo = 11) — the four generic insert slots (see InsertSlotConfig.h row 11):
//   Slot 0  Note     (0..11): chromatic semitone index C, C#, D, … B (kNoteNames).
//                            UI shows the note name.
//   Slot 1  Octave   (0..3):  octave offset. Octave 0 + Note C = SPN C1 = 32.7 Hz, the
//                            bottom of the range — useful for sub-bass plucks.
//   Slot 2  Feedback (0..100%): mapped via the cubic curve 1-(1-x)³ to loop gain 0..0.9999.
//                            0% = passthrough; 25% ≈ 125ms pluck; 50% ≈ 500ms;
//                            75% ≈ 4s sustain; 100% = near-infinite sustain.
//   Slot 3  LPF      (20..20k Hz): LP cutoff inside the feedback loop. Lower = darker /
//                            faster damping; higher = brighter / longer ring. At 20 kHz
//                            the LP is effectively bypassed (no damping).
//
// Pitch math: target_freq = 32.7 Hz * 2 ^ ((note + 12*oct) / 12)
//   where `note` is the chromatic 0..11 index directly (NOT a diatonic lookup).
//   So Octave 0 + Note C  = 32.7 Hz  (SPN C1)
//      Octave 1 + Note C  = 65.4 Hz  (SPN C2)
//      Octave 3 + Note B  = 493.9 Hz (SPN B4)
//
// Click-free pitch changes: the target frequency is wrapped in a
// SmoothedValue with ~15 ms ramp time. Combined with linear-interpolated
// fractional delay reads, modulating or knob-dragging through note/octave
// values turns into a fast smooth slide rather than a phase discontinuity.
// The slide is short enough to feel like a clean note change.
class KarplusStrongInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int /*blockSize*/) override
    {
        currentSampleRate = sampleRate;
        // Delay buffer sized for the new lowest pitch (Octave 0 + Note C
        // = SPN C1 = 32.7 Hz). At 48 kHz that's ~1468 samples; allocate 2048
        // so a sample-rate change up to ~67 kHz still fits without realloc.
        const int maxDelay = static_cast<int>(sampleRate / kLowestFreq) + 16;
        for (int ch = 0; ch < 2; ++ch)
        {
            delayBuf[ch].assign((size_t) juce::jmax(maxDelay, 2048), 0.0f);
            writePos[ch] = 0;
            lpState[ch] = 0.0f;
        }
        smoothedDelay.reset(sampleRate, 0.015);   // 15 ms ramp
        smoothedGain.reset(sampleRate, 0.010);    // 10 ms ramp — eliminates knob crackle
        dcCoeff = 1.0f - (float) (2.0 * juce::MathConstants<double>::pi * 15.0 / sampleRate);
        reset();
    }

    void reset() override
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            std::fill(delayBuf[ch].begin(), delayBuf[ch].end(), 0.0f);
            writePos[ch] = 0;
            lpState[ch] = 0.0f;
            dcIn[ch] = dcOut[ch] = 0.0f;
        }
        // The first block after a reset starts at its note and feedback (a ramp from a default glided in from 110 Hz).
        primed = false;
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& /*grOut*/) override
    {
        // Slot 0 = Note 0..11 (int step), Slot 1 = Octave 0..3 (int step),
        // Slot 2 = Feedback 0..100 %, Slot 3 = LPF 20..20000 Hz (log).
        const int   noteIndex = juce::jlimit(0, 11, (int) std::round(insertSlot(p, 0)));
        const int   octave  = juce::jlimit(0, 3,  (int) std::round(insertSlot(p, 1)));
        const float fbKnob  = juce::jlimit(0.0f, 1.0f, insertSlot(p, 2) / 100.0f);
        // Cubic curve: loopGain = 1 - (1 - fbKnob)^3, capped at 0.9999.
        // Decay time scales as 1/log(loopGain), so a linear knob would compress
        // almost all audible range into the top 20 %. The cubic curve spreads it:
        //   0 %  → gain 0.000 → passthrough (no resonance)
        //  25 %  → gain 0.578 → ~125 ms decay  (short pluck)
        //  50 %  → gain 0.875 → ~500 ms decay  (clear pluck)
        //  75 %  → gain 0.984 → ~4 s decay     (long sustain)
        // 100 %  → gain 0.9999 → near-infinite sustain
        if (delayBuf[0].empty() || currentSampleRate <= 0.0) return;   // not prepared
        const float inv      = 1.0f - fbKnob;
        const float loopGain = juce::jmin(0.9999f, 1.0f - inv * inv * inv);

        // Pitch: SPN-anchored at C=32.7 Hz for Octave 0 (= SPN C1). `noteIndex` is the
        // chromatic 0..11 semitone index, used directly (C=0, C#=1, … B=11).
        const float semitones = static_cast<float>(noteIndex + 12 * octave);
        const float targetFreq = kLowestFreq * std::pow(2.0f, semitones / 12.0f);

        // LP cutoff in the feedback path — user-controlled via insertTone
        // (range 20 Hz – 20 kHz). Lower cutoffs damp high frequencies faster
        // (darker / quicker decay); higher cutoffs let high partials through
        // (brighter / longer ring). At 20 kHz the LP is effectively bypassed,
        // letting the loop gain alone determine the decay envelope.
        const float lpCutoff = juce::jlimit(20.0f, 20000.0f, insertSlot(p, 3));
        const float lpAlpha  = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi
                                                * lpCutoff / (float) currentSampleRate);

        // The loop's one-pole LP delays the signal, so the delay line is shortened by its phase delay at the
        // target pitch or the string plays flat (up to a fifth with a dark LPF). H(z) = a / (1 - c z^-1), c = 1 - a:
        // phase delay = atan2(c sin w, 1 - c cos w) / w samples at w = 2 pi f / sr. Taken once per block at the
        // target pitch, and the whole delay length (pitch and compensation) is what glides, so moving the LPF does not
        // step the read point once a block.
        const float lpC          = 1.0f - lpAlpha;
        const float pitchOmega   = 2.0f * juce::MathConstants<float>::pi * juce::jmax(20.0f, targetFreq)
                                   / (float) currentSampleRate;
        const float lpPhaseDelay = std::atan2(lpC * std::sin(pitchOmega), 1.0f - lpC * std::cos(pitchOmega)) / pitchOmega;
        const float targetDelay  = juce::jmax(2.0f, (float) currentSampleRate / juce::jmax(20.0f, targetFreq) - lpPhaseDelay);
        setSmoothed(smoothedDelay, targetDelay, primed);
        setSmoothed(smoothedGain,  loopGain,    primed);
        primed = true;

        // Karplus has no dedicated Output slot — pass through unity.
        const float outGain  = 1.0f;
        const int nChClamped = juce::jmin(nCh, 2);
        // Sample-major: the smoothed pitch and gain advance once per sample and both channels use them, so the
        // right channel's delay length and loop gain ramp with the left (channel-major looping left the right
        // one stepping per block).
        auto chans = buf.getArrayOfWritePointers();
        for (int i = 0; i < ns; ++i)
        {
            const float delayLen = smoothedDelay.getNextValue();

            // Per-sample smoothed gain. Eliminates crackle when the feedback knob moves.
            const float curGain = smoothedGain.getNextValue();

            for (int ch = 0; ch < nChClamped; ++ch)
            {
                auto&     buffer  = delayBuf[ch];
                int&      wPos    = writePos[ch];
                float&    lp      = lpState[ch];
                const int bufSize = static_cast<int>(buffer.size());

                // Linear-interpolated read tap (D samples behind write pos).
                const float readF = static_cast<float>(wPos) - delayLen;
                const int   r0    = ((static_cast<int>(std::floor(readF)) % bufSize) + bufSize) % bufSize;
                const int   r1    = (r0 + 1) % bufSize;
                const float frac  = readF - std::floor(readF);
                const float delayed = buffer[r0] + frac * (buffer[r1] - buffer[r0]);

                // One-pole LP on the feedback signal (the "string damping"
                // that gives K-S its decaying-pluck timbre).
                lp += lpAlpha * (delayed - lp);

                // Input excitation + filtered feedback. Output IS the loop signal so the user hears the resonant
                // body. The soft limiter bounds the resonant part to +/-1: a sustained note on a harmonic of the
                // pitch would otherwise resonate up to 1 / (1 - gain), about +36 dB at 75 % feedback and +80 dB at
                // 100 %. Only the feedback is limited, so 0 % feedback stays an exact passthrough. (No DC blocker
                // in the loop: its phase lead at the lowest notes would detune the string.)
                // The excitation entering the loop is high-passed at 15 Hz (outside the loop, so the tuning is untouched): DC in
                // the input would otherwise integrate to a full-scale offset at high feedback.
                const float in  = chans[ch][i];
                const float exc = in - dcIn[ch] + dcCoeff * dcOut[ch];
                dcIn[ch] = in;  dcOut[ch] = exc;
                const float ring = mu_dsp::softLimit(curGain * lp);
                buffer[wPos]    = exc + ring;
                chans[ch][i]    = (in + ring) * outGain;
                wPos = (wPos + 1) % bufSize;
            }
        }
    }

private:
    // Lowest target frequency: SPN C1 = 32.7 Hz (Octave 0 + Note C).
    static constexpr float kLowestFreq = 32.7f;

    double             currentSampleRate = 44100.0;
    std::vector<float> delayBuf[2];
    int                writePos[2] = { 0, 0 };
    float              lpState [2] = { 0.0f, 0.0f };

    // Shared across channels — stereo content has the same target pitch/gain.
    // Sample-accurate ramp (one tick per output sample on ch 0; ch 1 reads
    // the current value — inaudible asymmetry).
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedDelay;   // the loop's length in samples
    float dcCoeff = 1.0f, dcIn[2] = {}, dcOut[2] = {};
    bool  primed = false;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedGain;
};
