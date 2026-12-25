#include "SamplePlayer.h"

#include <algorithm>

// The last samples of a file fade out, so one that does not end at zero stops without a step.
static constexpr int kEndFadeSamples = 64;

void SamplePlayer::trigger(int fadeInSamples, int fadeOutSamples)
{
    // store fade-in length before flipping `triggered`. The audio thread
    // consumes both in process() — exchange on triggered acts as the release
    // barrier that publishes pendingFadeInSamples.
    pendingFadeInSamples.store(fadeInSamples, std::memory_order_relaxed);
    pendingFadeOutSamples.store(fadeOutSamples, std::memory_order_relaxed);
    triggered.store(true, std::memory_order_release);
}

// A NaN, zero or negative ratio would stall or run backwards; NaN fails the > test so it maps to the floor.
static double safeRatio(double r) noexcept
{
    return (r > 1.0e-3) ? std::min(r, 64.0) : 1.0e-3;
}

void SamplePlayer::skip(const double* ratios, int numSamples) noexcept
{
    // A pending trigger stays pending: the new hit starts at its sample 0 (with its fade-in) in the next rendered
    // block, rather than losing its attack to a block that could not read the sample.
    if (playPos < 0.0 || ratios == nullptr)
        return;

    // The same per-sample advance as process(), with nothing read or written.
    for (int s = 0; s < numSamples; ++s)
        playPos += safeRatio(ratios[s]);
    tailRemaining = std::max(0, tailRemaining - numSamples);
    fadeInRemaining = std::max(0, fadeInRemaining - numSamples);
}

bool SamplePlayer::isActive() const
{
    return playPos >= 0.0 || triggered.load();
}

// One interpolated sample at `pos` (inside the file), with the fade at the file's end.
static float readSample(const juce::AudioBuffer<float>& source, int channel, double pos) noexcept
{
    const int   len  = source.getNumSamples();
    const int   i0   = static_cast<int>(pos);
    const int   i1   = std::min(i0 + 1, len - 1);
    const float frac = static_cast<float>(pos - i0);
    const float smp  = source.getSample(channel, i0) * (1.0f - frac) + source.getSample(channel, i1) * frac;
    const double left = static_cast<double>(len) - pos;
    return len > 4 * kEndFadeSamples && left < kEndFadeSamples ? smp * static_cast<float>(left / kEndFadeSamples) : smp;
}

void SamplePlayer::stopWithFade(int fadeSamples) noexcept
{
    if (playPos >= 0.0 && fadeSamples > 0)
    {
        tailPos = playPos;
        tailRemaining = tailTotal = fadeSamples;
    }
    playPos = -1.0;
}

void SamplePlayer::processTail(const juce::AudioBuffer<float>& source, const double* ratios, double ratioScale,
                               juce::AudioBuffer<float>& output, int numSamples) noexcept
{
    const int srcChan = source.getNumChannels(), outChan = output.getNumChannels();
    if (ratios == nullptr || srcChan == 0) { tailRemaining = 0; return; }
    for (int s = 0; s < numSamples && tailRemaining > 0; ++s, --tailRemaining)
    {
        if (tailPos >= static_cast<double>(source.getNumSamples())) { tailRemaining = 0; return; }
        const float x    = static_cast<float>(tailRemaining) / static_cast<float>(tailTotal);
        const float gain = x * x * (3.0f - 2.0f * x);   // no corner at either end
        for (int ch = 0; ch < outChan; ++ch)
            output.addSample(ch, s, readSample(source, ch % srcChan, tailPos) * gain);
        tailPos += safeRatio(ratios[s] * ratioScale);
    }
}

void SamplePlayer::process(const juce::AudioBuffer<float>& source,
                           const double*                    ratios,
                           juce::AudioBuffer<float>&        output,
                           int                              numSamples)
{
    if (triggered.exchange(false, std::memory_order_acquire))
    {
        stopWithFade(pendingFadeOutSamples.load(std::memory_order_relaxed));
        playPos = 0.0;
        // latch the pending fade-in length into audio-thread-only state.
        // Reset both `remaining` and `total` so each new trigger starts at the
        // beginning of the ramp; a tied retrigger arriving mid-fade gets the
        // fresh fade length without inheriting the previous one's progress.
        fadeInTotal     = pendingFadeInSamples.load(std::memory_order_relaxed);
        fadeInRemaining = fadeInTotal;
    }

    if (playPos < 0.0 || ratios == nullptr)
        return;

    const int srcLen  = source.getNumSamples();
    const int srcChan = source.getNumChannels();
    const int outChan = output.getNumChannels();

    for (int s = 0; s < numSamples; ++s)
    {
        if (playPos >= static_cast<double>(srcLen))
        {
            playPos = -1.0;
            break;
        }

        // linear fade-in ramp. When fadeInRemaining == 0 the multiplier
        // is 1.0 (no-op for the common, untied trigger path).
        float fadeGain = 1.0f;
        if (fadeInRemaining > 0)
        {
            fadeGain = 1.0f - (float)fadeInRemaining / (float)fadeInTotal;
            --fadeInRemaining;
        }

        for (int ch = 0; ch < outChan; ++ch)
            output.addSample(ch, s, readSample(source, ch % srcChan, playPos) * fadeGain);

        playPos += safeRatio(ratios[s]);
    }
}
