#include "EffectSlot.h"

EffectSlot::EffectSlot()
{
    // pre-allocate all algorithms up-front so setAlgorithm() never heap-allocates.
    // Each is small (delay-line vectors, LFO state) — the combined footprint is bounded.
    // All start in send-mode (the slot is wired into the mixer's send/return path).
    // algorithmIndex stays at 0 (Chorus) until setAlgorithm flips it.
    algorithms[0] = mu_audio::makeSend<mu_audio::ChorusFx>();
    algorithms[1] = mu_audio::makeSend<mu_audio::FlangerFx>();
    algorithms[2] = mu_audio::makeSend<mu_audio::PhaserFx>();
    for (auto& a : algorithms)
        a->setSendMode(true);   // slot 3 (Echo) has no algorithm object: kEchoAlgoIndex runs the embedded DelaySlot
}

void EffectSlot::prepare(double sampleRate, int blockSize)
{
    currentRate  = sampleRate;
    currentBlock = blockSize;

    oversampler = std::make_unique<OversampledProcessor>(1);
    oversampler->prepare(sampleRate, blockSize);

    // prepare every algorithm — they're all live, just inactive. setAlgorithm does NOT re-prepare (would alloc);
    // processReturn resets the newly selected one instead, so no stale state is heard.
    for (auto& a : algorithms)
        if (a) a->prepareInner(sampleRate, blockSize);

    echoDelay.prepare(sampleRate, blockSize);
}

void EffectSlot::reset()
{
    for (auto& a : algorithms)
        if (a) a->reset();
    echoDelay.reset();
}

void EffectSlot::process(juce::AudioBuffer<float>& buffer)
{
    // FXSlotBase contract — mu-clid uses send/return architecture, so the in-place
    // process() form just forwards to processReturn(). Retained for v3 plugin hosting.
    processReturn(buffer);
}

void EffectSlot::setAlgorithm(int index)
{
    // allocation-free — just flips the active index into the pre-allocated array.
    // Safe to call from the audio thread (DAW host automation on `eff_algo`).
    algorithmIndex.store(juce::jlimit(0, kNumEffectAlgos - 1, index), std::memory_order_relaxed);
}

void EffectSlot::setParam(const juce::String& id, float value)
{
    if (auto* a = currentAlgorithm())
        a->setParam(id, value);
}

void EffectSlot::processReturn(juce::AudioBuffer<float>& buffer)
{
    // A disabled slot returns silence: the buffer arrives holding the dry send, which is already in
    // the main bus and must not be added back through the return.
    if (!enabled.load(std::memory_order_relaxed)) { buffer.clear(); return; }
    // An idle algorithm keeps the state it was left with (old echoes, LFO phase): selecting it again starts clean.
    const int idx = algorithmIndex.load(std::memory_order_relaxed);
    if (idx != lastRunIdx && lastRunIdx >= 0)
    {
        if (idx == kEchoAlgoIndex) echoDelay.reset();
        else if (auto* a = currentAlgorithm()) a->reset();
    }
    lastRunIdx = idx;
    if (idx == kEchoAlgoIndex)
    {
        echoDelay.processReturn(buffer);   // clears the buffer itself when the echo delay is off
        return;
    }
    auto* algo = currentAlgorithm();
    // Before prepare() there is no oversampler yet: return silence rather than dereference null.
    if (!algo || oversampler == nullptr) { buffer.clear(); return; }
    oversampler->process(buffer, [algo](juce::dsp::AudioBlock<float>& block)
    {
        algo->processInner(block);
    });
}
