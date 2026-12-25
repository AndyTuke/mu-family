#include "Sequencer/MidiArpCore.h"
#include "Persistence/LayerParamIds.h"   // mu-toni: layerParamId
#include "Persistence/ArpParams.h"       // mu-toni: vpi suffixes
#include "Modulation/LaneModulation.h"   // mu-core: mu_mod::resolveLane

namespace mu_toni_midi
{

MidiArpCore::MidiArpCore(juce::AudioProcessorValueTreeState& apvts)
{
    using namespace mu_toni;
    auto row = [&](int k) { return apvts.getRawParameterValue(layerParamId(0, vpi::suffix[k])); };
    scale = row(vpi::scale);   root = row(vpi::root);   roct = row(vpi::roct);   chord = row(vpi::chord);
    inv   = row(vpi::inv);     octs = row(vpi::octs);   dir  = row(vpi::dir);    rate  = row(vpi::rate);
    gate  = row(vpi::gate);    leg  = row(vpi::leg);    snap = row(vpi::snap);   trig  = row(vpi::trig);
    acc   = row(vpi::acc);     accLen = row(vpi::accLen); accPat = row(vpi::accPat); stepMask = row(vpi::stepMask);
    // The modulation targets: each one reads its parameter's raw value and range (the same ids mu-Toni's table uses).
    for (int k = 0; k < kNumModDests; ++k)
    {
        const auto id = layerParamId(0, kModDestTable[k].param);
        modDestIds[(size_t) k]    = kModDestTable[k].id;
        modDestRanges[(size_t) k] = apvts.getParameterRange(id);
        modDestAtoms[(size_t) k]  = apvts.getRawParameterValue(id);
        modParamValues[kModDestTable[k].id] = 0.0f;
    }
    inCh  = apvts.getRawParameterValue(kMidiInChId);
    outCh = apvts.getRawParameterValue(kMidiOutChId);
    vel   = apvts.getRawParameterValue(kMidiVelId);
}

void MidiArpCore::prepare(double sr, int blockSize)
{
    lastResolved.reset();
    sampleRate = sr > 0.0 ? sr : 44100.0;
    maxBlock = juce::jmax(1, blockSize);
    runner.prepare(sampleRate, maxBlock);
    dummy.setSize(1, maxBlock);
    outBuf.ensureSize(65536);   // pass-through room for dense CC / MPE streams and dumps without growing in processBlock
    reset();
}

void MidiArpCore::reset() noexcept
{
    // Remember a sounding note so the next block ends it (a state restore or a prepare must not strand it).
    if (const int note = runner.getVoice().soundingNote(); note >= 0)
    {
        pendingOffChannel.store(runner.getVoice().soundingChannel());
        pendingOffNote.store(note);
    }
    runner.reset();
    heldNotes.clear();
    lastResolved.reset();
    lastInCh = -1;
    uiLastStep.store(-1);
    uiNote.store(-1);
    uiPlaying.store(false);
}

void MidiArpCore::flushNoteOff(juce::MidiBuffer& midi)
{
    heldNotes.clear();   // a key released while bypassed is never seen, so none stays held
    if (const int pending = pendingOffNote.exchange(-1); pending >= 0)
        midi.addEvent(juce::MidiMessage::noteOff(pendingOffChannel.load(), pending), 0);
    auto& voice = runner.getVoice();
    const int note = voice.soundingNote();
    if (note < 0) return;
    midi.addEvent(juce::MidiMessage::noteOff(voice.soundingChannel(), note), 0);
    runner.reset();
    uiNote.store(-1);
}

void MidiArpCore::bypassBlock(juce::MidiBuffer& midi)
{
    for (const auto meta : midi)
    {
        if (meta.numBytes != 3) continue;
        mu_core::MidiEvent e {};
        e.size = 3;
        for (int i = 0; i < 3; ++i) e.bytes[i] = meta.data[i];
        passedKeys.apply(e);
    }
    flushNoteOff(midi);
}

void MidiArpCore::processBlock(bool playing, double startBeat, double bpm, juce::MidiBuffer& midi, int numSamples)
{
    if (numSamples <= 0) return;
    // A state restore is replacing the parameters and modulators: skip the block, letting only an owed note-off out.
    if (restoreInProgress.load(std::memory_order_acquire))
    {
        midi.clear();   // held keys are not tracked this block, so no note passes through raw
        flushNoteOff(midi);
        return;
    }
    if (resetRequested.exchange(false, std::memory_order_acq_rel))
        reset();   // the restore's reset, done here so only the audio thread writes the runner
    const int inChannel = juce::roundToInt(p(inCh));
    const bool inputReset = inChannel != lastInCh;   // MIDI In changed: a release on the old channel will not arrive
    if (inputReset) { heldNotes.clear(); lastInCh = inChannel; }

    // 1. The block's input: notes feed the held keys and are consumed; anything else passes through.
    outBuf.clear();
    // A note a state restore silenced gets its note-off first, so the instrument it drives never keeps it.
    if (const int pending = pendingOffNote.exchange(-1); pending >= 0)
        outBuf.addEvent(juce::MidiMessage::noteOff(pendingOffChannel.load(), pending), 0);
    if (passedKeys.anyHeld())
    {
        const int n = passedKeys.collect(passedOffs.data(), (int) passedOffs.size(), 0, 0xFFFF);
        for (int i = 0; i < n; ++i)
            outBuf.addEvent(juce::MidiMessage::noteOff((passedOffs[(size_t) i].bytes[0] & 0x0f) + 1, passedOffs[(size_t) i].bytes[1]), 0);
        passedKeys.clear();
    }
    bool noteOnEdge = false;
    for (const auto meta : midi)
    {
        // Raw bytes, not getMessage(): a MidiMessage longer than 8 bytes (SysEx) would allocate here.
        const juce::uint8* d = meta.data;
        const int  type     = meta.numBytes >= 3 ? (d[0] & 0xF0) : 0;
        const bool isNote   = type == 0x80 || type == 0x90;
        const bool isAllOff = type == 0xB0 && (d[1] == 120 || d[1] == 123);   // All Sound Off / All Notes Off
        if (isNote || isAllOff)
        {
            mu_core::MidiEvent e {};
            e.frame = meta.samplePosition;
            e.size = (uint8_t) juce::jmin(3, meta.numBytes);
            for (int i = 0; i < e.size; ++i) e.bytes[i] = meta.data[i];
            heldNotes.apply(e, inChannel, true, noteOnEdge);
        }
        else
            outBuf.addEvent(meta.data, meta.numBytes, meta.samplePosition);
    }

    // 2. The arp for this block: the parameters, with the modulators resolved at the block's beat over the targets (the integer
    //    targets round, as in mu-Toni). A block that misses the modulator lock holds the last resolved values.
    float mod[kNumModDests];
    const bool resolved = mu_mod::resolveLane(&layer, startBeat, kNumModDests, modDestIds.data(), modDestAtoms.data(),
                                              modDestRanges.data(), modParamValues, mod);
    lastResolved.apply(resolved, mod);
    uiBeat.store(startBeat, std::memory_order_relaxed);

    mu_toni::ArpParams ap;
    ap.scale        = (int) p(scale, 1.0f);                  // not modulated
    ap.rootNote     = juce::roundToInt(mod[D_root]);
    ap.rootOctave   = juce::roundToInt(mod[D_roct]);
    ap.chord        = juce::roundToInt(mod[D_chord]);
    ap.inversion    = juce::roundToInt(mod[D_inv]);
    ap.octavesSpan  = juce::roundToInt(mod[D_octs]);
    ap.direction    = mod[D_dir];
    ap.diatonicSnap = p(snap) > 0.5f;                        // not modulated
    mu_toni::ArpAccent accent;
    accent.amount   = mod[D_acc] * 0.01f;
    accent.length   = (int) p(accLen, 4.0f);
    accent.pattern  = (unsigned) juce::jmax(0, (int) p(accPat, 1.0f));
    accent.stepMask = (unsigned) juce::jmax(0, (int) p(stepMask, 65535.0f));
    runner.setArp(ap);
    runner.setAccent(accent);
    runner.setStep(juce::roundToInt(mod[D_rate]), mod[D_gate] * 0.01f, p(trig) > 0.5f);
    runner.setLegato(p(leg) > 0.5f);

    mu_toni::ArpContext ctx;
    ctx.playing          = playing;
    ctx.sampleRate       = sampleRate;
    ctx.bpm              = bpm > 0.0 ? bpm : 120.0;
    ctx.anyNoteHeld      = heldNotes.anyHeld();
    ctx.rootOverrideMidi = heldNotes.newest();
    ctx.noteOnEdge       = noteOnEdge;
    ctx.beatsPerSample   = ctx.bpm / 60.0 / sampleRate;

    // 3. Run the arp, in pieces no longer than the prepared block, and write its notes out at their samples.
    auto& voice = runner.getVoice();
    const int channel = juce::jlimit(1, 16, juce::roundToInt(p(outCh, 1.0f)));
    const int velocity = juce::roundToInt(p(vel, 100.0f));
    for (int done = 0; done < numSamples; done += maxBlock)
    {
        const int n = juce::jmin(maxBlock, numSamples - done);
        ctx.startBeat = startBeat + ctx.beatsPerSample * (double) done;
        voice.beginBlock(channel, velocity);
        runner.render(dummy, n, ctx);
        ctx.noteOnEdge = false;   // only the first piece sees the press
        for (int i = 0; i < voice.numEvents(); ++i)
        {
            const auto& ev = voice.event(i);
            // A gate that ends with the block stamps its off one past the last sample, which the copy below would drop.
            outBuf.addEvent(juce::MidiMessage((int) (ev.status | (ev.channel - 1)), (int) ev.note, (int) ev.velocity),
                            juce::jmin(numSamples - 1, done + ev.sample));
        }
    }

    uiLastStep.store(runner.lastStep(), std::memory_order_relaxed);
    uiNote.store(voice.soundingNote(), std::memory_order_relaxed);
    uiPlaying.store(playing, std::memory_order_relaxed);
    // Copy rather than swap: outBuf keeps the capacity prepare() gave it, so this block's work never grows it.
    midi.clear();
    midi.addEvents(outBuf, 0, numSamples, 0);
}

} // namespace mu_toni_midi
