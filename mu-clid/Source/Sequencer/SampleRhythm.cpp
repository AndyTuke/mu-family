// SampleRhythm — the per-block hit, play state and render (audio thread). The hit and play state moved from the
// processor's sequencer pass (E5.4b); the render of the voice from the mixer's channel loop (E5.5d).

#include "Sequencer/SampleRhythm.h"
#include "Audio/MidiOutputMapping.h"   // mu-core: velocity for the MIDI output mode
#include "Persistence/RhythmPresetTree.h"   // the Rhythm type's saved form: readRhythm, loadPresetSample

namespace mu_clid {

PreparedRhythm SampleRhythm::prepareStaged(const juce::ValueTree& node, const juce::String& prefix,
                                           const RhythmPresetContext& ctx, const juce::String& source)
{
    PreparedRhythm out;
    out.rhythm = rhythm_preset::readRhythm(node, prefix, ctx, source);

    // The voice engine, built and primed with the rhythm's VoiceParams before anything can reach it.
    out.voice = std::make_unique<VoiceEngine>();
    out.voice->prepareToPlay(ctx.sampleRate, ctx.blockSize);
    out.voice->setParams(out.rhythm.voiceParams);

    // The sample: the one sample-I/O function (a missing sample is reported; unreadable embedded data loads none).
    out.samplePath = rhythm_preset::loadPresetSample(*out.voice, node, prefix + "sample", "sampleData", "sampleName",
                                                     ctx, /*reportMissing*/ true, {}, "embedded").value_or(juce::String());
    return out;
}

void SampleRhythm::prepare(double sampleRate, int blockSize)
{
    // Message or host thread, not processing: every engine the layer holds, for this rate and block size.
    if (voice != nullptr)
        voice->prepareToPlay(sampleRate, blockSize);
    midi.prepare(sampleRate, blockSize);
}

void SampleRhythm::takeHit(bool accented, bool tied, juce::MidiBuffer& midiOut, int midiOffset, int hostFrame)
{
    // A hit in MIDI output mode becomes one MIDI note-on now and never reaches the voice; a sample hit waits for
    // render. The output mode is read once, here; the settings are relaxed atomics on the Rhythm.
    if (outputMode.load() == (int) mu_core::OutputMode::Midi)
    {
        midi.trigger(midiOut, juce::jmax(0, midiOffset), midiNote.load(), midiChannel.load(),
                     mu_core::midiOutVelocity(midiVelocity.load(), (float) midiAccent.load(), accented));
        return;
    }
    if (block.numHits < kMaxVoiceHits)
        block.hits[(size_t) block.numHits++] = { juce::jmax(0, hostFrame), accented, tied };
}

void SampleRhythm::render(const mu_core::RenderContext& ctx, juce::AudioBuffer<float>& out, int n)
{
    // Pattern-legato gating: the cursor always marks tied hits; the rhythm's patternLegato flag decides whether
    // to act on it. Untied / legato-off hits go through the standard retrigger.
    const auto retrigger = [this](const VoiceHit& h)
    {
        if (voice != nullptr)
            voice->trigger(h.accented, patternLegato && h.tied);
    };

    // Phase 1, the block's first call: a hit on frame 0 retriggers the voice, then the modulation pass sets the
    // block's voice and strip values (both at the block start, as the processor chain did).
    if (ctx.frameOffset == 0)
    {
        while (block.nextHit < block.numHits && block.hits[(size_t) block.nextHit].frame <= 0)
            retrigger(block.hits[(size_t) block.nextHit++]);
        if (block.strip != nullptr)
            applyModulation(ctx.startBeat, *block.strip, block.lastEffectiveStep, voice.get());
        block.strip = nullptr;
    }

    // Phase 2, every call: the voice into this call's frames, split at each later hit so it retriggers on its sample.
    const int callEnd = ctx.frameOffset + n;
    if (voice == nullptr)
    {
        while (block.nextHit < block.numHits && block.hits[(size_t) block.nextHit].frame < callEnd)
            ++block.nextHit;
        return;
    }
    voice->setTempo(ctx.bpm);   // for a tempo-synced insert
    int done = 0;
    const auto renderTo = [&](int end)
    {
        if (end <= done) return;
        // A view into `out` from `done`: refers to the channels, allocates nothing.
        juce::AudioBuffer<float> view(out.getArrayOfWritePointers(), out.getNumChannels(), done, end - done);
        voice->process(view, end - done);
        done = end;
    };
    while (block.nextHit < block.numHits && block.hits[(size_t) block.nextHit].frame < callEnd)
    {
        const auto& h = block.hits[(size_t) block.nextHit++];
        renderTo(juce::jlimit(0, n, h.frame - ctx.frameOffset));
        retrigger(h);
    }
    renderTo(n);
}

void SampleRhythm::publishPlayState(int step, int accentStep, int patternLength, float frac, bool fired) noexcept
{
    auto& state = playState;
    // Step and fraction go out as one snapshot so the ring never pairs a new fraction with an old step.
    state.publishPosition({ step, accentStep, frac });
    state.patternLength.store(patternLength);
    state.stepsA.store(juce::jmax(1, genSnapshot[0].steps));
    state.stepsB.store(juce::jmax(1, genSnapshot[1].steps));
    state.stepsC.store(juce::jmax(1, genSnapshot[2].steps));
    if (fired)
        state.hitCount.store(state.hitCount.load() + 1);   // monotonic counter for race-free UI hit detection
}

} // namespace mu_clid
