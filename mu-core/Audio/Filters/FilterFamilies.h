#pragma once

#include "FilterAlgorithmBase.h"
#include "Audio/AudioFilters.h"
#include "Audio/TptSvf.h"
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <cmath>
#include <vector>

// The shared bodies of the filter algorithms that differ only in one setting. Each filter file
// names its type and says what it does; the processing lives here once.
//
// Coefficients follow the cutoff and resonance passed to each process() call at once, with no smoothing of their own:
// MultiModeFilter glides both across a block in short steps, and every structure here is a zero-delay-feedback
// (topology-preserving) one, which takes a coefficient step without a click.

// 12 dB/oct state-variable filter (JUCE StateVariableTPTFilter) of one response type.
template <juce::dsp::StateVariableTPTFilterType Type>
class SvfFilter12 : public FilterAlgorithmBase
{
public:
    void prepare(double sampleRate, int blockSize, int numChannels) override
    {
        const auto chans = static_cast<juce::uint32>(juce::jlimit(1, 2, numChannels));
        svf.prepare({ sampleRate, static_cast<juce::uint32>(blockSize), chans });
        svf.setType(Type);
    }
    void reset() override { svf.reset(); lastCutoffHz = -1.0f; lastResonance = -1.0f; }

    void process(juce::AudioBuffer<float>& buf, int numSamples, int numChannels,
                 float cutoffHz, float resonance) override
    {
        // Skip the coefficient recompute when cutoff/resonance are unchanged.
        if (cutoffHz != lastCutoffHz || resonance != lastResonance)
        {
            const float q = mu_filter::svfResonanceToQ(resonance);
            svf.setCutoffFrequency(cutoffHz);
            svf.setResonance(q);
            bandpassGain = 1.0f / q;
            lastCutoffHz = cutoffHz; lastResonance = resonance;
        }
        juce::dsp::AudioBlock<float> block(buf.getArrayOfWritePointers(),
                                           static_cast<size_t>(juce::jmin(numChannels, 2)), 0,
                                           static_cast<size_t>(numSamples));
        juce::dsp::ProcessContextReplacing<float> ctx(block);
        svf.process(ctx);

        // JUCE's SVF bandpass is not the RBJ 0 dB one: its centre gain is Q (see juce_StateVariableTPTFilter.h),
        // so a resonant setting would boost the band. Scale by 1/Q for a constant 0 dB band-pass.
        if constexpr (Type == juce::dsp::StateVariableTPTFilterType::bandpass)
            block.multiplyBy(bandpassGain);
    }

private:
    juce::dsp::StateVariableTPTFilter<float> svf;
    float bandpassGain = 1.0f;   // 1/Q, used by the bandpass type only
    float lastCutoffHz = -1.0f, lastResonance = -1.0f;
};

// 24 dB/oct Moog-style ladder: four one-pole stages with resonance fed back from the last, in the zero-delay-feedback form
// (Zavalishin, "The Art of VA Filter Design", ch. 5). The feedback loop is solved each sample rather than delayed by one,
// so the cutoff is exact up to the top of the range and resonance does not fall away at high cutoffs, as it did in the
// unit-delay ladder this replaces. The input and the fed-back signal pass through a soft saturator (tanh-like), for the
// ladder's character and so self-oscillation at full resonance settles at a steady level; the feedback is solved for the
// linear part and saturated from that estimate (the usual one-step approximation).
// Resonance 0..1 maps to a feedback gain k of 0.4..4 (4 is the self-oscillation point); the low-pass gets the usual
// partial passband compensation (input x (1 + k/2)), as before. Modes are mixes of the stage outputs.
enum class LadderMode { lowpass, highpass, bandpass };

template <LadderMode Mode>
class LadderFilter24 : public FilterAlgorithmBase
{
public:
    void prepare(double sampleRate, int /*blockSize*/, int /*numChannels*/) override
    {
        sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        reset();
    }
    void reset() override
    {
        for (auto& st : s) st.fill(0.0f);
        lastCutoffHz = lastResonance = -1.0f;
        primedGain = false;
    }

    void process(juce::AudioBuffer<float>& buf, int numSamples, int numChannels,
                 float cutoffHz, float resonance) override
    {
        // Coefficients only when the cutoff or resonance moved.
        if (cutoffHz != lastCutoffHz || resonance != lastResonance)
        {
            const double fc = juce::jlimit(1.0, 0.49 * sr, (double) cutoffHz);
            const float  g  = (float) std::tan(juce::MathConstants<double>::pi * fc / sr);
            G  = g / (1.0f + g);
            G2 = G * G;  G3 = G2 * G;  G4 = G3 * G;
            const float r = std::isfinite(resonance) ? juce::jlimit(0.0f, 1.0f, resonance) : 0.0f;
            k  = 4.0f * (0.1f + 0.9f * r);
            if constexpr (Mode == LadderMode::bandpass) k = juce::jmin(k, kMaxBandK);   // a usable band at full resonance
            inGain  = Mode == LadderMode::highpass ? 1.0f : 1.0f + 0.5f * k;
            outGainTarget = outputGain();
            lastCutoffHz = cutoffHz; lastResonance = resonance;
        }

        // The level gain ramps across the call. The band-pass's normalisation (which follows the resonance) is applied to the
        // input, not the output, so the saturators inside see the signal at its own level, not up to 30 dB hotter.
        const float start = primedGain ? outGain : outGainTarget;
        const float step  = numSamples > 0 ? (outGainTarget - start) / (float) numSamples : 0.0f;
        const int nCh = juce::jmin(numChannels, 2);
        for (int ch = 0; ch < nCh; ++ch)
        {
            auto* data = buf.getWritePointer(ch);
            auto& st = s[(size_t) ch];
            float og = start;
            for (int i = 0; i < numSamples; ++i)
            {
                og += step;
                if constexpr (Mode == LadderMode::bandpass) data[i] = tick(data[i], st, og);
                else                                        data[i] = tick(data[i], st, 1.0f) * og;
            }
        }
        outGain = outGainTarget;
        primedGain = true;
    }

private:
    static constexpr float kMaxBandK = 3.6f;

    // A tanh-shaped soft saturator, cheap and smooth: x (27 + x^2) / (27 + 9 x^2), held at +-1 beyond +-3 (where it
    // meets 1 with zero slope).
    static float sat(float x) noexcept
    {
        x = juce::jlimit(-3.0f, 3.0f, x);
        const float x2 = x * x;
        return x * (27.0f + x2) / (27.0f + 9.0f * x2);
    }

    float outputGain() const noexcept
    {
        if constexpr (Mode == LadderMode::lowpass)       return 1.2f;   // the passband level of the ladder this replaced
        else if constexpr (Mode == LadderMode::highpass) return 1.0f;   // unity passband
        else
        {
            // Band-pass: the linear centre gain is 0.25 (1 + k/2) / (1 - k/4) (the stage pair G^2 (1 - G)^2 is 1/4 at the
            // cutoff, the loop 1 + k G^4 is 1 - k/4 there); divide it out so the band stays at 0 dB at every resonance.
            return (1.0f - 0.25f * k) / (0.25f * inGain);
        }
    }

    float tick(float x, std::array<float, 4>& st, float preGain) const noexcept
    {
        // The ladder output with zero input to it is y4 = G^4 u + S; solve the feedback u = in - k y4 for the linear part.
        const float oneMinusG = 1.0f - G;
        const float S   = oneMinusG * (G3 * st[0] + G2 * st[1] + G * st[2] + st[3]);
        const float in  = inGain * preGain * sat(x);
        const float uLin = (in - k * S) / (1.0f + k * G4);
        const float u   = in - k * sat(G4 * uLin + S);

        // The four trapezoidal one-pole stages.
        float y[4];
        float v = u;
        for (int i = 0; i < 4; ++i)
        {
            const float d = (v - st[(size_t) i]) * G;
            y[i] = d + st[(size_t) i];
            st[(size_t) i] = y[i] + d;
            v = y[i];
        }

        if constexpr (Mode == LadderMode::lowpass)       return y[3];
        else if constexpr (Mode == LadderMode::highpass) return u - 4.0f * y[0] + 6.0f * y[1] - 4.0f * y[2] + y[3];   // (1 - LP)^4
        else                                             return y[1] - 2.0f * y[2] + y[3];                            // LP^2 (1 - LP)^2
    }

    double sr = 44100.0;
    std::array<std::array<float, 4>, 2> s {};
    float G = 0.0f, G2 = 0.0f, G3 = 0.0f, G4 = 0.0f, k = 0.4f, inGain = 1.0f;
    float outGain = 1.0f, outGainTarget = 1.0f;
    bool  primedGain = false;
    float lastCutoffHz = -1.0f, lastResonance = -1.0f;
};

// Second-order all-pass, bell and shelves on the state-variable core (Simper, "Linear trapezoidal integrated state
// variable filter", Cytomic 2013): each response is a fixed mix of the input and the core's band and low outputs, with the
// same magnitude as the RBJ cookbook biquads it replaces, but a structure that stays clean while the cutoff moves (a
// direct-form biquad jumps its state when its coefficients do). Q = 0.1 + resonance x 9.9; the gain is fixed at +12 dB.
enum class SvfEqKind { allPass, peak, lowShelf, highShelf };

template <SvfEqKind Kind>
class SvfEqFilter : public FilterAlgorithmBase
{
public:
    void prepare(double sampleRate, int /*blockSize*/, int /*numChannels*/) override
    {
        currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
        reset();
    }
    void reset() override
    {
        svf.reset();
        lastCutoffHz  = -1.0f;
        lastResonance = -1.0f;
    }

    void process(juce::AudioBuffer<float>& buf, int numSamples, int numChannels,
                 float cutoffHz, float resonance) override
    {
        if (cutoffHz != lastCutoffHz || resonance != lastResonance)
        {
            setCoefficients(cutoffHz, 0.1f + juce::jlimit(0.0f, 1.0f, resonance) * 9.9f);
            lastCutoffHz  = cutoffHz;
            lastResonance = resonance;
        }
        const int nCh = juce::jmin(numChannels, 2);
        for (int ch = 0; ch < nCh; ++ch)
        {
            auto* data = buf.getWritePointer(ch);
            for (int i = 0; i < numSamples; ++i)
            {
                float band, low;
                svf.tick(data[i], ch, band, low);
                data[i] = m0 * data[i] + m1 * band + m2 * low;
            }
        }
    }

private:
    static constexpr float kGainDb = 12.0f;

    void setCoefficients(float hz, float q) noexcept
    {
        const double fc = juce::jlimit(1.0, 0.49 * currentSampleRate, (double) hz);
        const float  g  = (float) std::tan(juce::MathConstants<double>::pi * fc / currentSampleRate);
        const float  A  = std::pow(10.0f, kGainDb / 40.0f);   // square root of the linear gain
        const float  k  = 1.0f / q;
        if constexpr (Kind == SvfEqKind::allPass)        { svf.setGK(g, k);                       m0 = 1.0f;  m1 = -2.0f * k;            m2 = 0.0f; }
        else if constexpr (Kind == SvfEqKind::peak)      { const float kb = k / A; svf.setGK(g, kb); m0 = 1.0f;  m1 = kb * (A * A - 1.0f);  m2 = 0.0f; }
        else if constexpr (Kind == SvfEqKind::lowShelf)  { svf.setGK(g / std::sqrt(A), k);        m0 = 1.0f;  m1 = k * (A - 1.0f);       m2 = A * A - 1.0f; }
        else                                             { svf.setGK(g * std::sqrt(A), k);        m0 = A * A; m1 = k * (1.0f - A) * A;   m2 = 1.0f - A * A; }
    }

    double        currentSampleRate = 44100.0;
    mu_core::TptSvf svf;
    float         m0 = 1.0f, m1 = 0.0f, m2 = 0.0f;
    float         lastCutoffHz  = -1.0f;
    float         lastResonance = -1.0f;
};

// 6 dB/oct one-pole low- or high-pass in the trapezoidal (bilinear, pre-warped) form: the cutoff is exact at every
// setting and the low-pass reaches zero at Nyquist, where the impulse-invariant one-pole it replaces kept a floor.
template <bool HighPass>
class OnePoleFilter6 : public FilterAlgorithmBase
{
public:
    void prepare(double sampleRate, int /*blockSize*/, int /*numChannels*/) override
    {
        currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
        reset();
    }
    void reset() override { state[0] = state[1] = 0.0f; lastCutoffHz = -1.0f; }

    void process(juce::AudioBuffer<float>& buf, int numSamples, int numChannels,
                 float cutoffHz, float /*resonance*/) override
    {
        if (cutoffHz != lastCutoffHz)
        {
            const double fc = juce::jlimit(1.0, 0.49 * currentSampleRate, (double) cutoffHz);
            const float  g  = (float) std::tan(juce::MathConstants<double>::pi * fc / currentSampleRate);
            G = g / (1.0f + g);
            lastCutoffHz = cutoffHz;
        }
        const int nCh = juce::jmin(numChannels, 2);
        for (int ch = 0; ch < nCh; ++ch)
        {
            auto* data = buf.getWritePointer(ch);
            float& st = state[ch];
            for (int i = 0; i < numSamples; ++i)
            {
                const float x  = data[i];
                const float v  = (x - st) * G;
                const float lp = v + st;
                st = lp + v;
                data[i] = HighPass ? x - lp : lp;
            }
        }
    }

private:
    double currentSampleRate = 44100.0;
    float  G = 0.0f;
    float  state[2] = { 0.0f, 0.0f };
    float  lastCutoffHz = -1.0f;
};

// Feedback comb: y[n] = x[n] + Sign·g·y[n-D], D = sample_rate / cutoffHz. The delay buffer is
// sized for the lowest pitch (20 Hz cutoff floor) and the read tap is a 4-point cubic (Catmull-Rom), whose gain never
// passes 1, so the loop stays stable, and whose high-frequency loss barely changes with the fractional delay (linear
// interpolation darkened the repeats by up to 6 dB at the top as the fraction swept, a flutter while the pitch moved).
// Resonance (g) and delay length are smoothed.
template <int Sign>
class CombFeedbackFilter : public FilterAlgorithmBase
{
public:
    void prepare(double sampleRate, int blockSize, int /*numChannels*/) override
    {
        currentSampleRate = sampleRate;
        const int maxCombSamples = static_cast<int>(sampleRate / 20.0) + 4;
        for (int ch = 0; ch < 2; ++ch)
        {
            buf[ch].assign(maxCombSamples, 0.0f);
            wPos[ch] = 0;
        }
        smoothedRes.reset(sampleRate, 0.005);  // 5 ms — eliminates resonance-knob crackle
        smoothedRes.setCurrentAndTargetValue(0.0f);
        // Delay length (= cutoff) is smoothed too: an abrupt cutoff change (e.g. a
        // stepped modulator) would jump the read tap and click. Ramping glides the
        // resonant pitch instead. 10 ms is short relative to a modulator step.
        smoothedDelay.reset(sampleRate, 0.010);
        smoothedDelay.setCurrentAndTargetValue(static_cast<float>(sampleRate / 1000.0));
        delayRamp.assign(static_cast<size_t>(juce::jmax(1, blockSize)), smoothedDelay.getCurrentValue());
        resRamp  .assign(static_cast<size_t>(juce::jmax(1, blockSize)), 0.0f);
        normRamp .assign(static_cast<size_t>(juce::jmax(1, blockSize)), 1.0f);
    }
    void reset() override
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            std::fill(buf[ch].begin(), buf[ch].end(), 0.0f);
            wPos[ch] = 0;
        }
        smoothedDelay.setCurrentAndTargetValue(smoothedDelay.getTargetValue());  // no glide on reset
    }

    void process(juce::AudioBuffer<float>& audio, int numSamples, int numChannels,
                 float cutoffHz, float resonance) override
    {
        smoothedRes.setTargetValue(juce::jlimit(0.0f, 0.99f, resonance));   // feedback of 1 or more is unstable
        smoothedDelay.setTargetValue(static_cast<float>(currentSampleRate) / juce::jmax(20.0f, cutoffHz));
        // A block larger than the prepared ramps is processed in ramp-sized chunks, so none of it is left unfiltered.
        const int nCh      = juce::jmin(numChannels, 2);
        const int rampSize = static_cast<int>(delayRamp.size());
        if (rampSize <= 0) return;   // not prepared
        for (int start = 0; start < numSamples; start += rampSize)
        {
            const int n = juce::jmin(rampSize, numSamples - start);

            // Pre-compute the per-sample delay and resonance ramps once so every channel reads the
            // identical glide (otherwise only ch0 advances it and ch1 would click or step).
            for (int i = 0; i < n; ++i)
            {
                delayRamp[static_cast<size_t>(i)] = smoothedDelay.getNextValue();
                resRamp  [static_cast<size_t>(i)] = smoothedRes  .getNextValue();
                const float r = resRamp[static_cast<size_t>(i)];
                normRamp [static_cast<size_t>(i)] = std::sqrt(1.0f - r * r);   // input scale, once per sample for every channel
            }

            // The comb per channel: a cubic read D samples back, the input added, written back.
            for (int ch = 0; ch < nCh; ++ch)
            {
                auto&     b       = buf[ch];
                int&      w       = wPos[ch];
                const int bufSize = static_cast<int>(b.size());
                auto*     data    = audio.getWritePointer(ch) + start;
                auto wrap = [bufSize](int i) noexcept { return i < 0 ? i + bufSize : i; };
                for (int i = 0; i < n; ++i)
                {
                    const float g      = (float) Sign * resRamp[static_cast<size_t>(i)];
                    const float d      = juce::jlimit(2.0f, (float) (bufSize - 3), delayRamp[static_cast<size_t>(i)]);
                    const int   di     = static_cast<int>(d);
                    const float frac   = d - static_cast<float>(di);
                    const float xm1 = b[(size_t) wrap(w - di + 1)];   // one newer
                    const float x0  = b[(size_t) wrap(w - di)];
                    const float x1  = b[(size_t) wrap(w - di - 1)];   // one older
                    const float x2  = b[(size_t) wrap(w - di - 2)];
                    const float c1 = 0.5f * (x1 - xm1);
                    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
                    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
                    const float delayed = ((c3 * frac + c2) * frac + c1) * frac + x0;
                    // Input scaled by sqrt(1 - g^2) as CombInsert does, so the resonant peak stays bounded near full resonance.
                    const float out   = data[i] * normRamp[static_cast<size_t>(i)] + g * delayed;
                    b[(size_t) w] = out;
                    data[i] = out;
                    if (++w >= bufSize) w = 0;
                }
            }
        }
    }

private:
    double             currentSampleRate = 44100.0;
    std::vector<float> buf[2];
    int                wPos[2] = { 0, 0 };
    std::vector<float> delayRamp;   // per-sample smoothed delay length, shared across channels
    std::vector<float> resRamp;     // per-sample smoothed resonance (feedback gain), shared across channels
    std::vector<float> normRamp;    // per-sample input scale sqrt(1 - g^2) that bounds the resonant peak
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedRes;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedDelay;
};
