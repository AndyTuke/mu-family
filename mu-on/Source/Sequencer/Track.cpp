#include "Sequencer/Track.h"
#include "Persistence/TrackParams.h"      // the t{N}_ ids
#include "Modulation/LaneModulation.h"    // mu-core: mu_mod::resolveLane
#include "Audio/SpinLock.h"               // mu-core: spin lock helpers
#include "Modulation/ModulatorSerialise.h"  // mu-core: the modulators the base saves
#include "Persistence/PresetFiles.h"      // mu-core: enum names in saved data

#include <algorithm>
#include <limits>

// The Track layer's half of the render contract: the parameter binding and the per-block render that used to
// be mu-On's processor glue (the former GrooveVoices: engine ownership, modulation resolve, trigger, render).
// docs/mu-tronic/design.md 2.1.
namespace mu_on
{

namespace
{
    // A flat full-level envelope, one bar long: what a track that has not drawn one carries.
    void setDefaultEnvelope(ControlSequence& env)
    {
        env.mode           = ControlSequence::Mode::Smooth;
        env.polarity       = ControlSequence::Polarity::Unipolar;
        env.loopNoteValue  = NoteValue::Quarter;
        env.loopNoteMod    = NoteMod::None;
        env.loopMultiplier = 1;   // 1 beat (a quarter, times 1): the envelope cycles every beat
        env.curvePoints    = { { 0.0f, 1.0f }, { 1.0f, 1.0f } };
    }

    // The Rumble volume envelope — its length (note value × multiplier, as a modulator's Loop) and
    // curve points — as a <RumbleEnv> node.
    juce::ValueTree envelopeNode(const ControlSequence& env)
    {
        juce::ValueTree node("RumbleEnv");
        node.setProperty("loopNV",   mu_pp::enumName(mu_audio::kNoteValueNames, (int) env.loopNoteValue), nullptr);
        node.setProperty("loopMod",  mu_pp::enumName(mu_audio::kNoteModNames,   (int) env.loopNoteMod),   nullptr);
        node.setProperty("loopMult", env.loopMultiplier, nullptr);
        for (const auto& p : env.curvePoints)
        {
            juce::ValueTree pt("P");
            pt.setProperty("x", p.x, nullptr);
            pt.setProperty("y", p.y, nullptr);
            node.addChild(pt, -1, nullptr);
        }
        return node;
    }
}

Track::Track()
{
    setDefaultEnvelope(rumbleEnv);
}

void Track::resetRumbleEnv()
{
    mu_core::spinLock(rumbleEnvLock);
    setDefaultEnvelope(rumbleEnv);
    mu_core::spinUnlock(rumbleEnvLock);
}

bool Track::rumbleEnvIsDefault() const
{
    ControlSequence ref;
    setDefaultEnvelope(ref);
    mu_core::spinLock(rumbleEnvLock);
    bool same = rumbleEnv.loopNoteValue == ref.loopNoteValue && rumbleEnv.loopNoteMod == ref.loopNoteMod
             && rumbleEnv.loopMultiplier == ref.loopMultiplier && rumbleEnv.curvePoints.size() == ref.curvePoints.size();
    for (size_t i = 0; same && i < ref.curvePoints.size(); ++i)
        same = rumbleEnv.curvePoints[i].x == ref.curvePoints[i].x && rumbleEnv.curvePoints[i].y == ref.curvePoints[i].y;
    mu_core::spinUnlock(rumbleEnvLock);
    return same;
}

// A track saves its step row always (the row is kept when the engine changes) and its Rumble envelope
// only when it differs from the default.
void Track::writeExtras(juce::ValueTree& node) const
{
    node.appendChild(row.serialise(slot), nullptr);
    if (! rumbleEnvIsDefault())
    {
        mu_core::spinLock(rumbleEnvLock);
        node.appendChild(envelopeNode(rumbleEnv), nullptr);
        mu_core::spinUnlock(rumbleEnvLock);
    }
    Layer::writeExtras(node);
}

bool Track::isValidDest(const std::string& id) const { return isValidEngineDest(engineSetting(), id); }

// An absent <Track> clears the row and an absent envelope puts the default back, so a sparse or older
// node never leaves the previous tenant's data behind.
// rt-ok-fn: preset and state restore, message thread only
void Track::applyExtras(const juce::ValueTree& node)
{
    row.deserialise(node.getChildWithName("Track"));

    const auto env = node.getChildWithName("RumbleEnv");
    std::vector<ControlSequence::CurvePoint> pts;
    for (int i = 0; i < env.getNumChildren(); ++i)
    {
        const auto p = env.getChild(i);
        ControlSequence::CurvePoint cp;
        cp.x = (float) p.getProperty("x", 0.0f);
        cp.y = (float) p.getProperty("y", 0.0f);
        pts.push_back(cp);
    }
    if (pts.size() < 2)
        resetRumbleEnv();
    else
    {
        mu_core::spinLock(rumbleEnvLock);
        rumbleEnv.curvePoints    = std::move(pts);
        rumbleEnv.loopNoteValue  = (NoteValue) mu_pp::readEnumIndex(env, "loopNV",  mu_audio::kNoteValueNames, (int) NoteValue::Quarter);
        rumbleEnv.loopNoteMod    = (NoteMod)   mu_pp::readEnumIndex(env, "loopMod", mu_audio::kNoteModNames,   (int) NoteMod::None);
        rumbleEnv.loopMultiplier = juce::jmax(1, (int) env.getProperty("loopMult", 1));
        mu_core::spinUnlock(rumbleEnvLock);
    }
    Layer::applyExtras(node);
}

Track::~Track() = default;

void Track::prepare(double sampleRate, int blockSize)
{
    const juce::ScopedLock sl(engineBuild);
    preparedRate  = sampleRate > 0.0 ? sampleRate : 44100.0;
    preparedBlock = juce::jmax(1, blockSize);
    silence.setSize(2, preparedBlock);
    silence.clear();
    rumbleCurve.assign((size_t) (preparedBlock / RumbleEngine::kEnvPiece + 1), 1.0f);
    fadeSamples = juce::jmax(1, (int) (0.005 * preparedRate));
    stopLeft = 0;
    tailScratch.setSize(2, preparedBlock);
    tailScratch.clear();
    for (auto& e : engines)
        if (e != nullptr) e->prepare(preparedRate, preparedBlock);
    drumFilter.prepare(preparedRate, preparedBlock, 2);
    insert.prepare(preparedRate, preparedBlock);
    insert.setSlotIndex(slot);
    // The next rendered block starts from silence and resolves its engine afresh (no held C12 values).
    parked  = true;
    current = -1;
    lastResolved.reset();
}

void Track::bindParams(juce::AudioProcessorValueTreeState& apvts, int s)
{
    seed ^= (uint32_t) (s + 1) * 0x9E3779B1u;
    engineRow   = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "eng")), this);
    sourceRow   = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "src")), this);
    bassWaveRow = mu_core::ParamBinding(apvts.getRawParameterValue(engineParamId(s, EngineType::Bass, "wave")), this);   // a choice, not a target
    algoRow     = mu_core::ParamBinding(apvts.getRawParameterValue(engineParamId(s, EngineType::FmPerc, "algo")), this);   // a choice, not a target
    chordWaveRow = mu_core::ParamBinding(apvts.getRawParameterValue(engineParamId(s, EngineType::Chord, "wave")), this);   // a choice, not a target
    kickFineRow = mu_core::ParamBinding(apvts.getRawParameterValue(engineParamId(s, EngineType::Kick, "fine")), this);   // not targets
    bassFineRow = mu_core::ParamBinding(apvts.getRawParameterValue(engineParamId(s, EngineType::Bass, "fine")), this);
    bassFilterTypeRow = mu_core::ParamBinding(apvts.getRawParameterValue(engineParamId(s, EngineType::Bass, "ftype")), this);   // a choice, not a target
    rootRow     = mu_core::ParamBinding(apvts.getRawParameterValue(kRootParamId), this);    // global; null where the host has none
    scaleRow    = mu_core::ParamBinding(apvts.getRawParameterValue(kScaleParamId), this);
    insAlgoRow  = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "drvChar")), this);
    insSyncRow  = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "insSync")), this);
    for (int k = 0; k < VoiceParams::kInsertSlotCount; ++k)
        insParamRow[k] = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "insP" + juce::String(k + 1))), this);
    probRow     = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "prob")), this);
    speedRow    = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "speed")), this);
    modeRow     = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "mode")), this);
    seqBarsRow  = mu_core::ParamBinding(apvts.getRawParameterValue(kSeqBarsParamId), this);     // global; null where the host has none
    seqResetRow = mu_core::ParamBinding(apvts.getRawParameterValue(kSeqResetParamId), this);
    swingRow    = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "swing")), this);
    accentRow   = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "accent")), this);
    ghostRow    = mu_core::ParamBinding(apvts.getRawParameterValue(layerParamId(s, "ghost")), this);
    for (auto kind : { EngineType::Kick, EngineType::Hat, EngineType::Snare, EngineType::FmPerc })   // a choice and two knobs each, not targets
    {
        const auto k = (size_t) toIndex(kind);
        filterTypeRow[k] = mu_core::ParamBinding(apvts.getRawParameterValue(engineParamId(s, kind, "ftype")), this);
        filterCutRow[k]  = mu_core::ParamBinding(apvts.getRawParameterValue(engineParamId(s, kind, "fcut")), this);
    }
    jassert(engineRow.isBound() && sourceRow.isBound() && bassWaveRow.isBound() && algoRow.isBound() && swingRow.isBound() && accentRow.isBound());   // an id drift from the layout (debug)
    lastResolved.reset();   // values held for C12 belong to the slot bound before

    // Every engine's modulation inputs for this slot, in its target table's order (the order setParams takes).
    for (int e = 0; e < kNumEngineTypes; ++e)
    {
        int n = 0;
        const ModDestEntry* t = destsForEngine(engineFromIndex(e), n);
        auto& L = mods[(size_t) e];
        L.count = n;
        L.map.reserve((size_t) n);
        for (int i = 0; i < n; ++i)
        {
            const auto id = mu_mod::paramIdFor(layerParamPrefix(s), s, t[i].param);   // a pan or send is the mixer strip's parameter
            L.ids[(size_t) i]    = t[i].id;
            L.atoms[(size_t) i]  = apvts.getRawParameterValue(id);
            jassert(L.atoms[(size_t) i] != nullptr);   // a target whose parameter drifted from the layout
            L.ranges[(size_t) i] = apvts.getParameterRange(id);
            L.map.emplace(std::string_view(t[i].id), 0.0f);   // pre-insert: the audio thread only overwrites
        }
    }
}

void Track::completeSetup(juce::AudioProcessorValueTreeState& apvts, int s)
{
    // A locked track's parameter is a record of its engine: write it so the saved rows and a saved .muTrack
    // name the right engine. engineSetting() already ignores it, so this is not what makes the track run it.
    if (engineLocked)
        if (auto* p = apvts.getParameter(layerParamId(s, "eng")))
            if (juce::roundToInt(p->convertFrom0to1(p->getValue())) != toIndex(lockedEngine))
                p->setValueNotifyingHost(p->convertTo0to1((float) toIndex(lockedEngine)));
    syncEngine();   // the engines the track needs, built and prepared now
}

int Track::typeId() const
{
    return (int) layerTypeOf(engineSetting());
}

EngineType Track::engineSetting() const noexcept
{
    if (engineLocked) return lockedEngine;   // the parameter is only a record on a locked track
    return engineFromIndex(juce::roundToInt(engineRow.load(0.0f)));
}

// rt-ok-fn: engine swap on the message thread under engineBuild; the audio thread never calls it
bool Track::syncEngine()
{
    // Message thread. prepare (the host's thread, not processing) and this never overlap.
    const juce::ScopedLock sl(engineBuild);
    const int want = toIndex(engineSetting());
    auto needed = [this, want](int e) { return ! engineLocked || e == want; };

    // Phase 1: the missing engines, built and prepared outside the audio thread's lock.
    std::array<std::unique_ptr<TrackEngine>, kNumEngineTypes> built;
    bool change = false;
    for (int e = 0; e < kNumEngineTypes; ++e)
    {
        if (needed(e) && engines[(size_t) e] == nullptr)
        {
            built[(size_t) e] = std::make_unique<TrackEngine>(engineFromIndex(e));
            built[(size_t) e]->prepare(preparedRate, preparedBlock);
            change = true;
        }
        change = change || (! needed(e) && engines[(size_t) e] != nullptr);
    }
    if (! change) return false;

    // Phase 2: pointer moves only, under the lock the audio thread holds for at most one call of this track's
    // render. The engines taken out land in `built` and are freed below, here on the message thread.
    unsigned mask = 0;
    mu_core::spinLock(engineLock);
    for (int e = 0; e < kNumEngineTypes; ++e)
    {
        if (needed(e) && engines[(size_t) e] == nullptr) std::swap(engines[(size_t) e], built[(size_t) e]);
        else if (! needed(e))                            std::swap(engines[(size_t) e], built[(size_t) e]);
        if (engines[(size_t) e] != nullptr) mask |= 1u << (unsigned) e;
    }
    heldMask.store(mask, std::memory_order_release);
    mu_core::spinUnlock(engineLock);
    return true;
}

void Track::resetEngines() noexcept
{
    for (auto& e : engines)
        if (e != nullptr) e->reset();
    stopLeft = 0;
    insertTail = 0;
    insert.reset();   // a stop or an engine change also ends the insert's tail
    drumFilter.reset();
    drumEnvAge = 1 << 30;
}

void Track::resetEngineToPrepared() noexcept
{
    // Under layersLock (the edit's order: layersLock, then engineBuild); no block renders the track meanwhile.
    const juce::ScopedLock sl(engineBuild);
    for (auto& e : engines)
        if (e != nullptr) e->resetToPrepared();
    current = -1;
    lastResolved.reset();
}

float Track::getModLive(EngineType e, int dest) const noexcept
{
    if (dest < 0 || dest >= kMaxDests) return std::numeric_limits<float>::quiet_NaN();
    // Acquire pairs with the release store of the tag in resolve(): the values read below are at least as new
    // as the block that published this engine.
    if (modLiveEngine.load(std::memory_order_acquire) != toIndex(e)) return std::numeric_limits<float>::quiet_NaN();
    return modLive[(size_t) dest].load(std::memory_order_relaxed);
}

// The drum and percussion filter on the block just rendered: LP12, HP12, BP12 or Notch12 at the cutoff and resonance this
// block resolved, the cutoff moved by an AD envelope that every step restarts (Depth octaves up or down at full). The block runs
// in short pieces so the envelope moves inside it. An LP12 at the top of the range with no depth is the open position and skips
// the filter.
void Track::applyDrumFilter(juce::AudioBuffer<float>& out, int n, int e) noexcept
{
    const auto k = (size_t) e;
    if (! filterCutRow[k].isBound()) return;   // not a drum or percussion engine
    constexpr int kIdle = 1 << 30, kSub = 32;
    const int type = juce::jlimit(0, decltype(drumFilter)::kNumFilterAlgos - 1, filterTypeNow);
    const float cut = juce::jlimit(20.0f, 20000.0f, filterNow[0]);
    const float depthOct = filterNow[4] * kDrumFilterEnvOctaves;
    if (type == 0 && cut >= 19990.0f && std::abs(depthOct) < 0.01f) { drumEnvAge = kIdle; return; }

    const float atkSamples = juce::jmax(1.0f, filterNow[2] * 0.001f * (float) preparedRate);
    const float decSamples = juce::jmax(1.0f, filterNow[3] * 0.001f * (float) preparedRate);
    drumFilter.setType(type);
    drumFilter.setResonance(filterNow[1]);

    const int nch = juce::jmin(2, out.getNumChannels());
    float* chans[2] = { out.getWritePointer(0), nch > 1 ? out.getWritePointer(1) : nullptr };
    for (int pos = 0; pos < n; pos += kSub)
    {
        const int len = juce::jmin(kSub, n - pos);
        for (int t = 0; t < drumTrigCount; ++t)
            if (drumTrigOffsets[t] >= pos && drumTrigOffsets[t] < pos + len) drumEnvAge = 0;   // a step fired in this piece
        float env = 0.0f;
        if (drumEnvAge < kIdle)
        {
            const float age = (float) drumEnvAge;
            env = age < atkSamples ? age / atkSamples : std::exp(-4.6f * (age - atkSamples) / decSamples);   // linear attack, exponential decay (-40 dB over the decay time)
            if (age >= atkSamples && env < 0.002f) { env = 0.0f; drumEnvAge = kIdle; }
            else drumEnvAge = juce::jmin(kIdle - 1, drumEnvAge + len);
        }
        drumFilter.setCutoff(juce::jlimit(20.0f, 20000.0f, cut * std::exp2(depthOct * env)));
        juce::AudioBuffer<float> piece(chans, nch, pos, len);   // a view of this piece: no allocation
        drumFilter.process(piece, len, nch);
    }
}

// The engine's parameters through the track's modulation matrix (the shared range-based resolve: proportion
// seed, try-locked matrix, back to parameter units), then published for the knobs' live arcs.
void Track::resolve(int e, double beat, float* outValues, const mu_core::LockSeed* lock) noexcept
{
    auto& L = mods[(size_t) e];
    const bool resolved = mu_mod::resolveLane(this, beat, L.count, L.ids.data(), L.atoms.data(), L.ranges.data(), L.map, outValues, lock);

    // A block that misses the matrix lock (the message thread is editing this track's modulators) holds the last
    // values resolved for this engine, so no target snaps back to its unmodulated knob for a block (C12). Before
    // the engine's first resolve it takes the unmodulated values, as a miss always did.
    if (lastResolvedEngine != e) lastResolved.reset();
    lastResolved.apply(resolved, outValues, (std::size_t) L.count);
    lastResolvedEngine = e;

    // The last eleven targets of every engine's table (Level, Pan, Insert P1..P4, the three sends, Fill, Play Mode): the track's Level and
    // insert knobs for this block's render, the mixer strip's Pan and sends for the host, Fill and Play Mode for the step clock.
    levelNow = outValues[L.count - 11];
    // A drum or percussion table has six rows before those eleven: the filter's Cutoff, Resonance, Env Attack, Env Decay and
    // Env Depth, then the Ghost level (see MuOnModDest.h). Any other engine has no ghosts and no drum filter.
    const bool drum = filterCutRow[(size_t) e].isBound();
    if (drum) for (int k = 0; k < 5; ++k) filterNow[k] = outValues[L.count - 17 + k];
    if (drum || e == toIndex(EngineType::Chord)) ghostNow = juce::jlimit(0.0f, 1.0f, outValues[L.count - 12]);   // a Chord has ghosts too
    for (int k = 0; k < VoiceParams::kInsertSlotCount; ++k) insertNow[k] = outValues[L.count - 9 + k];
    stripMod.publish(outValues[L.count - 10], outValues[L.count - 5], outValues[L.count - 4], outValues[L.count - 3]);
    fillModNow.store(outValues[L.count - 2] >= 0.5f, std::memory_order_relaxed);   // modulated Fill: on while the target is half or more
    modeNow.store(juce::jlimit(0, 2, juce::roundToInt(outValues[L.count - 1])), std::memory_order_relaxed);   // modulated Play Mode: the nearest of the three

    for (int k = 0; k < L.count; ++k)
        modLive[(size_t) k].store(outValues[k], std::memory_order_relaxed);
    modLiveEngine.store(e, std::memory_order_release);   // after the values: the tag publishes them
}

// The Rumble envelope level (0..1) at `beat`, evaluated under its try-lock; on contention with a UI edit, the
// last value stands.
float Track::evaluateRumbleEnv(double beat, double beatsPerSample, int n) noexcept
{
    const int pieces = juce::jmin((int) rumbleCurve.size(), (n + RumbleEngine::kEnvPiece - 1) / RumbleEngine::kEnvPiece);
    std::fill_n(rumbleCurve.begin(), pieces, lastRumbleEnv);
    float first = lastRumbleEnv;
    if (mu_core::trySpinLock(rumbleEnvLock))
    {
        auto level = [this](double at) { return juce::jlimit(0.0f, 1.0f, rumbleEnv.evaluate(at) * 0.01f); };
        first = level(beat);
        for (int k = 0; k < pieces; ++k)
            lastRumbleEnv = rumbleCurve[(size_t) k] = level(beat + beatsPerSample * (double) ((k + 1) * RumbleEngine::kEnvPiece));
        mu_core::spinUnlock(rumbleEnvLock);
    }
    return first;
}

// One step's length in beats: the Speed choice (an index into the repeat rates: 1/4 .. 1/64, 1/16 by default).
double Track::stepBeatsNow() const noexcept
{
    return step_repeats::rateBeats(juce::roundToInt(speedRow.load((float) step_repeats::kDefaultRate)));
}

ClockSetup Track::clockSetupNow() const noexcept
{
    ClockSetup c;
    c.stepBeats  = stepBeatsNow();
    c.resetBeats = juce::jmax(0.0f, seqResetRow.load(0.0f)) * 4.0;   // the Reset is in bars of four beats
    c.mode       = modeNow.load(std::memory_order_relaxed);
    c.seed       = seed;
    return c;
}

// This block's step clock setup, and the row held to the sequence's length (a layer cannot be longer than the sequence).
void Track::applyClockSetup() noexcept
{
    row.setStepCap(seqBarsRow.isBound() ? juce::jlimit(1, 8, juce::roundToInt(seqBarsRow.load(1.0f))) * StepRow::kNumSteps : StepRow::kMaxSteps);
    clock.setup(clockSetupNow());
}

// The row follows the track's own groove rows (swing, accent), then (while playing) its clock fires the steps of this call into the
// engine (`fireInto` null: the clock only keeps step, nothing sounds). A Rumble's row does not step.
void Track::clockRow(const mu_core::RenderContext& ctx, TrackEngine* fireInto, int e, int n) noexcept
{
    row.setGroove(swingRow.load(0.0f), accentRow.load(1.0f));
    applyClockSetup();
    row.setGhostLevel(filterCutRow[(size_t) e].isBound() || e == toIndex(EngineType::Chord) ? ghostNow : ghostRow.load(0.35f));
    if (! ctx.playing) { numPendingRepeats = 0; return; }
    if (ctx.justStarted) { clock.seek(ctx.startBeat); numPendingRepeats = 0; }   // the step the transport starts in fires, even on a quick replay
    if (fireInto != nullptr && e != toIndex(EngineType::Rumble)) fireRepeats(ctx, fireInto, n);   // repeats owed by steps that fired earlier
    clock.processSpan(row, ctx.startBeat, n, ctx.beatsPerSample, row.swingAmount(), row.accentVelocity(),
                      [this, fireInto, e, fill = ctx.fill != 0 || fillModNow.load(std::memory_order_relaxed), startBeat = ctx.startBeat, beatsPerSample = ctx.beatsPerSample](const StepEvent& ev)
                      {
                          if (fireInto == nullptr || e == toIndex(EngineType::Rumble)) return;
                          if (! stepPlays(ev.step, ev.pass, fill)) return;   // the loop, condition and probability draw of this pass
                          // A step with repeats plays its first hit at the Fade's start level and holds it no longer than the gap to the next.
                          float firstVelocity = ev.velocity;
                          int firstGate = ev.gateSamples;
                          if (ev.repeats > 0)
                          {
                              firstVelocity *= step_repeats::gain(0, ev.repeats, ev.repeatFade);
                              const int gap = (int) (ev.repeatBeats / beatsPerSample * 0.9);
                              if (firstGate > 0) firstGate = juce::jmin(firstGate, gap);
                          }
                          queueTrigger(firstVelocity, ev.offset, ev.open, ev.tied, firstGate, ev.semitones, ev.chord);
                          if (ev.repeats > 0) scheduleRepeats(ev, startBeat + (double) ev.offset * beatsPerSample);
                          if (drumTrigCount < 16) drumTrigOffsets[drumTrigCount++] = ev.offset;   // the filter envelope restarts here
                          triggers.fetch_add(1, std::memory_order_relaxed);
                      });
    if (fireInto != nullptr && e != toIndex(EngineType::Rumble)) fireRepeats(ctx, fireInto, n);   // repeats a step planned inside this very block
}

// The first step that plays in this block, found on a copy of the clock (the real one moves when clockRow fires the steps), with the
// same checks the firing makes. A modulated Fill is last block's value here, as the modulation has not resolved yet.
int Track::peekFiringStep(const mu_core::RenderContext& ctx, int e, int n) const noexcept
{
    if (! ctx.playing || e == toIndex(EngineType::Rumble)) return -1;
    const StepClock& probe = clock;   // the clock holds no position, so a look ahead changes nothing
    int found = -1;
    const bool fill = ctx.fill != 0 || fillModNow.load(std::memory_order_relaxed);
    probe.processSpan(row, ctx.startBeat, n, ctx.beatsPerSample, row.swingAmount(), row.accentVelocity(),
                      [&](const StepEvent& ev) { if (found < 0 && stepPlays(ev.step, ev.pass, fill)) found = ev.step; });
    return found;
}

bool Track::stepPlays(int step, long long pass, bool fill) const noexcept
{
    if (! StepClock::loopPlays(row, step, pass)) return false;
    // The condition: Fill needs the button held, NotFill needs it up; Pre / NotPre look at whether the step before it played.
    switch (row.stepCondition(step))
    {
        case StepRow::kCondFill:   if (! fill) return false; break;
        case StepRow::kCondNotFill: if (fill) return false; break;
        case StepRow::kCondPre:    if (! previousPlayed(step, pass, fill)) return false; break;
        case StepRow::kCondNotPre: if (previousPlayed(step, pass, fill)) return false; break;
        default: break;
    }
    // The layer's Probability (percent) multiplies the step's own to give the chance the note plays.
    const float chance = juce::jlimit(0.0f, 1.0f, probRow.load(100.0f) * 0.01f) * (float) row.stepProb(step) * 0.01f;
    if (chance >= 1.0f) return true;
    // A cheap integer hash (a finalizer in the style of lowbias32) of seed, pass and step, mapped to 0..1.
    uint32_t x = seed ^ (uint32_t) (pass * 2654435761ll) ^ ((uint32_t) step * 0x9E3779B9u);
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return (float) (x >> 8) * (1.0f / 16777216.0f) < chance;
}

// The repeats of a step that has just fired: each is a retrigger of the same note, planned at the step's rate up to the next step
// that is on, at the level the Fade gives it. A full list drops the extras.
void Track::scheduleRepeats(const StepEvent& ev, double firstBeat) noexcept
{
    double beats[step_repeats::kMaxRepeats];
    const int planned = step_repeats::plan(firstBeat, ev.repeats, ev.repeatBeats, ev.limitBeat, beats);
    for (int k = 1; k <= planned && numPendingRepeats < (int) pendingRepeats.size(); ++k)
    {
        auto& p = pendingRepeats[(size_t) numPendingRepeats++];
        p.beat = beats[k - 1];
        p.hit = k;
        p.ev = ev;
    }
}

// Plays the repeats whose beat falls in this block (a retrigger: not tied), and forgets any the transport has already passed.
void Track::fireRepeats(const mu_core::RenderContext& ctx, TrackEngine* fireInto, int n) noexcept
{
    const double start = ctx.startBeat, end = start + ctx.beatsPerSample * (double) n;
    for (int i = 0; i < numPendingRepeats;)
    {
        auto& p = pendingRepeats[(size_t) i];
        if (p.beat >= end) { ++i; continue; }
        if (p.beat >= start - 1.0e-9)
        {
            const int offset = juce::jlimit(0, juce::jmax(0, n - 1), (int) std::round((p.beat - start) / ctx.beatsPerSample));
            const float velocity = p.ev.velocity * step_repeats::gain(p.hit, p.ev.repeats, p.ev.repeatFade);
            int gate = p.ev.gateSamples;
            if (gate > 0) gate = juce::jmin(gate, (int) (p.ev.repeatBeats / ctx.beatsPerSample * 0.9));
            juce::ignoreUnused(fireInto);   // non-null: this call sounds (the hit is queued for renderWithTriggers)
            queueTrigger(velocity, offset, p.ev.open, false, gate, p.ev.semitones, p.ev.chord);
            if (drumTrigCount < 16) drumTrigOffsets[drumTrigCount++] = offset;   // the filter envelope restarts here too
            triggers.fetch_add(1, std::memory_order_relaxed);
        }
        pendingRepeats[(size_t) i] = pendingRepeats[(size_t) --numPendingRepeats];   // played, or already past: drop it
    }
}

void Track::queueTrigger(float velocity, int offset, bool open, bool tied, int gate, float semitones, const ChordHit& chord) noexcept
{
    if (numQueuedTriggers >= (int) queuedTriggers.size()) return;
    queuedTriggers[(size_t) numQueuedTriggers++] = { offset, velocity, open, tied, gate, semitones, chord };
}

// The engine's block in pieces split at each queued hit, in time order: the voice sounds up to the hit's sample, then is
// triggered at the start of the next piece. A stable sort keeps the firing order of hits on the same sample (the last wins).
void Track::renderWithTriggers(TrackEngine& eng, juce::AudioBuffer<float>& out, int n) noexcept
{
    for (int i = 1; i < numQueuedTriggers; ++i)   // insertion sort by offset: a handful of entries
        for (int j = i; j > 0 && queuedTriggers[(size_t) j - 1].offset > queuedTriggers[(size_t) j].offset; --j)
            std::swap(queuedTriggers[(size_t) j - 1], queuedTriggers[(size_t) j]);

    const int chs = out.getNumChannels();
    int pos = 0;
    auto renderSpan = [&](int from, int to)
    {
        if (to <= from) return;
        juce::AudioBuffer<float> view(out.getArrayOfWritePointers(), chs, from, to - from);   // a view: no allocation
        eng.render(view, to - from, silence, false);
    };
    for (int k = 0; k < numQueuedTriggers; ++k)
    {
        const auto& q = queuedTriggers[(size_t) k];
        const int at = juce::jlimit(0, juce::jmax(0, n - 1), q.offset);
        renderSpan(pos, at);
        pos = juce::jmax(pos, at);
        eng.trigger(q.velocity, 0, q.open, q.tied, q.gate, q.semitones, &q.chord);
    }
    renderSpan(pos, n);
    numQueuedTriggers = 0;
}

bool Track::previousPlayed(int step, long long pass, bool fill) const noexcept
{
    const int length = row.numSteps();
    for (int back = 1; back <= length; ++back)
    {
        int s = step - back;
        long long p = pass;
        if (s < 0) { s += length; p -= 1; }   // the row wrapped: the same step of the pass before
        if (! row.isOn(s)) continue;
        const int cond = row.stepCondition(s);
        if (cond == StepRow::kCondPre || cond == StepRow::kCondNotPre) continue;   // a Pre never decides another Pre
        return stepPlays(s, p, fill);
    }
    return false;
}

// None still runs for a tenth of a second after an effect, so the processor crossfades from it instead of cutting it.
void Track::applyInsert(juce::AudioBuffer<float>& out, int n, double bpm, int algo) noexcept
{
    if (algo > 0)            insertTail = (int) (0.1 * preparedRate);
    else if (insertTail > 0) insertTail -= n;
    else                     { insert.beenDry(); return; }
    VoiceParams vp;
    vp.insertAlgo = algo;
    vp.insertSync = insertSyncNow;
    for (int k = 0; k < VoiceParams::kInsertSlotCount; ++k) vp.insertParam[k] = insertNow[k];
    insert.setTempo(bpm);
    insert.process(out, n, juce::jmin(2, out.getNumChannels()), vp);
}

// The engine the track has just left, for up to 5 ms at the settings it last had, fading out into tailScratch. Returns its length.
int Track::renderOldEngineTail(int n, double bpm) noexcept
{
    TrackEngine* old = current >= 0 ? engines[(size_t) current].get() : nullptr;
    if (old == nullptr) return 0;
    const int len = juce::jmin(n, fadeSamples, tailScratch.getNumSamples());
    juce::AudioBuffer<float> tail(tailScratch.getArrayOfWritePointers(), 2, 0, len);
    tail.clear();
    old->render(tail, len, silence, false);
    drumTrigCount = 0;
    applyDrumFilter(tail, len, current);
    applyInsert(tail, len, bpm, insertAlgoNow);
    tail.applyGainRamp(0, len, lastLevel, 0.0f);
    return len;
}

void Track::render(const mu_core::RenderContext& ctx, juce::AudioBuffer<float>& out, int n)
{
    const int e = toIndex(engineSetting());

    // Engines are installed by the message thread under this lock; a miss (an install is running) renders the
    // track silent for this call. An unlocked track holds all five, so the engine the parameter names is always
    // there, in the same block it is named; only a locked track whose single engine is not yet the named one
    // (a change from another thread waits for the message thread to build it) is silent. The row keeps step.
    if (! mu_core::trySpinLock(engineLock)) { clockRow(ctx, nullptr, e, n); return; }
    TrackEngine* eng = engines[(size_t) e].get();
    if (eng == nullptr)
    {
        clockRow(ctx, nullptr, e, n);
        mu_core::spinUnlock(engineLock);
        return;
    }

    // Phase 1: a slot that has just gone live (or was prepared since) starts from silence, so a tail left by
    // an earlier state (a sustaining bass has no note-off) never resumes; an engine change fades the old one out.
    // Both silence every engine the track holds, as the per-slot engines' reset always did.
    if (parked) { resetEngines(); current = -1; lastResolved.reset(); activeLockStep = -1; modeNow.store(juce::jlimit(0, 2, juce::roundToInt(modeRow.load(0.0f))), std::memory_order_relaxed); parked = false; }   // the first block's look-ahead plays the parameter's mode
    int oldTail = 0;
    if (current != e) { oldTail = renderOldEngineTail(n, ctx.bpm); resetEngines(); current = e; }

    // Phase 2: this block's parameters through the modulation matrix, at the call's beat.
    // A step that fires in this block sets which locks apply (an unlocked one ends the previous lock's tail); with none firing the
    // last one holds. A stopped transport goes back to the track's own values.
    applyClockSetup();
    if (! ctx.playing || ctx.justStopped || ctx.stoppedUnrendered) activeLockStep = -1;
    if (const int firing = peekFiringStep(ctx, e, n); firing >= 0) activeLockStep = firing;
    mu_core::LockSeed lockSeed;
    if (activeLockStep >= 0 && row.lockCount(activeLockStep) > 0)
    {
        lockSeed.load(row.stepLocks(activeLockStep), (unsigned) e, mods[(size_t) e].count);
        lockSeed.modulate = row.lockModulated(activeLockStep);
    }
    float p[kMaxDests] {};
    resolve(e, ctx.startBeat, p, lockSeed.mask != 0 ? &lockSeed : nullptr);
    const bool rumble = e == toIndex(EngineType::Rumble);
    // The engine's own choice row: the Bass or Chord wave, or the FM Perc algorithm (none is a modulation target).
    const int engineChoice = juce::roundToInt(e == toIndex(EngineType::FmPerc) ? algoRow.load(0.0f)
                                              : e == toIndex(EngineType::Chord) ? chordWaveRow.load(0.0f) : bassWaveRow.load(0.0f));
    TuneLock lock;
    if (rootRow.isBound())  lock.root  = juce::jlimit(0, 11, juce::roundToInt(rootRow.load(0.0f)));
    if (scaleRow.isBound()) lock.scale = mu_audio::clampScaleIndex(juce::roundToInt(scaleRow.load(0.0f)));
    lock.kickFineCents = kickFineRow.load(0.0f);
    lock.bassFineCents = bassFineRow.load(0.0f);
    lock.bassFilterType = juce::roundToInt(bassFilterTypeRow.load(0.0f));
    eng->setParams(p, engineChoice, ctx.bpm, rumble ? evaluateRumbleEnv(ctx.startBeat, ctx.playing ? ctx.beatsPerSample : 0.0, n) : 1.0f, lock);
    if (rumble) eng->setRumbleEnvCurve(rumbleCurve.data());

    // Phase 3: the stop edge silences the voice (a sustaining bass has no note-off) over 5 ms, finished in phase 7. A stop
    // hidden in blocks that rendered nothing arrives as stoppedUnrendered: the transport has restarted since, as it can
    // inside the fade, and the new notes start from silence at once.
    if (ctx.stoppedUnrendered || (ctx.playing && stopLeft > 0)) resetEngines();
    else if (ctx.justStopped) stopLeft = fadeSamples;

    // Phase 4: the row's steps in this call trigger the engine (before the render, so a step sounds in its own block).
    drumTrigCount = 0;
    numQueuedTriggers = 0;
    clockRow(ctx, eng, e, n);

    // Phase 5: the engine's block. A Rumble processes its source track's block (a priority-0 peer, post-insert and
    // pre-strip); a source that is not a live non-Rumble track (out of range, itself, another Rumble) is silence.
    if (rumble)
    {
        const int src = juce::roundToInt(sourceRow.load(0.0f));
        const auto* peer = src != ctx.slot ? ctx.peer(src) : nullptr;
        if (peer != nullptr)
        {
            float* chans[2] = { const_cast<float*>(peer->channel[0]), const_cast<float*>(peer->channel[1]) };
            sourceView.setDataToReferTo(chans, 2, 0, n);   // a view of the peer's scratch: no allocation
            eng->render(out, n, sourceView, true);
        }
        else
            eng->render(out, n, silence, false);
    }
    else
        renderWithTriggers(*eng, out, n);
    filterTypeNow = juce::roundToInt(filterTypeRow[(size_t) e].load(0.0f));
    applyDrumFilter(out, n, e);   // a Kick, Hat, Snare or FM Perc through its filter (open: untouched)

    // Phase 6: the track's insert effect on the block just rendered (None skips it).
    insertAlgoNow = juce::roundToInt(insAlgoRow.load(0.0f));
    insertSyncNow = insSyncRow.load(0.0f) > 0.5f;
    applyInsert(out, n, ctx.bpm, insertAlgoNow);

    // The track's Level, ramped across the block from where the last one ended (unity leaves the block untouched).
    if (levelNow != 1.0f || lastLevel != 1.0f)
        for (int c = 0; c < juce::jmin(2, out.getNumChannels()); ++c) out.applyGainRamp(c, 0, n, lastLevel, levelNow);
    lastLevel = levelNow;

    // Phase 7: the fades that stand in for a hard cut, each after its own Level.
    if (stopLeft > 0)
    {
        const int len = juce::jmin(n, stopLeft);
        const float from = (float) stopLeft / (float) fadeSamples, to = (float) (stopLeft - len) / (float) fadeSamples;
        for (int c = 0; c < out.getNumChannels(); ++c)
        {
            out.applyGainRamp(c, 0, len, from, to);
            if (len < n) out.clear(c, len, n - len);
        }
        stopLeft -= len;
        if (stopLeft == 0) resetEngines();
    }
    for (int c = 0; oldTail > 0 && c < juce::jmin(2, out.getNumChannels()); ++c) out.addFrom(c, 0, tailScratch, c, 0, oldTail);

    mu_core::spinUnlock(engineLock);
}

// The tail of a track that left its slot (docs/mu-tronic/design.md 2.1.11 point 3). It reads no parameter: the
// engine of the last rendered block (`current`, audio-thread state) still holds the parameters it was given, and
// is rendered with no trigger and no setParams, so a ringing voice or reverb dies away under the bin's fade.
bool Track::renderRetiring(const mu_core::RenderContext& ctx, juce::AudioBuffer<float>& out, int n, mu_core::RetireState& rs)
{
    if (current < 0) return false;   // never rendered live: nothing can sound
    if (! mu_core::trySpinLock(engineLock)) return true;   // an install is running: silent this call, the fade runs on
    TrackEngine* eng = engines[(size_t) current].get();
    if (eng == nullptr) { mu_core::spinUnlock(engineLock); return false; }

    // The bin hands the tail the slot's block exclusively (write it) or not (render aside, then add).
    juce::AudioBuffer<float> aside;
    if (rs.exclusive == 0)
    {
        aside.setDataToReferTo(tailScratch.getArrayOfWritePointers(), juce::jmin(2, out.getNumChannels()),
                               juce::jmin(n, tailScratch.getNumSamples()));
        aside.clear();
    }
    auto& buf = rs.exclusive != 0 ? out : aside;
    const int frames = juce::jmin(n, buf.getNumSamples(), silence.getNumSamples());

    // A Rumble has no peer in a tail: it processes the silence buffer, as a Rumble with no source does.
    eng->render(buf, frames, silence, false);
    // Through the filter, insert and Level it was playing through, or leaving the slot would itself be a jump.
    drumTrigCount = 0;
    applyDrumFilter(buf, frames, current);
    applyInsert(buf, frames, ctx.bpm, insertAlgoNow);
    if (lastLevel != 1.0f) buf.applyGain(0, frames, lastLevel);
    mu_core::applyLinearFade(buf, frames, rs);

    if (rs.exclusive == 0)
        for (int c = 0; c < buf.getNumChannels(); ++c) out.addFrom(c, 0, buf, c, 0, frames);
    mu_core::spinUnlock(engineLock);
    return true;   // the bin ends the fade when its ramp is spent
}

void Track::onParkedBlock(const mu_core::RenderContext& ctx)
{
    clockRow(ctx, nullptr, toIndex(engineSetting()), ctx.blockSize);
    parked = true;
}

} // namespace mu_on
