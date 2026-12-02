#include "DelaySlot.h"
#include <algorithm>
#include <cmath>

DelaySlot::DelaySlot()
{
    bufL.assign((size_t) maxDelaySamples, 0.0f);
    bufR.assign((size_t) maxDelaySamples, 0.0f);
}

// Hermite cubic interpolation for fractional delay reads. The delay is split into whole and fractional parts in double, so the
// fraction keeps its precision at long delays; taps older than `filled` (not yet written since a reset) read as silence.
static float hermiteDelay(const std::vector<float>& buf, int writePos, double delaySamples, int filled)
{
    const int    bufSize = static_cast<int>(buf.size());
    const double d       = juce::jlimit(2.0, static_cast<double>(bufSize - 2), delaySamples);
    const int    di      = static_cast<int>(d);
    const float  frac    = static_cast<float>(d - static_cast<double>(di));
    if (di - 1 > filled) return 0.0f;   // every tap is older than anything written since the reset

    // The four taps around the read point, wrapped by compare rather than four integer divisions per read. A tap `age` samples
    // back holds audio only if age <= filled; older ones are silence.
    auto wrap = [bufSize](int i) noexcept { return i < 0 ? i + bufSize : (i >= bufSize ? i - bufSize : i); };
    auto tap  = [&](int age) noexcept { return age <= filled ? buf[(size_t) wrap(writePos - age)] : 0.0f; };
    const float xm1 = tap(di - 1);   // x[-1] (one newer)
    const float x0  = tap(di);       // x[0]
    const float x1  = tap(di + 1);   // x[1]  (one older)
    const float x2  = tap(di + 2);   // x[2]  (two older)

    const float c0 = x0;
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);

    return ((c3 * frac + c2) * frac + c1) * frac + c0;
}

void DelaySlot::prepare(double sampleRate, int /*blockSize*/)
{
    sr = sampleRate;
    maxDelaySamples = juce::jmax(kBaseDelaySamples, (int) std::ceil(kMinDelaySeconds * sampleRate));
    bufL.assign((size_t) maxDelaySamples, 0.0f);
    bufR.assign((size_t) maxDelaySamples, 0.0f);

    // 50 ms exponential smoothing to glide on delay time changes; 20 ms on Feedback and Dirt.
    smoothCoeff = std::exp(-1.0 / (0.050 * sampleRate));
    paramCoeff  = (float) std::exp(-1.0 / (0.020 * sampleRate));
    dcCoeff     = 1.0f - (float) (2.0 * juce::MathConstants<double>::pi * 20.0 / sampleRate);

    updateDelayFromMode();
    reset();
}

void DelaySlot::reset()
{
    // O(1): the lines are not cleared, only marked unwritten (see `filled`).
    writePosL = writePosR = 0;
    filled = 0;
    feedL = feedR = 0.0f;
    dcInL = dcOutL = dcInR = dcOutR = 0.0f;
    toneL = toneR = 0.0f;
    toneAlpha = toneTarget();
    pingMix   = pingPong.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
    fbSmoothed   = feedback.load(std::memory_order_relaxed);
    dirtSmoothed = dirt.load(std::memory_order_relaxed);
    smoothedDelayL = targetDelayL.load(std::memory_order_relaxed);   // a NaN that latched the glide is cleared too
    smoothedDelayR = targetDelayR.load(std::memory_order_relaxed);
}

void DelaySlot::process(juce::AudioBuffer<float>& buffer)
{
    // FXSlotBase contract — mu-clid uses send/return architecture, so the in-place
    // process() form just forwards to processReturn(). Retained for v3 plugin hosting.
    processReturn(buffer);
}

void DelaySlot::processReturn(juce::AudioBuffer<float>& buffer)
{
    // A disabled slot returns silence: the buffer arrives holding the dry send, which is already in the main bus and must not be
    // added back through the return. Switching off plays one more block of the tail on silence, faded out, so the cut is not a
    // click; switching on starts from an empty line, so no echoes recorded before the switch-off come back.
    const bool on = enabled.load(std::memory_order_relaxed);
    if (! on)
    {
        if (wasEnabled) { render(buffer, 0.0f, 1.0f, 0.0f); reset(); }
        else            buffer.clear();
        wasEnabled = false;
        return;
    }
    if (! wasEnabled) reset();
    wasEnabled = true;
    render(buffer, 1.0f, 1.0f, 1.0f);
}

void DelaySlot::render(juce::AudioBuffer<float>& buffer, float inGain, float outGain0, float outGain1)
{
    const int numCh      = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();

    auto* outL = (numCh > 0) ? buffer.getWritePointer(0) : nullptr;
    auto* outR = (numCh > 1) ? buffer.getWritePointer(1) : outL;

    // The targets are derived here, once per block, so the audio thread is their only writer: a setter on another
    // thread only stores its setting, and no stale derivation can land after a newer one.
    updateDelayFromMode();
    // One snapshot of the targets per block; they glide through the smoothers below.
    const double tgtL = targetDelayL.load(std::memory_order_relaxed);
    const double tgtR = targetDelayR.load(std::memory_order_relaxed);
    const float  fbTarget   = feedback.load(std::memory_order_relaxed);
    const float  dirtTarget = dirt.load(std::memory_order_relaxed);
    const float  outStep    = numSamples > 0 ? (outGain1 - outGain0) / (float) numSamples : 0.0f;
    const float  toneTgt    = toneTarget();
    const float  pingTgt    = pingPong.load(std::memory_order_relaxed) ? 1.0f : 0.0f;

    for (int i = 0; i < numSamples; ++i)
    {
        const float inL = (outL != nullptr) ? outL[i] * inGain : 0.0f;
        const float inR = (outR != nullptr) ? outR[i] * inGain : 0.0f;

        smoothedDelayL = smoothCoeff * smoothedDelayL + (1.0 - smoothCoeff) * tgtL;
        smoothedDelayR = smoothCoeff * smoothedDelayR + (1.0 - smoothCoeff) * tgtR;
        fbSmoothed   = paramCoeff * fbSmoothed   + (1.0f - paramCoeff) * fbTarget;
        dirtSmoothed = paramCoeff * dirtSmoothed + (1.0f - paramCoeff) * dirtTarget;
        toneAlpha    = paramCoeff * toneAlpha    + (1.0f - paramCoeff) * toneTgt;
        if (toneTgt >= 1.0f && toneAlpha > 0.99999f) toneAlpha = 1.0f;   // the glide lands exactly on open
        pingMix      = paramCoeff * pingMix      + (1.0f - paramCoeff) * pingTgt;

        const float delayedL = hermiteDelay(bufL, writePosL, smoothedDelayL, filled);
        const float delayedR = hermiteDelay(bufR, writePosR, smoothedDelayR, filled);

        // The repeats: scaled by Feedback, darkened by Tone (a one-pole low-pass; at alpha 1 it passes them unchanged), dirtied,
        // and DC-blocked at 20 Hz (DC would otherwise build up to 1/(1-fb) in the loop).
        toneL += toneAlpha * (delayedL * fbSmoothed - toneL);
        toneR += toneAlpha * (delayedR * fbSmoothed - toneR);
        const float fbL = processDirt(toneL, dirtSmoothed);
        const float fbR = processDirt(toneR, dirtSmoothed);
        feedL = fbL - dcInL + dcCoeff * dcOutL;  dcInL = fbL;  dcOutL = feedL;
        feedR = fbR - dcInR + dcCoeff * dcOutR;  dcInR = fbR;  dcOutR = feedR;

        // Stereo: each line takes its own input and feedback. Ping-pong: the mono input enters the left line and the lines feed
        // each other, so a repeat alternates sides. A switch glides between the two (20 ms), so it does not click.
        const float stereoL = inL + feedL, stereoR = inR + feedR;
        const float pingL   = 0.5f * (inL + inR) + feedR, pingR = feedL;
        bufL[writePosL] = stereoL + (pingL - stereoL) * pingMix;
        bufR[writePosR] = stereoR + (pingR - stereoR) * pingMix;

        if (++writePosL >= maxDelaySamples) writePosL = 0;
        if (++writePosR >= maxDelaySamples) writePosR = 0;
        if (filled < maxDelaySamples) ++filled;

        const float g = outGain0 + outStep * (float) i;
        if (outL != nullptr) outL[i] = delayedL * g;
        if (outR != nullptr && outR != outL) outR[i] = delayedR * g;
    }
}

void DelaySlot::setTimeCount(int count)
{
    syncCount.store(juce::jmax(1, count), std::memory_order_relaxed);
}

void DelaySlot::setDelayMs(float ms)
{
    delayMs.store(juce::jlimit(1.0f, 4000.0f, ms), std::memory_order_relaxed);
}

void DelaySlot::setTimeDivision(int denominator, bool dotted, bool triplet)
{
    syncDenominator.store(denominator, std::memory_order_relaxed);
    syncDotted.store(dotted, std::memory_order_relaxed);
    syncTriplet.store(triplet, std::memory_order_relaxed);
}

void DelaySlot::updateDelayFromMode()
{
    float ms;
    if (timeMode.load(std::memory_order_relaxed) == TimeMode::Free)
    {
        ms = delayMs.load(std::memory_order_relaxed);
    }
    else
    {
        const double bpm    = hostBpm.load(std::memory_order_relaxed);
        const double beatMs = 60000.0 / (std::isfinite(bpm) && bpm > 1.0 ? bpm : 120.0);   // a NaN or zero tempo must not reach the index
        double noteMs = beatMs * 4.0 / syncDenominator.load(std::memory_order_relaxed);
        if (syncDotted.load(std::memory_order_relaxed))   noteMs *= 1.5;
        if (syncTriplet.load(std::memory_order_relaxed))  noteMs *= 2.0 / 3.0;
        noteMs *= syncCount.load(std::memory_order_relaxed);
        ms = static_cast<float>(noteMs);
    }

    const float sampL = static_cast<float>(ms * sr / 1000.0);
    const float sampR = sampL * (1.0f + spread.load(std::memory_order_relaxed) * 0.1f);
    setDelaySamplesLR(sampL, sampR);
}

void DelaySlot::setDelaySamplesLR(float sampL, float sampR)
{
    const float top = static_cast<float>(maxDelaySamples - 1);
    targetDelayL.store(juce::jlimit(1.0f, top, sampL), std::memory_order_relaxed);
    targetDelayR.store(juce::jlimit(1.0f, top, sampR), std::memory_order_relaxed);
}

float DelaySlot::toneTarget() const noexcept
{
    // The one-pole coefficient for the Tone corner, blended to 1 (open: the repeats pass unchanged) over 15..20 kHz, so the top of
    // the knob reaches open smoothly instead of jumping from about -1.3 dB at Nyquist per repeat to nothing.
    const double hz = tone.load(std::memory_order_relaxed);
    const double a  = 1.0 - std::exp(-2.0 * juce::MathConstants<double>::pi * juce::jmin(hz, 0.45 * sr) / sr);
    const double t  = juce::jlimit(0.0, 1.0, (hz - 15000.0) / 5000.0);
    return (float) (a + (1.0 - a) * t);
}

float DelaySlot::processDirt(float x, float d) noexcept
{
    if (d < 0.001f) return x;
    const float gain = 1.0f + d * 8.0f;
    const float sat  = std::tanh(x * gain) / gain;
    return x + (sat - x) * d;
}
