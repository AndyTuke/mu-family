#pragma once

#include "MuLimits.h"

namespace mu_clid
{

// The counts this product is built with. They go to ProcessorBase and to the parameter layout (so the two cannot disagree), and the
// product's own per-layer arrays are sized from them. mu-Clid MIDI-style products with no layers do not have one.
inline constexpr mu_limits::ProcessorLimits kLimits { 8, 0, 2, true, 8 };

// The standalone app has one stereo output, so it offers no separate ones; a DAW gets Out 1 to Out 8.
constexpr mu_limits::ProcessorLimits limitsFor(bool standalone) noexcept
{
    auto limits = kLimits;
    if (standalone) limits.directOuts = 0;
    return limits;
}

} // namespace mu_clid
