#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include "Audio/Filters/FilterAlgorithmBase.h"
#include "Audio/TptSvf.h"

#include <array>
#include <memory>

// Reusable multi-mode filter wrapping 16 distinct algorithms. Designed to
// drop into any plugin needing a flexible filter slot. Owns all DSP state
// and scratch buffers; the caller only needs to supply sample rate, block
// size, channel count, and per-block params.
//
// Filter type codes (kept identical to the legacy VoiceEngine int codes so
// the APVTS choice parameter does not need remapping):
//   0  LP12       (SVF lowpass)
//   1  HP12       (SVF highpass)
//   2  BP12       (SVF bandpass)
//   3  Notch12    (SVF bandpass, dry − BP)
//   4  LP24       (zero-delay-feedback ladder, low-pass)
//   5  HP24       (zero-delay-feedback ladder, high-pass)
//   6  BP24       (zero-delay-feedback ladder, band-pass)
//   7  LP6        (trapezoidal one-pole low-pass)
//   8  Comb+      (feedback comb, positive feedback — peaks at f0, 2f0, 3f0…)
//   9  AP12       (state-variable all-pass)
//  10  Notch24    (two Notch12 stages)
//  11  HP6        (trapezoidal one-pole high-pass)
//  12  Peak       (state-variable bell, +12 dB)
//  13  LowShelf   (state-variable low shelf, +12 dB)
//  14  HighShelf  (state-variable high shelf, +12 dB)
//  15  Comb-      (feedback comb, negative feedback — peaks at f0/2, 3f0/2, 5f0/2…)
//
// Implementation: a single switch in MultiModeFilter.cpp was refactored into
// per-algorithm classes under mu-core/Audio/Filters/. MultiModeFilter is now a
// thin orchestrator that pre-allocates one instance of each algorithm and
// dispatches via a fixed-index table. Each algorithm owns its own DSP state.
// Public API is unchanged so call sites (VoiceEngine, SynthVoice, etc.) need
// no edits.
//
// Clean under modulation: a cutoff or resonance that moved since the last call glides there across the call in kStep-sample
// steps (geometric in Hz), whatever the caller's block size; a type change crossfades from the old algorithm to the new
// over kFadeSamples; drive and low cut blend in and out over a few milliseconds; a non-finite output resets the filter instead of leaving it silent.
class MultiModeFilter
{
public:
    static constexpr int MaxChannels   = 2;
    static constexpr int kNumFilterAlgos = 16;

    MultiModeFilter();

    void prepare(double sampleRate, int blockSize, int numChannels);
    void reset();
    // Drive and low-cut smoothers back to their prepared state (0, no ramp), for a filter that moves to a new owner (a voice slot reused after an
    // add / remove / reset). Separate from reset(), which a product also calls on transport stop and
    // which keeps the current targets. Allocation-free.
    void resetSmoothers() noexcept;

    // Set filter type by integer code (matches APVTS values 0..15).
    void setType(int typeCode) noexcept     { typeCodeValue = juce::jlimit(0, kNumFilterAlgos - 1, typeCode); }
    void setCutoff(float hz) noexcept       { cutoffHz = hz; }
    void setResonance(float r) noexcept     { resonance = r; }
    // Pre-filter valve saturation depth (0 = bypass, 1 = full warmth).
    void setDrive(float d) noexcept
    {
        const float drive = juce::jlimit(0.0f, 1.0f, d);
        smoothedDrive.setTargetValue(drive);
        driveBlend.setTargetValue(drive > 0.001f ? 1.0f : 0.0f);
    }
    // Post-filter 4-pole Butterworth high-pass cutoff in Hz (0 = bypass).
    void setLowCut(float hz) noexcept
    {
        const bool on = hz > 0.5f;
        lowCutBlend.setTargetValue(on ? 1.0f : 0.0f);
        if (! on) return;   // fading out, it stays at the cutoff it had
        if (lowCutBlend.getCurrentValue() <= 0.0f) smoothedLowCutHz.setCurrentAndTargetValue(hz);
        else                                       smoothedLowCutHz.setTargetValue(hz);
    }
    // The shortest time a cutoff move may take (0: the length of the call it arrives in). For a caller whose blocks can be
    // much shorter than 5 ms and whose cutoff may jump.
    void setMinCutoffGlide(double seconds) noexcept { minCutoffGlide = seconds; }

    // Apply the configured filter in-place to the buffer (first numChannels
    // channels, numSamples samples). Allocation-free.
    void process(juce::AudioBuffer<float>& buffer, int numSamples, int numChannels);

private:
    double currentSampleRate = 44100.0;
    int    typeCodeValue = 0;
    int    lastIdx       = -1;   // audio thread: the algorithm that ran last block
    float  cutoffHz      = 1000.0f;
    float  resonance     = 0.1f;

    static constexpr int kStep = 32;           // samples between cutoff / resonance updates inside a call
    float  curCutoffHz   = 1000.0f;            // the cutoff and resonance the last call ended at
    float  curResonance  = 0.1f;
    float  aimCutoffHz   = 1000.0f;            // where the glides in progress end, and the samples left to get there
    float  aimResonance  = 0.1f;
    int    cutoffLeft    = 0, resonanceLeft = 0;
    double minCutoffGlide = 0.0;
    bool   primed        = false;              // false: the next call starts at its values (no glide from stale ones)

    // The type-change crossfade: the old algorithm keeps running on a copy of the input while it fades out.
    int    fadeFromIdx   = -1;
    int    fadeLeft      = 0;
    int    fadeSamples   = 256;                // about 5 ms, set from the sample rate in prepare()
    juce::AudioBuffer<float> fadeScratch;      // MaxChannels x kStep

    void processStep(juce::AudioBuffer<float>& buffer, int start, int n, int nCh, float cut, float res);

    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedDrive;
    // The drive stage's previous pre-gained input per channel (its anti-aliasing averages over the step from it), and whether
    // the stage ran last block (a stage switching on starts its average from the block's first sample).
    double driveYPrev[MaxChannels] = {};
    bool   driveWasOn = false;
    // How much of the curve is in the sound: the curve bends the signal even at drive 0, so switching it is a crossfade.
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> driveBlend;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedLowCutHz;
    mu_core::TptSvf lowCut[2];   // two Butterworth high-pass sections (Q 0.541 and 1.307): 24 dB/oct, flat passband
    float lowCutHzNow = 0.0f;
    bool  lowCutOn    = false;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> lowCutBlend;   // filtered against dry: 0 = bypassed

    std::array<std::unique_ptr<FilterAlgorithmBase>, kNumFilterAlgos> algorithms;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MultiModeFilter)
};
