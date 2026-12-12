#pragma once

#include "Sequencer/HitGenerator.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>
#include <utility>

// The Euclid modulation targets of one hit generator (hits, rotate, pre / post pad, insert start and length), shared by every
// product that modulates a Rhythm. Each target is a proportion of its knob's CURRENT range (the step count and the padding
// budget set it), so 100 % depth is a full knob turn whatever the layout; the modulated values go back to whole steps held
// inside what the pattern allows. A product keeps its own lane arrays and hands in accessors by lane index.
namespace mu_mod {

// One generator's six lanes, as indices into the product's lane arrays.
struct EuclidLanes { int hits, rot, pre, post, insSt, insLen; };

// The Insert Start knob's range for a generator's current layout ([lo, hi], as EuclideanPanel sets it).
inline std::pair<int, int> insertStartKnobRange(const mu_core::HitGenerator& g) noexcept
{
    const auto lay = g.clampLayout({ g.hits, g.rotate, g.prePad, g.postPad, g.insertStart, g.insertLength });
    return mu_core::HitGenerator::insertStartBounds(g.steps, lay.prePad, lay.postPad, lay.insertLength, g.prePadMode);
}

// A step-count dependent knob's range for this block: [lo, hi], never empty (an empty range has no proportion).
inline void setDynamicRange(juce::NormalisableRange<float>& r, float lo, float hi) noexcept
{
    r.start = lo;
    r.end   = hi > lo ? hi : lo + 1e-3f;
}

// Sets this block's range of each of the generator's lanes and seeds it with the generator's own value.
// `range(lane)` returns a NormalisableRange<float>&, `base(lane)` a float&.
template <class RangeFn, class BaseFn>
inline void seedEuclidLanes(const mu_core::HitGenerator& g, const EuclidLanes& l, RangeFn&& range, BaseFn&& base) noexcept
{
    const int  steps    = juce::jmax(1, g.steps);
    const auto padMax   = g.padKnobMaxima();
    const auto insRange = insertStartKnobRange(g);
    setDynamicRange(range(l.hits),   0.0f, (float) steps);
    setDynamicRange(range(l.rot),    0.0f, (float) (steps - 1));
    setDynamicRange(range(l.pre),    0.0f, (float) padMax.prePad);
    setDynamicRange(range(l.post),   0.0f, (float) padMax.postPad);
    setDynamicRange(range(l.insSt),  (float) insRange.first, (float) insRange.second);
    setDynamicRange(range(l.insLen), 0.0f, (float) padMax.insertLength);
    base(l.hits)   = (float) g.hits;
    base(l.rot)    = (float) g.rotate;
    base(l.pre)    = (float) g.prePad;
    base(l.post)   = (float) g.postPad;
    base(l.insSt)  = (float) juce::jlimit(insRange.first, insRange.second, g.insertStart);
    base(l.insLen) = (float) g.insertLength;
}

// The modulated lanes back to whole steps for the pattern recompute. `out(lane)` is the lane's modulated value.
template <class RangeFn, class OutFn>
inline void euclidOverridesFrom(const mu_core::HitGenerator& g, const EuclidLanes& l, RangeFn&& range, OutFn&& out,
                                mu_core::EuclidGenOverrides& o) noexcept
{
    const int  steps = juce::jmax(1, g.steps);
    const auto& insR = range(l.insSt);
    o.hits         = juce::jlimit(0, steps,     juce::roundToInt(out(l.hits)));
    o.rotate       = juce::jlimit(0, steps - 1, juce::roundToInt(out(l.rot)));
    o.prePad       = juce::roundToInt(out(l.pre));
    o.postPad      = juce::roundToInt(out(l.post));
    o.insertStart  = juce::jlimit(juce::roundToInt(insR.start), juce::roundToInt(insR.start) + juce::jmax(0, (int) std::lround(insR.end - insR.start)),
                                  juce::roundToInt(out(l.insSt)));
    o.insertLength = juce::roundToInt(out(l.insLen));
}

} // namespace mu_mod
