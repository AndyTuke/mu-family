#include "Sequencer/MidiRhythmCore.h"
#include "Plugin/ParameterLayout.h"
#include "Audio/SpinLock.h"                      // mu-core: spin lock helpers
#include "Persistence/ScopedApvtsLoading.h"      // mu-core: raises apvtsLoading for a bulk push
#include "Persistence/RhythmParamTable.h"        // kRhythmParamDefs, the shared suffix table
#include "Persistence/SessionState.h"
#include "Sequencer/AccentVelocity.h"
#include "Modulation/LaneModulation.h"           // mu-core: mu_mod::resolveLaneSeeded
#include "Modulation/EuclidModulation.h"         // mu-core: the Euclid targets' ranges and whole-step overrides
#include "Modulation/ModulatorSerialise.h"       // mu-core: Layer::writeExtras / applyExtras, the modulators' saved form

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mu_clid_midi {

MidiRhythmCore::MidiRhythmCore(juce::AudioProcessorValueTreeState& apvtsToUse)
    : apvts(apvtsToUse), ownerThread(std::this_thread::get_id())
{
    sequencer.setStepCap(mu_core::HitGenerator::kMaxSteps);

    // Listen to every parameter: rhythm values rebuild the pattern, the master loop sets the loop.
    for (auto* param : apvts.processor.getParameters())
        if (auto* p = dynamic_cast<juce::AudioProcessorParameterWithID*>(param))
            apvts.addParameterListener(p->getParameterID(), this);

    // The one rhythm: 16 steps, 4 hits, bound to the sequencer's only slot; its values are mirrored
    // into the parameters below.
    rhythm.name       = "<unnamed>";
    rhythm.genA.steps = 16;
    rhythm.genA.hits  = 4;
    sequencer.bindRhythm(0, &rhythm);
    sequencer.setNumRhythms(1);
    sequencer.updatePattern(0);

    midiNotePtr  = apvts.getRawParameterValue(kMidiNoteId);
    accentAmtPtr = apvts.getRawParameterValue(kAccentAmtId);

    // Resolve each rhythm parameter once: its raw value pointer for the drain, and a sorted
    // suffix table so parameterChanged finds its slot without scanning the whole definition list.
    const juce::String prefix(kRhythmIdPrefix);
    for (int i = 0; i < mu_core::kRhythmParamCount; ++i)
    {
        rawParams[(size_t) i] = apvts.getRawParameterValue(prefix + mu_core::kRhythmParamDefs[i].suffix);
        if (rawParams[(size_t) i] != nullptr)
            suffixIndex[(size_t) suffixIndexCount++] = { mu_core::kRhythmParamDefs[i].suffix, i };
    }
    std::sort(suffixIndex.begin(), suffixIndex.begin() + suffixIndexCount,
              [](const SuffixIndex& a, const SuffixIndex& b) { return std::strcmp(a.suffix, b.suffix) < 0; });

    // The modulation lane: each target's id and a seeded slot in the work map, so the audio thread never inserts. The Euclid
    // ranges are set every block; Accent keeps its parameter's range.
    modParamValues.reserve((size_t) kNumModDests);
    for (int k = 0; k < kNumModDests; ++k)
    {
        modIds[(size_t) k] = kModDestTable[k].id;
        modParamValues[kModDestTable[k].id] = 0.0f;
    }
    modRange[(size_t) D_accent] = apvts.getParameterRange(kAccentAmtId);
    for (auto& v : modLive) v.store(std::numeric_limits<float>::quiet_NaN(), std::memory_order_relaxed);

    pushRhythmToApvts();
    publishStepCounts();
}

MidiRhythmCore::~MidiRhythmCore()
{
    for (auto* param : apvts.processor.getParameters())
        if (auto* p = dynamic_cast<juce::AudioProcessorParameterWithID*>(param))
            apvts.removeParameterListener(p->getParameterID(), this);
}

void MidiRhythmCore::prepare(double sampleRate, int samplesPerBlock)
{
    midiEngine.prepare(sampleRate, samplesPerBlock);
}

//==============================================================================
void MidiRhythmCore::processBlock(bool playing, double beatPos, juce::MidiBuffer& midi, int numSamples, double beatsPerSample)
{
    // A restore replaces the parameters, loop length and pattern as a set: skip the block rather than
    // play half of it, but still let a pending note-off out.
    if (restoreInProgress.load(std::memory_order_acquire))
    {
        skippedBlocks.fetch_add(1, std::memory_order_relaxed);
        flushPendingNoteOff(midi, numSamples);
        return;
    }

    advanceSequencer(playing, beatPos, midi, numSamples, beatsPerSample);
}

void MidiRhythmCore::flushPendingNoteOff(juce::MidiBuffer& midi, int numSamples)
{
    midiEngine.processBlock(midi, juce::jmax(1, numSamples));
}

void MidiRhythmCore::advanceSequencer(bool playing, double beatPos, juce::MidiBuffer& midi, int numSamples, double beatsPerSample)
{
    if (playing)
    {
        // A fired hit becomes one note-on at `sampleOffset`, louder when the hit is accented (by the modulated Accent if any).
        const float accent = modulatedAccent.load(std::memory_order_relaxed);
        const auto  vel    = accentVelocities(accent >= 0.0f ? accent : accentAmtPtr->load());
        const auto fire = [&](const mu_core::BlockResult& result, int sampleOffset)
        {
            if (! (result.firedMask & 1)) return;
            const int  midiNote = (int) midiNotePtr->load();
            const bool accented = (result.accentMask & 1) != 0;
            midiEngine.trigger(midi, sampleOffset, midiNote, 1, accented ? vel.accented : vel.normal);
            rhythmPlayState.hitCount.store(rhythmPlayState.hitCount.load() + 1);
        };

        // Phase 1: the step at the block's start, then one pass of the sequencer for every further 1/16 boundary inside the
        // block, each fired at the sample the boundary falls on (sample-accurate, so a big buffer or a fast tempo neither shifts
        // nor drops notes).
        const double endBeat = stepWalk.walk(beatPos, beatsPerSample, numSamples, RhythmSequencer::StepLengthBeats,
                                             [&](double beat, int offset) { fire(sequencer.processBlock(beat), offset); });

        // Phase 2: publish the play position for the editor's circle (the last step reached, with how far into it the block ends).
        const float frac = RhythmSequencer::stepFraction(endBeat);
        beatFraction.store(frac);
        // Step and fraction go out as one snapshot so the ring never pairs a new fraction with an old step.
        rhythmPlayState.publishPosition({ sequencer.getLastStepIndex(0),
                                          sequencer.getLastAccentStepIndex(0), frac });
        rhythmPlayState.patternLength.store(sequencer.getPatternLength(0));
        // The ring step counts are published by the message thread after each apply (publishStepCounts).

        // Phase 3: the modulators at the block's end, for the next block's pattern and accent.
        applyModulation(endBeat);
    }
    else
    {
        // Stopped: the next start walks from its own beat, the arcs go, and the first block after Play uses the Accent knob
        // until a pass has run (an assignment removed while stopped must not leave its last value behind).
        stepWalk.reset();
        modulatedAccent.store(-1.0f, std::memory_order_relaxed);
        for (auto& v : modLive) v.store(std::numeric_limits<float>::quiet_NaN(), std::memory_order_relaxed);
    }
    flushPendingNoteOff(midi, numSamples);
}

// Audio thread, after the block's step walk. Resolves the modulators over the targets and, when the whole-step Euclid values
// changed (or a base rebuild replaced the modulated pattern), rebuilds the sequencer's pattern from them. Takes only try-locks:
// a missed one keeps last block's values and retries next block.
void MidiRhythmCore::applyModulation(double beat) noexcept
{
    // Runs while there are assignments, and once more after the last one goes, so the pattern returns to its base values.
    const bool hasAssignments = rhythm.modulationMatrix.hasAssignments();
    if (! hasAssignments && ! prevHadAssignments)
    {
        modulatedAccent.store(-1.0f, std::memory_order_relaxed);
        for (auto& v : modLive) v.store(std::numeric_limits<float>::quiet_NaN(), std::memory_order_relaxed);
        return;
    }

    // Phase 1: the generators (copied under the lock the message thread writes them under) and each target's base value and range.
    // A missed lock means a parameter apply is changing them: the whole pass waits for the next block rather than build a
    // pattern from an old copy against new generators.
    if (! mu_core::trySpinLock(rhythm.voiceParamsLock)) return;
    genSnapshot = { rhythm.genA, rhythm.genB, rhythm.genC };
    mu_core::spinUnlock(rhythm.voiceParamsLock);
    auto range = [this](int d) -> juce::NormalisableRange<float>& { return modRange[(size_t) d]; };
    for (int k = 0; k < 3; ++k)
        mu_mod::seedEuclidLanes(genSnapshot[(size_t) k], kEuclidLanes[k], range, [this](int d) -> float& { return modBase[(size_t) d]; });
    modBase[(size_t) D_accent] = accentAmtPtr->load(std::memory_order_relaxed);

    // Phase 2: the matrix over the targets. A missed modulator lock (the modulators are being edited) keeps last block's values.
    if (! mu_mod::resolveLaneSeeded(&rhythm, beat, kNumModDests, modIds.data(), modRange.data(), modParamValues, modOut.data(),
                                    nullptr, [this](int i) { return modBase[(size_t) i]; }))
        return;
    prevHadAssignments = hasAssignments;

    // Phase 3: the Accent for the next block's hits, and the live arcs (hits / rotate / insert start as the knob's proportion,
    // the pads and insert length in steps, as the Euclid panel draws them).
    modulatedAccent.store(hasAssignments ? modOut[(size_t) D_accent] : -1.0f, std::memory_order_relaxed);
    for (int d = 0; d < kNumEuclidDests; ++d)
    {
        const int  field = d % 6;   // hits, rotate, pre, post, insert start, insert length
        const bool proportion = field == 0 || field == 1 || field == 4;
        const float v = proportion ? juce::jlimit(0.0f, 1.0f, modRange[(size_t) d].convertTo0to1(modOut[(size_t) d])) : modOut[(size_t) d];
        modLive[(size_t) d].store(hasAssignments ? v : std::numeric_limits<float>::quiet_NaN(), std::memory_order_relaxed);
    }

    // Phase 4: the whole-step Euclid values, and the pattern rebuilt from them when they changed or a base rebuild replaced it.
    mu_core::EuclidOverrides ov;
    mu_core::EuclidGenOverrides* const gens[3] = { &ov.a, &ov.b, &ov.c };
    for (int k = 0; k < 3; ++k)
        mu_mod::euclidOverridesFrom(genSnapshot[(size_t) k], kEuclidLanes[k], range, [this](int d) { return modOut[(size_t) d]; }, *gens[k]);

    // This block's walk has already taken any base pattern the message thread handed over, so the count read here is final.
    const uint32_t handOvers = sequencer.getBaseHandOverCount(0);
    if (appliedOnce && ov == prevOverrides && handOvers == seenHandOvers) return;
    // A parameter apply is writing the generators, or the message thread holds the pattern: try again next block (the pass
    // after the last assignment went is not done until its base pattern is in).
    bool applied = false;
    if (mu_core::trySpinLock(rhythm.voiceParamsLock))
    {
        applied = sequencer.tryUpdatePatternFromModulation(0, ov);
        mu_core::spinUnlock(rhythm.voiceParamsLock);
    }
    if (! applied)
        prevHadAssignments = true;
    else
    {
        publishOverrides(ov, hasAssignments);
        prevOverrides  = ov;
        appliedOnce    = true;
        seenHandOvers  = handOvers;
    }
}

//==============================================================================
// rt-ok-fn: session restore on the message thread; the rhythmsLock is the message-thread edit lock
bool MidiRhythmCore::restoreSession(const juce::String& xml, juce::String& error)
{
    bool ok = false;
    const juce::ScopedLock sl(rhythmsLock);

    // Down again on every exit, including after the final rebuild below.
    struct RestoreFlag
    {
        explicit RestoreFlag(std::atomic<bool>& f) : flag(f) { flag.store(true, std::memory_order_release); }
        ~RestoreFlag() { flag.store(false, std::memory_order_release); }
        std::atomic<bool>& flag;
    } restoreFlag(restoreInProgress);
    {
        mu_core::ScopedApvtsLoading guard(apvtsLoading);
        session::Identity identity;
        ok = session::restoreFromXmlString(xml, apvts, error, &identity);

        // An old state's rhythm name and colour are not parameters, so they go onto the Rhythm here.
        if (ok)
        {
            Rhythm& r = sequencer.getRhythm(0);
            if (identity.name.isNotEmpty())  r.name        = identity.name.toStdString();
            if (identity.colourIndex >= 0)   r.colourIndex = identity.colourIndex;
        }
    }
    // JUCE skips listener callbacks for unchanged values, so rebuild the rhythm from the parameters.
    syncRhythmFromApvts();

    // The modulators: the restored state's node, or none (an older session, or a mu-Clid Lite one) to clear them. The node is not
    // a parameter, so it leaves the live parameter tree once read; saveSession writes the current modulators fresh.
    if (ok)
    {
        const auto node = apvts.state.getChildWithName(kModulatorNode);
        rhythm.applyExtras(node);
        for (auto stale = apvts.state.getChildWithName(kModulatorNode); stale.isValid(); stale = apvts.state.getChildWithName(kModulatorNode))
            apvts.state.removeChild(stale, nullptr);
    }
    return ok;
}

// Audio thread: the overrides just applied, for the circle (the sequence lock's write side).
void MidiRhythmCore::publishOverrides(const mu_core::EuclidOverrides& ov, bool active) noexcept
{
    const mu_core::EuclidGenOverrides* const gens[3] = { &ov.a, &ov.b, &ov.c };
    uiOverridesSeq.fetch_add(1, std::memory_order_acq_rel);   // odd: a write is under way
    for (int k = 0; k < 3; ++k)
    {
        const auto& g = *gens[k];
        const int v[6] = { g.hits, g.rotate, g.prePad, g.postPad, g.insertStart, g.insertLength };
        for (int f = 0; f < 6; ++f)
            uiOverrides[(size_t) (k * 6 + f)].store(v[f], std::memory_order_relaxed);
    }
    uiOverridesActive.store(active, std::memory_order_relaxed);
    uiOverridesSeq.fetch_add(1, std::memory_order_release);   // even: the fields are a set again
}

// Message thread: a consistent copy of the published overrides (a read that overlapped a write is retried; after a few busy
// tries it returns false and the caller keeps its last drawing for this tick).
bool MidiRhythmCore::appliedOverrides(mu_core::EuclidOverrides& out, bool& active) const noexcept
{
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const uint32_t before = uiOverridesSeq.load(std::memory_order_acquire);
        if (before & 1u) continue;
        int v[18];
        for (int i = 0; i < 18; ++i) v[i] = uiOverrides[(size_t) i].load(std::memory_order_relaxed);
        const bool on = uiOverridesActive.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (uiOverridesSeq.load(std::memory_order_relaxed) != before) continue;
        mu_core::EuclidGenOverrides* const gens[3] = { &out.a, &out.b, &out.c };
        for (int k = 0; k < 3; ++k)
            *gens[k] = { v[k * 6], v[k * 6 + 1], v[k * 6 + 2], v[k * 6 + 3], v[k * 6 + 4], v[k * 6 + 5] };
        active = on;
        return true;
    }
    return false;
}

juce::String MidiRhythmCore::saveSession() const
{
    auto tree = apvts.copyState();
    for (auto stale = tree.getChildWithName(kModulatorNode); stale.isValid(); stale = tree.getChildWithName(kModulatorNode))
        tree.removeChild(stale, nullptr);
    juce::ValueTree node(kModulatorNode);
    rhythm.writeExtras(node);
    tree.appendChild(node, nullptr);
    return tree.toXmlString();
}

//==============================================================================
void MidiRhythmCore::parameterChanged(const juce::String& id, float v)
{
    // Raw characters throughout: this can run on the audio thread, where String work would allocate.
    const char* raw = id.toRawUTF8();
    const size_t prefixLen = std::strlen(kRhythmIdPrefix);

    if (std::strncmp(raw, kRhythmIdPrefix, prefixLen) == 0)
    {
        syncRhythmParam(raw + prefixLen);
        return;
    }
    if (id == kMasterLoopId)
        sequencer.setMasterLoopSteps(juce::jmin((int) v * 16, 256));   // 0 = free
}

// True on the message thread. With no MessageManager (a headless run) it is the thread that built
// the core, so a test cannot silently take the message-thread path from its "audio" thread.
bool MidiRhythmCore::isMessageThread() const
{
    const auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    return mm != nullptr ? mm->isThisTheMessageThread() : std::this_thread::get_id() == ownerThread;
}

// Binary search on raw characters: parameterChanged can run on the audio thread, where building a
// juce::String for the suffix or scanning the whole definition list is not wanted. -1 if unknown.
int MidiRhythmCore::findParamIndex(const char* suffix) const noexcept
{
    const auto* begin = suffixIndex.data();
    const auto* end   = begin + suffixIndexCount;
    const auto* it = std::lower_bound(begin, end, suffix,
                                      [](const SuffixIndex& e, const char* s) { return std::strcmp(e.suffix, s) < 0; });
    return (it != end && std::strcmp(it->suffix, suffix) == 0) ? it->index : -1;
}

// Marks the suffix's slot dirty; on the message thread it is applied at once.
void MidiRhythmCore::syncRhythmParam(const char* suffix)
{
    const int index = findParamIndex(suffix);
    if (index < 0) return;

    pendingDirty[(size_t) index].store(true, std::memory_order_release);

    if (isMessageThread())
        drainPendingParams();
}

// Copies the ring step counts the circle shows out of the Rhythm for the UI, so the audio thread
// never reads the Rhythm. Caller holds rhythmsLock (or is the constructor).
void MidiRhythmCore::publishStepCounts()
{
    const Rhythm& r = sequencer.getRhythm(0);
    rhythmPlayState.stepsA.store(juce::jmax(1, r.genA.steps), std::memory_order_relaxed);
    rhythmPlayState.stepsB.store(juce::jmax(1, r.genB.steps), std::memory_order_relaxed);
    rhythmPlayState.stepsC.store(juce::jmax(1, r.genC.steps), std::memory_order_relaxed);
}

// Message thread. Applies every queued change and the pattern rebuild together, so the generator
// fields never change under a rebuild. Lock order: rhythmsLock, then the sequencer's pattern lock.
// rt-ok-fn: runs from the message-thread timer, not from processBlock
void MidiRhythmCore::drainPendingParams()
{
    bool any = false;
    for (auto& dirty : pendingDirty)
        if (dirty.load(std::memory_order_relaxed)) { any = true; break; }
    if (! any) return;

    // Serialises against a restore or another drain; the audio thread does not take this lock.
    const juce::ScopedLock sl(rhythmsLock);
    Rhythm& r = sequencer.getRhythm(0);
    bool patternDirty = false;
    bool voiceDirty   = false;

    // Clear the flag first, then read the parameter: a change that lands after the clear re-raises it. The fields are written
    // under voiceParamsLock, which the audio thread's modulation pass tries before it reads the generators.
    mu_core::spinLock(r.voiceParamsLock);
    for (int i = 0; i < mu_core::kRhythmParamCount; ++i)
        if (pendingDirty[(size_t) i].exchange(false, std::memory_order_acq_rel) && rawParams[(size_t) i] != nullptr)
            mu_core::kRhythmParamDefs[i].apply(rawParams[(size_t) i]->load(), r, patternDirty, voiceDirty);
    mu_core::spinUnlock(r.voiceParamsLock);

    if (patternDirty)
    {
        if (apvtsLoading.load(std::memory_order_acquire))
            patternRebuildPending.store(true, std::memory_order_release);
        else
            sequencer.updatePattern(0);
    }

    // After the rebuild, which clamps the step counts to the cap: the ring must show the clamped value.
    publishStepCounts();
}

// rt-ok-fn: runs from the message-thread timer, not from processBlock
void MidiRhythmCore::servicePendingRebuild()
{
    drainPendingParams();

    if (! apvtsLoading.load(std::memory_order_acquire)
        && patternRebuildPending.exchange(false, std::memory_order_acq_rel))
    {
        const juce::ScopedLock sl(rhythmsLock);
        sequencer.updatePattern(0);
        publishStepCounts();
    }
}

// Rebuilds the rhythm from the current parameter values, whether or not parameterChanged fired.
void MidiRhythmCore::syncRhythmFromApvts()
{
    // The parameters are the truth now: drop queued changes (they would apply stale values), and clear
    // the rebuild request first so a change that lands during this rebuild survives for the next one.
    patternRebuildPending.store(false, std::memory_order_release);
    for (auto& dirty : pendingDirty)
        dirty.store(false, std::memory_order_release);

    const juce::ScopedLock sl(rhythmsLock);
    Rhythm& r = sequencer.getRhythm(0);
    bool patternDirty = false;
    bool voiceDirty   = false;

    mu_core::spinLock(r.voiceParamsLock);   // the modulation pass reads the generators under it
    for (int j = 0; j < mu_core::kRhythmParamCount; ++j)
        if (rawParams[(size_t) j] != nullptr)
            mu_core::kRhythmParamDefs[j].apply(rawParams[(size_t) j]->load(), r, patternDirty, voiceDirty);
    mu_core::spinUnlock(r.voiceParamsLock);

    sequencer.updatePattern(0);
    publishStepCounts();   // after the rebuild, which clamps the step counts to the cap
    sequencer.setMasterLoopSteps(juce::jmin((int) apvts.getRawParameterValue(kMasterLoopId)->load() * 16, 256));
}

// Mirrors the Rhythm's values into the parameters (used once, for the default rhythm).
void MidiRhythmCore::pushRhythmToApvts()
{
    mu_core::ScopedApvtsLoading guard(apvtsLoading);
    const Rhythm& r = sequencer.getRhythm(0);
    const juce::String prefix(kRhythmIdPrefix);

    for (int i = 0; i < mu_core::kRhythmParamCount; ++i)
    {
        const auto& def = mu_core::kRhythmParamDefs[i];
        if (auto* p = apvts.getParameter(prefix + def.suffix))
            p->setValueNotifyingHost(p->convertTo0to1(def.push(r)));
    }
}

} // namespace mu_clid_midi
