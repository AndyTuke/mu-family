#pragma once

#include "Audio/SpinLock.h"   // mu-core: spin lock helpers
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace mu_tant
{

// One drawable attack/decay envelope occupying a contiguous region of the
// 2-bar gate grid. See docs/mu-tant/design-sequencer.md.
//
//   startCell    0-based subdivision index where the region begins.
//   lengthCells  region span in cells (>=1). A pencil click makes 1; start/end
//                grab handles extend a region to multiple cells.
//   split        peak position 0..1 within the region (the attack/decay split):
//                  0 -> instant attack, pure decay (the gate default)
//                  1 -> pure attack, no decay
//   attackBend   -1..+1 bend of the rising attack line  (- concave, + convex)
//   decayBend    -1..+1 bend of the falling decay line  (- concave, + convex)
//   reverse      mirror the shape in time, swapping attack and decay.
//
// `value(phase01, gap01)` is the single source of truth shared by the audio
// evaluator and the editor renderer: it evaluates the gate 0..1 at a
// within-region phase 0..1, after applying the per-voice Gap (a trailing
// fraction of the region forced to silence). Pure: no allocation, no
// thread-affinity.
struct GateEnvelope
{
    int   startCell   = 0;
    int   lengthCells = 1;
    float split       = 0.0f;
    float attackBend  = 0.0f;
    float decayBend   = 0.0f;
    bool  reverse     = false;

    float value(float phase01, float gap01 = 0.0f) const noexcept;
    // The same, with the bend exponents (bendExponent of attackBend and decayBend) worked out by the caller.
    float value(float phase01, float gap01, float attackExp, float decayExp) const noexcept;

    // The power-curve exponent a bend amount gives: 2^(-2 bend), 0.25..4 over bend +1..-1.
    static float bendExponent(float bend) noexcept;

    // True if this region covers the given cell.
    bool covers(int cellIndex) const noexcept
    {
        return cellIndex >= startCell && cellIndex < startCell + lengthCells;
    }

private:
    // Forward attack/decay shape at region-phase p in [0,1] (ignores gap +
    // reverse, which value() handles).
    float shape(float p, float attackExp, float decayExp) const noexcept;
};

// Drawable gate pattern — 1 to kMaxPatternBars bars long, always viewed in
// a 2-bar window that scrolls smoothly. See docs/mu-tant/design-sequencer.md.
//
// Storage is a sorted, non-overlapping std::vector<GateEnvelope> (by startCell).
// The message thread mutates under editLock; the audio thread reads via gateAt()
// which is bounded-array indexed and allocation-free.
class GatePattern
{
public:
    enum class Subdivision : int
    {
        Quarter      = 4,
        Eighth       = 8,
        Sixteenth    = 16,
        ThirtySecond = 32
    };

    static constexpr int kMaxPatternBars = 16;  // maximum editable length

    // Mutable pattern length (1..kMaxPatternBars bars). Written by the UI;
    // read by the audio thread inside gateAt (always under editLock).
    std::atomic<int> patternLengthBars { 2 };

    // Minimum gate-open time. A "0 attack" envelope opens instantly (0→1), which
    // clicks; the gater slew-limits the RISING edge so the gate can't open faster
    // than this. 10 ms spans a meaningful fraction of a low-drone cycle (e.g. half
    // a 50 Hz period), so the amplitude ramp is gradual enough to be click-free —
    // a shorter floor (~3 ms) still ticked on sustained low content. mu-tant is a
    // drone, not percussive, so the longer ramp costs no transient. Attacks drawn
    // slower than this are unaffected (the slew only engages when the envelope
    // rises faster than the cap).
    static constexpr float kMinAttackMs = 10.0f;

    // The falling edge is limited the same way, twice as fast: a region that ends at a non-zero level, a stop, a
    // bypass-off or an emptied pattern would otherwise fall 1 -> 0 in one sample, an audible click. 1.5 ms still ticked
    // (15 dB under a low drone); 5 ms does not, and drawn decays slower than that pass unchanged.
    static constexpr float kMinReleaseMs = 5.0f;

    Subdivision subdivision = Subdivision::Sixteenth;
    std::vector<GateEnvelope> envelopes;   // sorted by startCell, non-overlapping

    // Lock-free flag: true iff envelopes is non-empty. Written by the message
    // thread (inside editLock context) after any mutation; read by the audio
    // thread as a pre-lock early-out so envelopes is never touched without
    // the lock. Relaxed ordering is sufficient — the audio thread's
    // compare_exchange_strong (acquire) on editLock is the synchronisation
    // point for the actual vector access.
    std::atomic<bool> hasEnvelopes { false };

    // Total cells in the pattern given the current subdivision (patternLengthBars * denom).
    int totalCells() const noexcept;

    // Shrink the pattern to at most `maxCells` cells (the demo step cap): a grid finer than
    // the cap drops to 1/16, the length to the most whole bars that fit (at least 1), and
    // envelopes past the new end are removed / clipped. Caller holds editLock.
    void limitToCells(int maxCells);

    // The envelope whose region covers the given cell, or nullptr. Message- and
    // audio-thread safe (read-only linear scan).
    const GateEnvelope* envelopeAtCell(int cellIndex) const noexcept;

    // ── Editing (message-thread-only, under editLock) ────────────────────────
    // Insert `env`, first removing any existing envelope that overlaps its
    // region so the set stays non-overlapping. Returns a pointer to the stored
    // envelope (valid until the next mutation).
    GateEnvelope* addEnvelope(const GateEnvelope& env);

    // Remove whichever envelope covers cellIndex (if any). No-op if none.
    void removeEnvelopeCovering(int cellIndex);

    // Merge every envelope intersecting [firstCell, lastCell] into one envelope
    // filling that whole range. The merged envelope's split / attackBend /
    // decayBend are the average of the merged envelopes (defaults if empty).
    // reverse is cleared. Used internally and by tests; no UI tool exposes this.
    void mergeRange(int firstCell, int lastCell);

    // ── Audio-thread gate evaluation ─────────────────────────────────────────
    // Returns the 0..1 gate value at the given absolute beat position (wrapped
    // mod the pattern length), with the per-voice Gap applied. 1.0 when the
    // pattern is empty (no gating — continuous drone). Cells with no envelope
    // return 0 (silent). Caches the cell->envelope lookup so per-sample cost is
    // O(1) except on cell changes; cache state is audio-thread-only.
    float gateAt(double beatPos, float gap01) const noexcept;

    // Invalidate the gate cache — call once at the top of each block's gate
    // pass (under editLock) so a between-block edit can't leave a dangling
    // cached envelope pointer.
    void resetGateCache() const noexcept { cachedCell = -1; cachedEnv = nullptr; }

    // Copy the pattern *content* (subdivision + envelopes) from another pattern,
    // leaving this pattern's editLock untouched and resetting the gate cache.
    // Used when voices are added/removed and the per-voice patterns shift slots.
    // Call on the message thread while the audio thread is excluded (the
    // processor holds its layersLock during the shift). Acquires other.editLock
    // to guard against a concurrent GatingDesigner edit on the source pattern
    // (e.g. user drawing on voice N while voice N is being removed). GatePattern
    // can't be copy/move-assigned directly because of the embedded std::atomic
    // editLock. Reached only through Pattern's copy (structural edits move whole Patterns by
    // pointer, so no live code path copies one); the levels and cache are written inside the lock.
    bool copyDataFrom(const GatePattern& other) noexcept
    {
        if (this == &other) return true;

        // Both editLocks, source first, each a capped spin matching GatingDesigner::withLock. The UI
        // holds editLock only briefly around single-envelope mutations; 1000 yields covers any
        // contention comfortably. If either is not acquired by the cap, skip the copy and return
        // false: this pattern is unchanged and the caller can retry. The destination lock keeps the
        // audio thread's gate read and a UI edit on the destination out of the envelope assignment.
        if (! mu_core::spinLockFor(other.editLock, 1000)) return false;
        if (! mu_core::spinLockFor(editLock, 1000))
        {
            mu_core::spinUnlock(other.editLock);
            return false;
        }
        subdivision       = other.subdivision;
        patternLengthBars.store(other.patternLengthBars.load());
        envelopes         = other.envelopes;
        hasEnvelopes.store(!envelopes.empty(), std::memory_order_relaxed);
        // The slew levels and the gate cache are audio-thread state; writing them inside the lock
        // keeps them out of the audio thread's gate pass, which only runs while it holds editLock.
        gateLevel   = 0.0f;
        filterLevel = 1.0f;
        resetGateCache();
        mu_core::spinUnlock(editLock);
        mu_core::spinUnlock(other.editLock);
        return true;
    }

    // Takes the pattern content of `fresh` by exchange, so nothing is copied, allocated or freed
    // here: the envelopes this pattern held leave in `fresh` and die when the caller destroys it
    // after unlocking. For a reset, where `fresh` is a private default nobody else sees. Takes this
    // pattern's editLock (capped spin); false if it stayed busy, with both patterns unchanged.
    bool adoptDataFrom(GatePattern& fresh) noexcept
    {
        if (this == &fresh) return true;
        if (! mu_core::spinLockFor(editLock, 1000)) return false;
        const auto sub = subdivision;
        subdivision    = fresh.subdivision;
        fresh.subdivision = sub;
        const int bars = patternLengthBars.load();
        patternLengthBars.store(fresh.patternLengthBars.load());
        fresh.patternLengthBars.store(bars);
        envelopes.swap(fresh.envelopes);
        hasEnvelopes.store(!envelopes.empty(), std::memory_order_relaxed);
        fresh.hasEnvelopes.store(!fresh.envelopes.empty(), std::memory_order_relaxed);
        gateLevel   = 0.0f;       // audio-thread state, written inside the lock (see copyDataFrom)
        filterLevel = 1.0f;
        resetGateCache();
        mu_core::spinUnlock(editLock);
        return true;
    }

    // Fallback for a reset when adoptDataFrom could not take editLock (it stayed busy): clears the
    // envelopes in place and takes the grid and length of `defaults`, without the lock. Allocates and
    // frees nothing (clear() keeps the buffer). Only for a caller that already excludes the audio
    // thread (the processor's layers lock with processing suspended). It also assumes every writer of
    // the envelopes (editor edits, deserialiseGate) runs on the message thread, the thread that resets;
    // a writer on another thread could be mid-rebuild here. Pattern::adoptDefaults retries
    // adoptDataFrom first, so this runs only when the lock stayed busy through every attempt.
    void resetInPlaceTo(const GatePattern& defaults) noexcept
    {
        envelopes.clear();
        subdivision = defaults.subdivision;
        patternLengthBars.store(defaults.patternLengthBars.load());
        hasEnvelopes.store(false, std::memory_order_relaxed);
        gateLevel   = 0.0f;
        filterLevel = 1.0f;
        resetGateCache();
    }

    // Spin-lock guarding envelope mutation (UI thread) vs gate reads (audio
    // thread). The audio thread tryLocks for the gate pass only; the UI holds
    // it briefly around edits.
    mutable std::atomic<bool> editLock { false };

    // Audio-thread slew state for the rising-edge de-click (see kMinAttackMs).
    // Persists across blocks for edge continuity; NOT reset by resetGateCache.
    // Reset to 0 on copyDataFrom + whenever the gate is held closed.
    float gateLevel = 0.0f;

    // The gate level the last block ended on, kept only by the audio thread (never reset by an edit, so it
    // needs no lock): a block that cannot take editLock multiplies by it instead of passing the voice
    // through ungated.
    float heldLevel = 0.0f;

    // Audio-thread slew state for filter envelope — applies the same kMinAttackMs
    // rise-limiting to prevent filter clicks when gate and filter envelopes are
    // out of sync. Persists across blocks; reset to 1.0 on copyDataFrom.
    float filterLevel = 1.0f;

private:
    void sortEnvelopes();

    mutable int                 cachedCell = -1;
    mutable const GateEnvelope* cachedEnv  = nullptr;
    // The last bend amounts seen and their exponents, so the per-sample gate does not take 2^x again (keyed on the value,
    // so an envelope edited in place is still exact).
    mutable float cachedAttackBend = 0.0f, cachedAttackExp = 1.0f;
    mutable float cachedDecayBend  = 0.0f, cachedDecayExp  = 1.0f;
};

// ── Block-level gater (shared by the audio engine + the audio test harness) ──
//
// The gater multiplies a voice's post-filter output by the gate value. Its
// block-level behaviour:
//   bypassed              → Pass    (raw drone passes — audition / configure)
//   stopped               → Silence (gate closed — nothing audible on load/stop)
//   playing, empty pattern→ Silence (no envelopes drawn → nothing passes)
//   playing, has envelopes→ Envelope(per-sample envelope gate from beatStart)
enum class GateMode { Pass, Silence, Envelope };

GateMode gateModeFor(bool bypassed, bool playing, bool patternEmpty) noexcept;

// Apply the gater to a voice's stereo channel pointers in place (`right` may be
// null for mono). Pure except for the pattern's audio-thread gate cache + a
// tryLock around the envelope read. Allocation-free. Each pattern internally
// wraps the beat position at its own patternLengthBars — no loopCount argument needed.
void applyGateBlock(GatePattern& pattern, float* left, float* right, int numSamples,
                    float gap01, bool bypassed, bool playing,
                    double beatStart, double beatsPerSample, double sampleRate) noexcept;

} // namespace mu_tant
