#include "Audio/SpinLock.h"   // mu-core: spin lock helpers
#include "GatePattern.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mu_tant
{

namespace
{
    inline float clamp01(float x) noexcept
    {
        return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
    }

    // Bend a 0..1 line via a power curve. bend > 0 bulges it up (sustains
    // higher than linear); bend < 0 bulges it down (moves away faster). The
    // 2^(-bend*2) mapping gives a usable 0.25..4 exponent range across
    // [+1, -1] without singularities at the extremes.
    inline float bend(float x, float amount, float exponent) noexcept
    {
        if (amount == 0.0f) return x;
        return std::pow(clamp01(x), exponent);
    }
}

float GateEnvelope::bendExponent(float bend) noexcept
{
    return std::pow(2.0f, -bend * 2.0f);
}

float GateEnvelope::shape(float p, float attackExp, float decayExp) const noexcept
{
    const float s = clamp01(split);
    if (p <= s)
    {
        if (s <= 0.0f) return 1.0f;                     // instant attack — already at peak
        return bend(p / s, attackBend, attackExp);      // attack rises 0 -> 1 over [0, s]
    }
    if (s >= 1.0f) return 1.0f;                         // pure attack — full until the end
    const float d = (p - s) / (1.0f - s);               // 0..1 across the decay span
    return bend(1.0f - d, decayBend, decayExp);         // decay falls 1 -> 0
}

float GateEnvelope::value(float phase01, float gap01) const noexcept
{
    return value(phase01, gap01, bendExponent(attackBend), bendExponent(decayBend));
}

float GateEnvelope::value(float phase01, float gap01, float attackExp, float decayExp) const noexcept
{
    phase01 = clamp01(phase01);
    const float gap    = clamp01(gap01);
    const float active = 1.0f - gap;          // leading fraction the shape fills
    if (active <= 0.0f) return 0.0f;          // gap = 100% -> whole region silent
    if (gap > 0.0f && phase01 >= active) return 0.0f;   // trailing silence tail

    float p = phase01 / active;               // remap region-phase into [0,1]
    if (p > 1.0f) p = 1.0f;
    if (reverse) p = 1.0f - p;                // mirror -> swaps attack and decay
    return shape(p, attackExp, decayExp);
}

int GatePattern::totalCells() const noexcept
{
    return patternLengthBars * static_cast<int>(subdivision);
}

void GatePattern::limitToCells(int maxCells)
{
    if (maxCells <= 0 || totalCells() <= maxCells) return;
    if ((int) subdivision > maxCells) subdivision = Subdivision::Sixteenth;
    patternLengthBars = std::max(1, maxCells / (int) subdivision);

    // Drop envelopes that start past the new end; clip those running over it.
    const int end = totalCells();
    envelopes.erase(std::remove_if(envelopes.begin(), envelopes.end(),
                                   [end](const GateEnvelope& e) { return e.startCell >= end; }),
                    envelopes.end());
    for (auto& e : envelopes)
        e.lengthCells = std::min(e.lengthCells, end - e.startCell);
    hasEnvelopes.store(! envelopes.empty(), std::memory_order_relaxed);
}

const GateEnvelope* GatePattern::envelopeAtCell(int cellIndex) const noexcept
{
    // Linear scan — typical patterns have <= 64 cells and few envelopes.
    for (const auto& env : envelopes)
        if (env.covers(cellIndex)) return &env;
    return nullptr;
}

void GatePattern::sortEnvelopes()
{
    std::sort(envelopes.begin(), envelopes.end(),
              [](const GateEnvelope& a, const GateEnvelope& b) { return a.startCell < b.startCell; });
}

// rt-ok-fn: message thread under editLock; the audio thread reads envelopes only under the same lock
GateEnvelope* GatePattern::addEnvelope(const GateEnvelope& env)
{
    const int newStart = env.startCell;
    const int newEnd   = env.startCell + env.lengthCells;   // exclusive

    // Drop any existing envelope whose region overlaps the new one so the set
    // stays non-overlapping.
    envelopes.erase(
        std::remove_if(envelopes.begin(), envelopes.end(),
                       [newStart, newEnd](const GateEnvelope& e)
                       {
                           const int eStart = e.startCell;
                           const int eEnd   = e.startCell + e.lengthCells;
                           return eStart < newEnd && newStart < eEnd;   // ranges intersect
                       }),
        envelopes.end());

    envelopes.push_back(env);
    sortEnvelopes();
    hasEnvelopes.store(true, std::memory_order_relaxed);

    for (auto& e : envelopes)
        if (e.startCell == newStart) return &e;
    return nullptr;
}

void GatePattern::removeEnvelopeCovering(int cellIndex)
{
    envelopes.erase(
        std::remove_if(envelopes.begin(), envelopes.end(),
                       [cellIndex](const GateEnvelope& e) { return e.covers(cellIndex); }),
        envelopes.end());
    hasEnvelopes.store(!envelopes.empty(), std::memory_order_relaxed);
}

void GatePattern::mergeRange(int firstCell, int lastCell)
{
    if (lastCell < firstCell) std::swap(firstCell, lastCell);
    firstCell = std::max(0, firstCell);
    const int cells = totalCells();
    if (cells <= 0) return;
    lastCell = std::min(cells - 1, lastCell);
    if (lastCell < firstCell) return;

    const int rangeEnd = lastCell + 1;   // exclusive

    // Average the shape of every envelope that intersects the dragged range.
    float sumSplit = 0.0f, sumAtk = 0.0f, sumDec = 0.0f;
    int   merged   = 0;
    for (const auto& e : envelopes)
    {
        const int eStart = e.startCell;
        const int eEnd   = e.startCell + e.lengthCells;
        if (eStart < rangeEnd && firstCell < eEnd)   // intersects [firstCell, rangeEnd)
        {
            sumSplit += e.split;
            sumAtk   += e.attackBend;
            sumDec   += e.decayBend;
            ++merged;
        }
    }

    GateEnvelope env;
    env.startCell   = firstCell;
    env.lengthCells = rangeEnd - firstCell;
    if (merged > 0)
    {
        env.split      = sumSplit / (float) merged;
        env.attackBend = sumAtk   / (float) merged;
        env.decayBend  = sumDec   / (float) merged;
    }
    // addEnvelope trims every overlapping envelope, then inserts the merged one.
    addEnvelope(env);
}

float GatePattern::gateAt(double beatPos, float gap01) const noexcept
{
    // Empty pattern -> no gating, continuous drone.
    if (envelopes.empty()) return 1.0f;

    const int cells = totalCells();
    if (cells <= 0) return 1.0f;

    // Wrap beat position into the pattern span.
    const double patBeats = (double) patternLengthBars * 4.0;
    if (patBeats <= 0.0) return 1.0f;
    // The beat arrives already wrapped to a few pattern lengths, so a short run of exact subtractions replaces the fmod.
    double pos = beatPos;
    if (pos >= 0.0 && pos < patBeats * 16.0)
        while (pos >= patBeats) pos -= patBeats;
    else
    {
        pos = std::fmod(beatPos, patBeats);
        if (pos < 0.0) pos += patBeats;
    }

    const double cellLen = patBeats / (double) cells;
    int cell = (int) (pos / cellLen);
    if (cell < 0)         cell = 0;
    if (cell > cells - 1) cell = cells - 1;

    // Re-scan for the covering envelope only when the cell changes.
    if (cell != cachedCell)
    {
        cachedCell = cell;
        cachedEnv  = envelopeAtCell(cell);
    }
    if (cachedEnv == nullptr) return 0.0f;   // cell with no envelope -> silent

    // Phase across the covering envelope's full region (not just this cell).
    const double regionStart = (double) cachedEnv->startCell * cellLen;
    const double regionLen   = (double) cachedEnv->lengthCells * cellLen;
    const float phase = (float) ((pos - regionStart) / regionLen);
    if (cachedEnv->attackBend != cachedAttackBend)
    {
        cachedAttackBend = cachedEnv->attackBend;
        cachedAttackExp  = GateEnvelope::bendExponent(cachedAttackBend);
    }
    if (cachedEnv->decayBend != cachedDecayBend)
    {
        cachedDecayBend = cachedEnv->decayBend;
        cachedDecayExp  = GateEnvelope::bendExponent(cachedDecayBend);
    }
    return cachedEnv->value(phase, gap01, cachedAttackExp, cachedDecayExp);
}

GateMode gateModeFor(bool bypassed, bool playing, bool patternEmpty) noexcept
{
    if (bypassed)     return GateMode::Pass;      // audition — raw drone passes
    if (! playing)    return GateMode::Silence;   // stopped → gate closed
    if (patternEmpty) return GateMode::Silence;   // nothing drawn → nothing passes
    return GateMode::Envelope;
}

void applyGateBlock(GatePattern& pattern, float* left, float* right, int numSamples,
                    float gap01, bool bypassed, bool playing,
                    double beatStart, double beatsPerSample, double sampleRate) noexcept
{
    const GateMode mode = gateModeFor(bypassed, playing,
                                       !pattern.hasEnvelopes.load(std::memory_order_relaxed));

    if (mode == GateMode::Pass)
    {
        // Coming from a closed gate, open at the usual rate; from there on the buffer is left untouched.
        const float rise = sampleRate > 0.0 ? (float) (1000.0 / ((double) GatePattern::kMinAttackMs * sampleRate)) : 1.0f;
        for (int i = 0; i < numSamples && pattern.gateLevel < 1.0f; ++i)
        {
            pattern.gateLevel = std::min(1.0f, pattern.gateLevel + rise);
            if (left)  left[i]  *= pattern.gateLevel;
            if (right) right[i] *= pattern.gateLevel;
        }
        if (pattern.gateLevel < 1.0f) { pattern.heldLevel = pattern.gateLevel; return; }
        pattern.heldLevel = 1.0f;                  // a lock miss right after a bypass stays open
        return;
    }

    // Max gate fall per sample: the falling edge is limited to kMinReleaseMs so a gate that closes (a drawn region
    // ending, a stop, an emptied pattern, Pass to Silence) fades instead of clicking.
    const float maxFall = (sampleRate > 0.0 && GatePattern::kMinReleaseMs > 0.0f)
                        ? (float) (1.0 / ((double) GatePattern::kMinReleaseMs * 0.001 * sampleRate))
                        : 1.0f;

    if (mode == GateMode::Silence)
    {
        // Silence goes through the same gater: the level falls to 0 at the release rate, then stays closed (and
        // re-opening ramps from 0).
        for (int i = 0; i < numSamples; ++i)
        {
            pattern.gateLevel = std::max(0.0f, pattern.gateLevel - maxFall);
            if (left)  left[i]  *= pattern.gateLevel;
            if (right) right[i] *= pattern.gateLevel;
        }
        pattern.heldLevel = pattern.gateLevel;
        return;
    }

    // Max gate rise per sample — caps an instant (0-attack) open to kMinAttackMs
    // so it ramps instead of clicking. Falling edges follow the envelope down to
    // kMinReleaseMs (drawn decays are preserved); attacks drawn slower than the cap pass through
    // unchanged. sampleRate <= 0 disables the slew (rise == full scale).
    const float maxRise = (sampleRate > 0.0 && GatePattern::kMinAttackMs > 0.0f)
                        ? (float) (1.0 / ((double) GatePattern::kMinAttackMs * 0.001 * sampleRate))
                        : 1.0f;

    // Envelope — tryLock so a concurrent UI edit can't tear the envelope vector mid-read. On contention
    // the block holds the gate level the previous block ended on (below), so an edit never opens a
    // closed gate for a block.
    if (mu_core::trySpinLock(pattern.editLock))
    {
        pattern.resetGateCache();
        for (int i = 0; i < numSamples; ++i)
        {
            const float target = pattern.gateAt(beatStart + beatsPerSample * (double) i, gap01);
            // Slew-limit both edges: the rise to kMinAttackMs, the fall to kMinReleaseMs (drawn decays slower than that
            // are exact).
            pattern.gateLevel = (target > pattern.gateLevel)
                              ? std::min(target, pattern.gateLevel + maxRise)
                              : std::max(target, pattern.gateLevel - maxFall);
            const float g = pattern.gateLevel;
            if (left)  left[i]  *= g;
            if (right) right[i] *= g;
        }
        pattern.heldLevel = pattern.gateLevel;
        mu_core::spinUnlock(pattern.editLock);
    }
    else
    {
        const float g = pattern.heldLevel;   // audio-thread state: no lock needed to read it
        for (int i = 0; i < numSamples; ++i)
        {
            if (left)  left[i]  *= g;
            if (right) right[i] *= g;
        }
    }
}

} // namespace mu_tant
