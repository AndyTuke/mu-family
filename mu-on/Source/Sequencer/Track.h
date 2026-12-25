#pragma once

#include "Sequencer/Layer.h"            // mu-core: per-layer ControlSequences + ModulationMatrix, the render contract
#include "Sequencer/LayerTypeInfo.h"    // mu-core: mu_core::LayerTypeId
#include "Sequencer/RetireTail.h"       // mu-core: mu_core::ParamBinding
#include "Sequencer/StepRow.h"         // the track's steps and groove
#include "Sequencer/StepClock.h"       // the row's step cursor
#include "Modulation/LastResolved.h"    // mu-core: hold-last-value on a matrix-lock miss
#include "Audio/TrackEngine.h"          // the engines the track runs
#include "Audio/InsertProcessor.h"      // mu-core: the track's insert effect
#include "Audio/VoiceParams.h"          // mu-core: the insert's parameter snapshot
#include "Audio/MultiModeFilter.h"       // mu-core: the drum and percussion filter
#include "Modulation/MuOnModDest.h"     // the engines' modulation target tables

#include <array>
#include <atomic>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace mu_on
{

// One mu-On layer, a track. The shared Layer (colour, modulation) plus what is the track's own and moves
// with it through add / delete / reorder: its step row and the row's clock, its Rumble volume envelope, the
// trigger counter the audio thread bumps and the editor polls to pulse the sidebar item, and its sound engines
// (Kick, Bass, Hat, Snare, Rumble, FM Perc, Chord; the one that plays is named by its `t{N}_eng` parameter). A track whose engine
// can change (every mu-On track) holds all seven, built and prepared, so a change of the parameter from any thread
// (host automation on the audio thread included) switches the engine in the same block, as the per-slot engines
// always did. A track whose host fixes its engine (engineLocked: a mu-Tronic layer) holds only that one.
//
// It renders through the shared layer contract (docs/mu-tronic/design.md 2.1): bindParams caches the slot's
// parameter atomics; render resolves the engine's modulation, clocks the row, triggers and renders the
// engine. A Rumble is a priority-1 layer: it renders after every other track and reads its source track's
// block through RenderContext::peer (post-insert, pre-strip).
//
// Threads. The audio thread runs render / onParkedBlock inside the block's layer access. Engines are built
// and freed only on the message thread (syncEngine), and installed or removed under `engineLock`, a spin lock
// the audio thread try-locks around its use for one call (a miss renders this track silent for that call).
// prepare runs while the host is not processing; bindParams and resetEngineToPrepared run while no block
// can render the track (before publication, during an edit, under layersLock). The UI reads only the
// atomics (modLive, triggers, the row cells).
// The live modulation values sit on their own cache line (alignas), which pads the struct on purpose.
JUCE_BEGIN_IGNORE_WARNINGS_MSVC(4324)
struct Track : Layer
{
    std::atomic<int> triggers { 0 };

    // The track's step row (the pattern points its slot at it) and, when the track runs Rumble, the
    // drawable bar-volume envelope the engine follows. The envelope is edited on the message thread and
    // read by the audio thread under `rumbleEnvLock`; both are kept when the engine changes.
    StepRow           row;
    StepClock         clock;            // the row's step cursor (audio thread)
    ControlSequence   rumbleEnv;
    mutable CopyableSpinLock rumbleEnvLock;

    // The slot this track sits in (kept current by the structural edits through onMoved).
    int slot = 0;

    // True when the host fixes this track's engine (a mu-Tronic layer is created as one of the seven types and
    // keeps it): the content hides the Engine selector, engineSetting() returns the locked engine whatever
    // `t{N}_eng` holds, and syncEngine keeps only that engine (one per layer, design 1.4). Set by lockEngine
    // on the message thread before the layer is published; false in mu-On, so the standalone is unchanged.
    // Not saved: the host that locks it sets it when it creates the layer.
    bool engineLocked = false;

    Track();
    ~Track() override;

    // Flat, full level, one bar long: the envelope of a track that has not drawn one.
    void resetRumbleEnv();
    bool rumbleEnvIsDefault() const;

    void writeExtras(juce::ValueTree& node) const override;
    void applyExtras(const juce::ValueTree& node) override;
    bool isValidDest(const std::string& id) const override;
    void onMoved(int newIndex) override { slot = newIndex; }

    // ── The render contract ──────────────────────────────────────────────────
    // The type is the engine the track's parameter names (mu_core::LayerTypeId::Kick .. Chord).
    int  typeId() const override;
    bool stripMods(float (&out)[4]) const noexcept override { return stripMod.read(out); }
    // The Compressor / Limiter meter and the Gate's input level, for the shared insert panel.
    const std::atomic<float>* insertGainReduction() const override { return &insert.grReduction; }
    // A Rumble renders after every other track (it reads its source's block); everything else first.
    int  renderPriority() const override { return engineSetting() == EngineType::Rumble ? 1 : 0; }
    // Message thread, not processing: the engine's and the track's buffers for this rate and block size. The
    // next rendered block starts the engine from silence (a prepare, like a slot going live, is a fresh start).
    void prepare(double sampleRate, int blockSize) override;
    // Message thread: the slot's t{slot}_ rows (engine, source, Bass wave), the groove rows and every engine's
    // modulation inputs.
    void bindParams(juce::AudioProcessorValueTreeState& apvts, int slot) override;
    // Message thread, once, after the first bindParams: a locked track writes `t{N}_eng` to its engine when it
    // differs (so the saved rows and a saved .muTrack name the right engine and mu-On loads it), then builds
    // the engines it needs (syncEngine).
    void completeSetup(juce::AudioProcessorValueTreeState& apvts, int slot) override;
    // Audio thread: the track's block into out[0, n) (handed over cleared).
    void render(const mu_core::RenderContext& ctx, juce::AudioBuffer<float>& out, int n) override;
    // Audio thread: a parked spare's row clock keeps step with the transport, so it fires on time once live.
    void onParkedBlock(const mu_core::RenderContext& ctx) override;
    // A staged track preset lands on the row's wrap: its length in steps (16 steps is the bar).
    double loopBeats() const override { return row.numSteps() * stepBeatsNow(); }

    // ── The layer's own clock ────────────────────────────────────────────────
    // The time one step lasts (the Speed choice), the setup the step clock walks the row with (that, the sequence's Reset, and the
    // Play Mode this block resolved), and where a beat falls on this layer's timeline (the grid's playhead). Any thread.
    double                 stepBeatsNow() const noexcept;
    ClockSetup             clockSetupNow() const noexcept;
    StepClock::Position    positionAt(double beat) const noexcept { return StepClock::positionAt(beat, row.numSteps(), clockSetupNow()); }

    // ── How the track leaves its slot ────────────────────────────────────────
    // Fade (the family defaults, 25 ms and 2 s): the engine that last sounded keeps the parameters it was last
    // given, so the tail copies nothing at beginRetire and never reads a parameter.
    mu_core::RetirePolicy retirePolicy() const override
    {
        mu_core::RetirePolicy p;
        p.kind = mu_core::RetirePolicy::Kind::Fade;
        return p;
    }
    // Audio thread: the engine of the last rendered block rings on with no trigger and no setParams, through
    // the bin's linear fade. A Rumble tail processes the track's silence buffer. False once nothing can sound.
    bool renderRetiring(const mu_core::RenderContext& ctx, juce::AudioBuffer<float>& out, int n, mu_core::RetireState& rs) override;

    // ── The engine ───────────────────────────────────────────────────────────
    // Message thread, before the track is bound or published: fix the track to `engine` (see engineLocked).
    // The audio thread reads the two plain members without a lock, so the layer's publication is what makes them
    // visible: never call this on a track that is already live.
    void lockEngine(EngineType engine) noexcept { engineLocked = true; lockedEngine = engine; }
    // The engine the track runs: the locked one, else the one its `t{N}_eng` parameter names (any thread;
    // Kick before bindParams).
    EngineType engineSetting() const noexcept;
    // Message thread: brings the engines the track holds to the set it needs (all seven; with engineLocked only
    // the one its parameter names). Missing engines are built and prepared outside every lock and installed
    // under the engine lock; engines no longer needed are taken out under it and freed here. True when it
    // changed the set. For an unlocked track this runs once (at creation); later parameter changes need none.
    bool syncEngine();
    // Whether the track holds `engine`, built and prepared (any thread).
    bool holdsEngine(EngineType engine) const noexcept
    {
        return ((heldMask.load(std::memory_order_acquire) >> (unsigned) toIndex(engine)) & 1u) != 0;
    }
    // Under layersLock (a structural edit moved this track to another slot): every engine back to its prepared
    // state, as a fresh tenant of that slot. Allocation-free; no block renders the track meanwhile.
    void resetEngineToPrepared() noexcept;

    // Post-matrix value of modulation target `dest` (a row of `engine`'s table), in the target's parameter
    // units, as the last rendered block resolved it; NaN while the track runs another engine (any thread).
    float getModLive(EngineType engine, int dest) const noexcept;

    // The most targets any engine's table holds (Bass: 10).
    static constexpr int kMaxDests = 32;   // the engine's targets plus the six drum rows and the eleven closing rows

private:
    // Cached modulation inputs for one engine: the destination ids (proportion-space keys), their backing
    // APVTS atomics and ranges, and the reusable seed/result map (pre-sized in bindParams).
    struct EngineMod
    {
        int count = 0;
        std::array<const char*, kMaxDests>                    ids   {};
        std::array<const std::atomic<float>*, kMaxDests>      atoms {};
        std::array<juce::NormalisableRange<float>, kMaxDests> ranges{};
        std::unordered_map<std::string_view, float>           map;
    };

    void  resolve(int engine, double beat, float* outValues, const mu_core::LockSeed* lock = nullptr) noexcept;   // modulation (a step's locks as the seed), then the modLive publish
    // The step the block's clock will fire (the first that plays), looked at without moving the clock: -1 if none. Locks need it
    // before the modulation resolve, which comes first in the block.
    int   peekFiringStep(const mu_core::RenderContext& ctx, int engine, int n) const noexcept;
    float evaluateRumbleEnv(double beat, double beatsPerSample, int n) noexcept;   // the bar envelope through the block into rumbleCurve; returns its start
    std::vector<float> rumbleCurve;   // its level at the end of each RumbleEngine::kEnvPiece samples (sized at prepare)
    void  clockRow(const mu_core::RenderContext& ctx, TrackEngine* fireInto, int engine, int n) noexcept;
    // The insert on a block: `algo` 0 passes it through, but keeps being called for a moment so the last effect crossfades out.
    void  applyInsert(juce::AudioBuffer<float>& out, int n, double bpm, int algo) noexcept;
    // The 5 ms fades that replace a hard cut: the old engine when the track changes to another, and every voice at Stop.
    int   renderOldEngineTail(int n, double bpm) noexcept;
    int   fadeSamples = 240, stopLeft = 0;   // stopLeft: samples of the Stop fade still to play
    int   insertAlgoNow = 0, insertTail = 0;
    bool  insertSyncNow = false;
    void  resetEngines() noexcept;   // every held engine's voice silenced (the per-slot engines' reset rule)

    mu_core::ParamBinding engineRow, sourceRow, bassWaveRow, algoRow, chordWaveRow, swingRow, accentRow, ghostRow;
    // The Kick / Bass Fine offsets (cents) and the master key and scale their tune is locked to. The key and scale are the
    // host's: a host without them (unbound) leaves the lock at C chromatic.
    mu_core::ParamBinding kickFineRow, bassFineRow, bassFilterTypeRow, rootRow, scaleRow;
    // The drum and percussion filter (not modulation targets): per engine its type, cutoff and resonance rows, and the filter.
    std::array<mu_core::ParamBinding, kNumEngineTypes> filterTypeRow, filterCutRow;   // type (a choice) and a "is a drum engine" mark
    float filterNow[5] { 20000.0f, 0.2f, 0.5f, 150.0f, 0.0f };   // this block's resolved cutoff, resonance, env attack, decay and depth
    int   filterTypeNow = 0;                                     // and its type
    float ghostNow = 0.35f;                                      // this block's resolved Ghost level
    MultiModeFilter drumFilter;
    int drumEnvAge = 1 << 30;                                    // samples since the filter envelope last restarted (huge: idle)
    int drumTrigOffsets[16] {};                                  // where in this block steps fired (the envelope restarts there)
    int drumTrigCount = 0;
    // Repeats still to play for steps that have fired: the beat of each and the step's event (its velocity carries the Level).
    struct PendingRepeat { double beat = 0.0; int hit = 0; StepEvent ev {}; };
    std::array<PendingRepeat, 32> pendingRepeats;
    int numPendingRepeats = 0;
    // The hits of this render call, in the order fired, played by renderWithTriggers in time order: an engine holds one
    // pending hit, so two in one call would otherwise collapse into the last, and a retrigger would cut the ringing hit at the
    // call's start instead of at its own sample. A full list drops the extras.
    struct QueuedTrigger { int offset = 0; float velocity = 0.0f; bool open = false, tied = false; int gate = 0; float semitones = 0.0f; ChordHit chord {}; };
    std::array<QueuedTrigger, 64> queuedTriggers;
    int numQueuedTriggers = 0;
    void queueTrigger(float velocity, int offset, bool open, bool tied, int gate, float semitones, const ChordHit& chord) noexcept;
    void renderWithTriggers(TrackEngine& eng, juce::AudioBuffer<float>& out, int n) noexcept;
    std::atomic<bool> fillModNow { false };   // this block's modulated Fill (written by the audio thread): it acts like the Fill button
    void scheduleRepeats(const StepEvent& ev, double firstBeat) noexcept;
    void fireRepeats(const mu_core::RenderContext& ctx, TrackEngine* fireInto, int n) noexcept;
    void applyDrumFilter(juce::AudioBuffer<float>& out, int n, int e) noexcept;
    // The track's insert effect (the shared InsertProcessor, as a mixer bus insert): algorithm and four generic knobs,
    // run on the engine's block after it renders. Algorithm 0 (None) skips it.
    InsertProcessor insert;
    mu_core::ParamBinding insAlgoRow, insSyncRow, insParamRow[VoiceParams::kInsertSlotCount];
    // The layer's Probability (percent, multiplies each step's own) and the audio thread's noise for the draw.
    mu_core::ParamBinding probRow;
    // The layer's Speed (an index into step_repeats::rateBeats) and Play Mode (0 forwards, 1 backwards, 2 random), and the sequence's
    // length in bars and Reset in bars (global; unbound where the host has none: the row then plays its own length, never resets).
    mu_core::ParamBinding speedRow, modeRow, seqBarsRow, seqResetRow;
    std::atomic<int>      modeNow { 0 };   // this block's Play Mode after modulation (the audio thread writes it; the playhead reads it)
    void applyClockSetup() noexcept;       // the step clock's setup and the row's length cap for this block
    float                 lastLevel = 1.0f;   // the Level the previous block ended at (the gain ramps from it)
    // This block's Level and insert knobs after modulation (the closing rows of the engine's table), read by the render.
    float                 levelNow = 1.0f, insertNow[VoiceParams::kInsertSlotCount] {};
    mu_mod::StripMods     stripMod;     // the modulated pan and FX sends, for the mixer strip
    uint32_t              seed = 0x2545F491u;   // seeds the probability draw (per track, so two tracks do not draw alike)
public:
    // Whether `step` plays in `pass` of the row: its loop ratio, then the draw against the step's probability times the
    // layer's. The draw is a hash of (seed, pass, step), so the audio thread and the display agree on every note of a pass
    // before it plays, and a pass always draws the same.
    // `fill` is whether the Fill button is held: a step conditioned on Fill plays only then. A step conditioned on Pre (NotPre)
    // plays only if the previous step on the row played (did not): see previousPlayed.
    bool stepPlays(int step, long long pass, bool fill = false) const noexcept;
    // Whether a modulator is holding Fill on (the Fill target at half or more), for the display.
    bool isFillModulated() const noexcept { return fillModNow.load(std::memory_order_relaxed); }
private:
    // Whether the nearest earlier on-step whose own condition is not Pre or NotPre (looking back across the row's wrap, up to
    // one full pass) actually played in its pass. With no such step it is false, so Pre does not play and NotPre does.
    bool previousPlayed(int step, long long pass, bool fill) const noexcept;
public:
private:
    std::array<EngineMod, kNumEngineTypes> mods;

    // The UI's live modulation values, on their own cache line (C16): written by the audio thread.
    alignas(64) std::array<std::atomic<float>, kMaxDests> modLive {};
    std::atomic<int> modLiveEngine { -1 };   // the engine those values belong to (-1: none yet)

    // Indexed by EngineType; installed and removed only under engineLock, built and freed only on the message thread.
    std::array<std::unique_ptr<TrackEngine>, kNumEngineTypes> engines;
    mutable CopyableSpinLock     engineLock;
    std::atomic<unsigned>        heldMask { 0 };   // bit e: engines[e] is installed
    juce::CriticalSection        engineBuild; // message side: prepare, syncEngine and resetEngineToPrepared never overlap
    double preparedRate  = 44100.0;
    int    preparedBlock = 512;

    EngineType lockedEngine = EngineType::Kick;   // the engine of a locked track (engineLocked)

    juce::AudioBuffer<float> silence;          // a Rumble with no source processes this (sized at prepare)
    juce::AudioBuffer<float> tailScratch;      // a tail that must add rather than write renders here (sized at prepare)
    juce::AudioBuffer<float> sourceView;       // a Rumble's view of its source's block (no allocation)

    int   current = -1;          // the engine the last rendered block resolved (-1: none, the next block resets)
    int   activeLockStep = -1;   // the step whose locks apply: the last step that fired (-1: none, the track's own values). Audio thread only.
    float lastRumbleEnv = 1.0f;  // reused while the envelope's lock is contended
    bool  parked = true;         // not rendered live in the last rendered block (or prepared since)

    mu_mod::LastResolved<kMaxDests> lastResolved;   // the last block's resolved values (C12: held on a matrix-lock miss)
    int   lastResolvedEngine = -1;                  // the engine they belong to
};
JUCE_END_IGNORE_WARNINGS_MSVC

} // namespace mu_on
