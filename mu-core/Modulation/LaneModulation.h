#pragma once

#include "Audio/SpinLock.h"   // mu-core: spin lock helpers
#include "Sequencer/Layer.h"
#include "Sequencer/StepLocks.h"   // LockSeed: a step's locks for this block
#include "Modulation/LastResolved.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <string_view>
#include <unordered_map>

// Generic per-lane modulation resolve — the family range-based routing form (the canonical
// `.prop` path, lifted from mu-on so any product builds it once). For each destination i:
//   1. seed its 0..1 proportion from the backing APVTS atom (range.convertTo0to1),
//   2. run the slot's ModulationMatrix under a try-lock (skipped on contention → zero-cost
//      when no modulators are assigned),
//   3. write the modulated value back into out[i] in the destination's value units
//      (range.convertFrom0to1, clamped 0..1).
// Audio-thread-only; allocation-free given a pre-sized `map`. `ids` / `atoms` / `ranges` are
// parallel arrays of length `count`; `out` must hold `count` floats. Returns false when the slot's
// matrix lock was missed (its modulators are being edited), so `out` holds the unmodulated values: a
// caller that keeps its last resolved values holds them for the block instead (C12).
// `lock` (optional): the destinations a step has locked. Their seed is the lock's proportion instead of the knob's; when the lock
// says modulation is off for them they are set back to the lock after the matrix runs.
namespace mu_mod {

// The same resolve with the seeds supplied by the caller: `actualOf(i)` is destination i's current value in its own units. A
// layer that keeps its values in its own fields (applied from a staged preset at a boundary, so the parameters may lag them)
// seeds from those, not from the parameters.
template <class SeedFn>
inline bool resolveLaneSeeded(Layer* slot, double beat, int count,
                              const char* const* ids,
                              const juce::NormalisableRange<float>* ranges,
                              std::unordered_map<std::string_view, float>& map,
                              float* out,
                              const mu_core::LockSeed* lock,
                              SeedFn&& actualOf)
{
    // The caller seeds every id on the message thread; find() keeps a missing one from inserting (allocating) here.
    auto slotOf = [&map](const char* id) -> float*
    {
        auto it = map.find(id);
        jassert(it != map.end());
        return it != map.end() ? &it->second : nullptr;
    };
    for (int i = 0; i < count; ++i)
        if (float* v = slotOf(ids[i]))
            *v = lock != nullptr && i < 32 && (lock->mask >> i & 1u) ? lock->value01[(size_t) i]
                                                                     : ranges[i].convertTo0to1(actualOf(i));

    bool resolved = true;
    if (slot != nullptr)
    {
        if (mu_core::trySpinLock(slot->modLock))
        {
            slot->modulationMatrix.process(slot->controlSequences, beat, map);
            mu_core::spinUnlock(slot->modLock);
        }
        else resolved = false;
    }

    if (lock != nullptr && ! lock->modulate)   // locked and unmodulated: the lock itself, whatever the matrix did
        for (int i = 0; i < count && i < 32; ++i)
            if (lock->mask >> i & 1u)
                if (float* v = slotOf(ids[i])) *v = lock->value01[(size_t) i];

    for (int i = 0; i < count; ++i)
    {
        const float* v = slotOf(ids[i]);
        // A non-finite proportion (a NaN knob value or range) falls back to the unmodulated value: jlimit passes NaN through.
        out[i] = (v != nullptr && std::isfinite(*v)) ? ranges[i].convertFrom0to1(juce::jlimit(0.0f, 1.0f, *v)) : actualOf(i);
    }
    return resolved;
}

// The usual form: each destination is seeded from its parameter's atomic (a null atomic seeds the range's start).
inline bool resolveLane(Layer* slot, double beat, int count,
                        const char* const* ids,
                        const std::atomic<float>* const* atoms,
                        const juce::NormalisableRange<float>* ranges,
                        std::unordered_map<std::string_view, float>& map,
                        float* out,
                        const mu_core::LockSeed* lock = nullptr)
{
    return resolveLaneSeeded(slot, beat, count, ids, ranges, map, out, lock, [&](int i)
    {
        return atoms[i] != nullptr ? atoms[i]->load(std::memory_order_relaxed) : ranges[i].start;
    });
}

} // namespace mu_mod
