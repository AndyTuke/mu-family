#include "FXChain.h"

FXChain::FXChain() = default;

namespace
{
// True when every sample is finite: adding x * 0 gives NaN if any sample is NaN or infinite and exactly 0 otherwise.
bool allFinite(const juce::AudioBuffer<float>& buf) noexcept
{
    float probe = 0.0f;
    for (int c = 0; c < buf.getNumChannels(); ++c)
    {
        const float* p = buf.getReadPointer(c);
        for (int i = 0; i < buf.getNumSamples(); ++i)
            probe += p[i] * 0.0f;
    }
    return std::isfinite(probe);
}

// Keeps one bad sample out of a slot's feedback state: a poisoned input is silenced before the slot sees it, and a slot whose
// output still went bad is cleared and reset (a NaN in a delay line or the reverb's network would otherwise ring forever).
// Adds src into dest at a gain ramped from `last` to `target` over the block (a moved send would otherwise step once a block).
void addRamped(juce::AudioBuffer<float>& dest, const juce::AudioBuffer<float>& src, float& last, float target)
{
    if (last > 0.001f || target > 0.001f)
        for (int ch = 0; ch < juce::jmin(src.getNumChannels(), dest.getNumChannels()); ++ch)
            dest.addFromWithRamp(ch, 0, src.getReadPointer(ch), src.getNumSamples(), last, target);
    last = target;
}

template <typename Slot>
void runGuarded(Slot& slot, juce::AudioBuffer<float>& buf)
{
    if (! allFinite(buf)) buf.clear();
    slot.processReturn(buf);
    if (! allFinite(buf)) { buf.clear(); slot.reset(); }
}
}

void FXChain::prepare(double sampleRate, int blockSize)
{
    effect.prepare(sampleRate, blockSize);
    delay.prepare(sampleRate, blockSize);
    reverb.prepare(sampleRate, blockSize);
    effectTailBudget = juce::jmax(1, (int) sampleRate);   // one second
    effectTailLeft   = 0;
}

void FXChain::resetState()
{
    effect.reset();
    delay.reset();
    reverb.reset();
    effectTailLeft = 0;
}

void FXChain::processSends(juce::AudioBuffer<float>& effectSend,
                           juce::AudioBuffer<float>& delaySend,
                           juce::AudioBuffer<float>& reverbSend,
                           bool doEffect, bool doDelay, bool /*doReverb*/)
{
    // Sequential processing with intra-FX routing.

    // Echo needs continuous processing (feedback loop), like the dedicated delay slot.
    // A send burst restarts the tail; silent blocks count it down while the effect keeps running.
    if (doEffect) effectTailLeft = effectTailBudget;
    else          effectTailLeft = juce::jmax(0, effectTailLeft - effectSend.getNumSamples());
    const bool runEffect = doEffect || effectTailLeft > 0 || effect.needsContinuousProcessing();
    if (runEffect) runGuarded(effect, effectSend);

    // Route effect output into the delay and reverb send buses; an Echo tail keeps feeding them
    // after the channel sends go silent.
    const float eToD = effToDelay .load(std::memory_order_relaxed);
    const float eToR = effToReverb.load(std::memory_order_relaxed);
    const float dToR = delToReverb.load(std::memory_order_relaxed);
    if (runEffect)
    {
        addRamped(delaySend,  effectSend, lastEffToDelay,  eToD);
        addRamped(reverbSend, effectSend, lastEffToReverb, eToR);
    }
    else
    {
        // The effect was idle (its output is silence, so there is no step to smooth): the next run starts at the set gains, and
        // the slot is told, so an algorithm chosen meanwhile starts directly instead of bridging from the old one.
        lastEffToDelay = eToD;
        lastEffToReverb = eToR;
        effect.noteIdle();
    }

    if (doDelay) runGuarded(delay, delaySend);

    // Route delay output into the reverb send bus.
    if (doDelay) addRamped(reverbSend, delaySend, lastDelToReverb, dToR);

    // Reverb must run every block so the Signalsmith FDN tail can decay freely between
    // hits — same reason delay and echo are unconditional. ReverbSlot checks !enabled itself.
    runGuarded(reverb, reverbSend);
}

void FXChain::setHostBpm(double bpm)
{
    delay.setHostBpm(bpm);
    effect.getEchoDelay().setHostBpm(bpm);
}
