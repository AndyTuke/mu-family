#include "MultiModeFilter.h"
#include <cmath>

#include "Audio/Filters/Lp12Filter.h"
#include "Audio/Filters/Hp12Filter.h"
#include "Audio/Filters/Bp12Filter.h"
#include "Audio/Filters/Notch12Filter.h"
#include "Audio/Filters/Lp24Filter.h"
#include "Audio/Filters/Hp24Filter.h"
#include "Audio/Filters/Bp24Filter.h"
#include "Audio/Filters/Lp6Filter.h"
#include "Audio/Filters/CombPlusFilter.h"
#include "Audio/Filters/Ap12Filter.h"
#include "Audio/Filters/Notch24Filter.h"
#include "Audio/Filters/Hp6Filter.h"
#include "Audio/Filters/PeakFilter.h"
#include "Audio/Filters/LowShelfFilter.h"
#include "Audio/Filters/HighShelfFilter.h"
#include "Audio/Filters/CombMinusFilter.h"

MultiModeFilter::MultiModeFilter()
{
    // pre-allocate every algorithm. Index = filter type code (matches the
    // dropdown order: see the table in MultiModeFilter.h). Each algorithm owns
    // its own DSP state; switching `typeCodeValue` between blocks just changes
    // which one process() dispatches to.
    algorithms[0]  = std::make_unique<Lp12Filter>();
    algorithms[1]  = std::make_unique<Hp12Filter>();
    algorithms[2]  = std::make_unique<Bp12Filter>();
    algorithms[3]  = std::make_unique<Notch12Filter>();
    algorithms[4]  = std::make_unique<Lp24Filter>();
    algorithms[5]  = std::make_unique<Hp24Filter>();
    algorithms[6]  = std::make_unique<Bp24Filter>();
    algorithms[7]  = std::make_unique<Lp6Filter>();
    algorithms[8]  = std::make_unique<CombPlusFilter>();
    algorithms[9]  = std::make_unique<Ap12Filter>();
    algorithms[10] = std::make_unique<Notch24Filter>();
    algorithms[11] = std::make_unique<Hp6Filter>();
    algorithms[12] = std::make_unique<PeakFilter>();
    algorithms[13] = std::make_unique<LowShelfFilter>();
    algorithms[14] = std::make_unique<HighShelfFilter>();
    algorithms[15] = std::make_unique<CombMinusFilter>();
}

void MultiModeFilter::prepare(double sampleRate, int blockSize, int numChannels)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;

    for (auto& a : algorithms)
        if (a) a->prepare(sampleRate, blockSize, numChannels);

    for (auto& lc : lowCut) lc.setTap(mu_core::TptSvf::Tap::highpass);
    fadeSamples = juce::jmax(16, (int) std::lround(0.005 * currentSampleRate));
    fadeScratch.setSize(MaxChannels, kStep, false, true, false);

    smoothedDrive.reset(sampleRate, 0.01);
    smoothedDrive.setCurrentAndTargetValue(0.0f);
    driveBlend.reset(sampleRate, 0.01);
    driveBlend.setCurrentAndTargetValue(0.0f);
    smoothedLowCutHz.reset(sampleRate, 0.015);
    smoothedLowCutHz.setCurrentAndTargetValue(0.0f);
    lowCutBlend.reset(sampleRate, 0.01);
    lowCutBlend.setCurrentAndTargetValue(0.0f);
    reset();
}

void MultiModeFilter::reset()
{
    for (auto& a : algorithms)
        if (a) a->reset();
    for (auto& lc : lowCut) lc.reset();
    lowCutOn   = false;
    driveWasOn = false;
    fadeLeft   = 0;
    primed     = false;
}

namespace
{
    // The valve curve: tanh above zero, x / (1 - x) below (slightly harder, so even harmonics).
    inline float valve(float y) noexcept { return y >= 0.0f ? std::tanh(y) : y / (1.0f - y); }

    // Antiderivative of the curve's nonlinear part, valve(y) - y: log cosh y - y^2/2 above zero (in the form that cannot
    // overflow), -y - ln(1 - y) - y^2/2 below. Double, so the y^2/2 terms do not swamp the difference.
    inline double valveResidualIntegral(double y) noexcept
    {
        const double f = y >= 0.0 ? (y > 12.0 ? y - 0.69314718055994531 : std::log(std::cosh(y))) : -y - std::log(1.0 - y);
        return f - 0.5 * y * y;
    }
}

void MultiModeFilter::resetSmoothers() noexcept
{
    smoothedDrive.setCurrentAndTargetValue(0.0f);
    driveBlend.setCurrentAndTargetValue(0.0f);
    smoothedLowCutHz.setCurrentAndTargetValue(0.0f);
    lowCutBlend.setCurrentAndTargetValue(0.0f);
    for (auto& lc : lowCut) lc.reset();
    lowCutOn = false;
    primed   = false;
}

void MultiModeFilter::process(juce::AudioBuffer<float>& buffer,
                              int numSamples, int numChannels)
{
    const int nCh = juce::jmin(numChannels, MaxChannels, buffer.getNumChannels());
    const int ns  = juce::jmin(numSamples, buffer.getNumSamples());
    if (ns <= 0 || nCh <= 0) return;

    // Pre-filter valve saturation: asymmetric tanh/algebraic soft-clip adds
    // even harmonics (warmth). Bypassed when drive is zero and faded out.
    if (driveBlend.getCurrentValue() > 0.0f || driveBlend.isSmoothing())
    {
        float* chData[MaxChannels] = {};
        for (int ch = 0; ch < nCh; ++ch)
            chData[ch] = buffer.getWritePointer(ch);

        // First-order ADAA (Parker et al. 2016) on the curve's nonlinear part only: the output is the pre-gained input plus that
        // part averaged over the step from the previous sample. The linear part needs none (it cannot alias), and has no
        // half-sample shift.
        const bool fresh = ! driveWasOn;
        driveWasOn = true;
        for (int i = 0; i < ns; ++i)
        {
            const float drv     = smoothedDrive.getNextValue();
            const float bend    = driveBlend.getNextValue();
            // Squared drive curve: same 1×..6× pre-gain endpoints (drv=1 → 6×) but a
            // gradual onset, so the lower half of the knob adds far less saturation
            // (drv=0.5 → 2.25× rather than 3.5×) — drive no longer "kicks in" early.
            const float preGain = 1.0f + drv * drv * 5.0f;
            // Square-root makeup (not full 1/preGain): saturated peaks hold their
            // level and quiet passages get boosted by the residual gain → fatter,
            // not thinner. Full inverse compensation collapsed level past ~30%.
            const float invGain = 1.0f / std::sqrt(preGain);
            for (int ch = 0; ch < nCh; ++ch)
            {
                const float y = chData[ch][i] * preGain;
                if (! std::isfinite(y)) { chData[ch][i] = valve(y) * invGain; driveYPrev[ch] = 0.0; continue; }
                if (fresh && i == 0) driveYPrev[ch] = (double) y;
                const double dy = (double) y - driveYPrev[ch];
                float residual;
                if (std::abs(dy) < 1.0e-4)
                {
                    const float mid = (float) (0.5 * ((double) y + driveYPrev[ch]));
                    residual = valve(mid) - mid;
                }
                else
                    residual = (float) ((valveResidualIntegral((double) y) - valveResidualIntegral(driveYPrev[ch])) / dy);
                driveYPrev[ch] = (double) y;
                chData[ch][i] = (y + residual * bend) * invGain;
            }
        }
    }
    else
        driveWasOn = false;

    // Clamp cutoff against the real Nyquist before any algorithm sees it. The
    // APVTS ceiling is 20 kHz, which exceeds Nyquist at sample rates ≤ 40 kHz —
    // the SVF/Ladder would assert (debug) or go unstable (release) above fs/2.
    const float maxCut    = 0.45f * (float) currentSampleRate;
    const float targetCut = std::isfinite(cutoffHz) ? juce::jlimit(20.0f, maxCut, cutoffHz) : 1000.0f;
    const float targetRes = std::isfinite(resonance) ? juce::jlimit(0.0f, 1.0f, resonance) : 0.0f;

    // A type change starts the new algorithm clean (an idle one keeps the state it was left with, a ringing comb at 0.99)
    // and fades the old one out, so the switch is not a step.
    const int idx = juce::jlimit(0, kNumFilterAlgos - 1, typeCodeValue);
    if (idx != lastIdx)
    {
        if (lastIdx >= 0 && primed) { fadeFromIdx = lastIdx; fadeLeft = fadeSamples; }
        if (auto* a = algorithms[(size_t) idx].get()) a->reset();
    }
    lastIdx = idx;
    if (! primed)
    {
        curCutoffHz = aimCutoffHz = targetCut;
        curResonance = aimResonance = targetRes;
        cutoffLeft = resonanceLeft = 0;
        primed = true;
    }
    if (aimCutoffHz != targetCut) { aimCutoffHz = targetCut; cutoffLeft = juce::jmax(ns, (int) (minCutoffGlide * currentSampleRate)); }
    if (aimResonance != targetRes) { aimResonance = targetRes; resonanceLeft = juce::jmax(ns, fadeSamples); }

    // The main filter and the low cut in kStep pieces, the cutoff gliding geometrically and the resonance linearly
    // from where they are to their new values (each piece takes the value at its end).
    for (int start = 0; start < ns; start += kStep)
    {
        const int   n = juce::jmin(kStep, ns - start);
        if (cutoffLeft > n) { curCutoffHz *= std::pow(targetCut / curCutoffHz, (float) n / (float) cutoffLeft); cutoffLeft -= n; }
        else                { curCutoffHz = targetCut; cutoffLeft = 0; }
        if (resonanceLeft > n) { curResonance += (targetRes - curResonance) * (float) n / (float) resonanceLeft; resonanceLeft -= n; }
        else                   { curResonance = targetRes; resonanceLeft = 0; }
        processStep(buffer, start, n, nCh, curCutoffHz, curResonance);
    }

    // A NaN or Inf anywhere in the block (a sum of the samples is non-finite if any is) would reach the mixer, or stay in a
    // filter's state and keep it silent: reset everything and drop the block. One add per sample.
    float sum = 0.0f;
    for (int ch = 0; ch < nCh; ++ch)
    {
        const float* d = buffer.getReadPointer(ch);
        for (int i = 0; i < ns; ++i) sum += d[i] * 0.0f;   // 0 x finite is 0; 0 x NaN or Inf is NaN, and a loud block cannot overflow
    }
    if (! std::isfinite(sum))
    {
        reset();
        driveYPrev[0] = driveYPrev[1] = 0.0;
        for (int c = 0; c < nCh; ++c) buffer.clear(c, 0, ns);
    }
}

void MultiModeFilter::processStep(juce::AudioBuffer<float>& buffer, int start, int n, int nCh, float cut, float res)
{
    juce::AudioBuffer<float> piece(buffer.getArrayOfWritePointers(), nCh, start, n);   // a view: no allocation
    auto* algo = algorithms[(size_t) lastIdx].get();

    if (fadeLeft > 0 && fadeFromIdx >= 0 && algorithms[(size_t) fadeFromIdx] != nullptr)
    {
        // The old algorithm on a copy of the input, the new one in place, then a linear crossfade between them.
        for (int ch = 0; ch < nCh; ++ch) fadeScratch.copyFrom(ch, 0, buffer, ch, start, n);
        algorithms[(size_t) fadeFromIdx]->process(fadeScratch, n, nCh, cut, res);
        if (algo != nullptr) algo->process(piece, n, nCh, cut, res);
        const float inv = 1.0f / (float) fadeSamples;
        for (int ch = 0; ch < nCh; ++ch)
        {
            float* d = piece.getWritePointer(ch);
            const float* o = fadeScratch.getReadPointer(ch);
            for (int i = 0; i < n; ++i)
            {
                const float wNew = juce::jmin(1.0f, (float) (fadeSamples - fadeLeft + i + 1) * inv);
                d[i] = o[i] + (d[i] - o[i]) * wNew;
            }
        }
        fadeLeft = juce::jmax(0, fadeLeft - n);
        if (fadeLeft == 0) fadeFromIdx = -1;
    }
    else if (algo != nullptr)
        algo->process(piece, n, nCh, cut, res);

    // Post-filter 4-pole Butterworth high-pass (low cut), its cutoff smoothed per piece; bypassed at 0. Switching in, it
    // starts from a clean state (one left from long ago would be a step). In and out it crossfades with the unfiltered sound:
    // gliding the cutoff down to 0 instead would leave the filter holding an offset that vanishes in one step.
    const float loHz = smoothedLowCutHz.skip(n);
    if (lowCutBlend.getTargetValue() <= 0.0f && ! lowCutBlend.isSmoothing()) { lowCutOn = false; return; }
    if (! lowCutOn) { for (auto& lc : lowCut) lc.reset(); lowCutOn = true; lowCutHzNow = -1.0f; }
    const float hz = juce::jmin(loHz, 0.45f * (float) currentSampleRate);
    if (hz != lowCutHzNow)
    {
        const float g = (float) std::tan(juce::MathConstants<double>::pi * (double) hz / currentSampleRate);
        lowCut[0].setGK(g, 1.0f / 0.5411961f);   // 4th-order Butterworth: Q = 1 / (2 cos(pi/8)) and 1 / (2 cos(3 pi/8))
        lowCut[1].setGK(g, 1.0f / 1.3065630f);
        lowCutHzNow = hz;
    }
    const float mix0 = lowCutBlend.getCurrentValue();
    const float mixStep = (lowCutBlend.skip(n) - mix0) / (float) n;
    for (int ch = 0; ch < nCh; ++ch)
    {
        float* d = piece.getWritePointer(ch);
        for (int i = 0; i < n; ++i)
        {
            const float wet = lowCut[1].process(lowCut[0].process(d[i], ch), ch);
            d[i] = mix0 == 1.0f && mixStep == 0.0f ? wet : d[i] + (wet - d[i]) * (mix0 + mixStep * (float) (i + 1));
        }
    }
}
