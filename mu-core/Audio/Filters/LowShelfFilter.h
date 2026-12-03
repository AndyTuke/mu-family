#pragma once

#include "FilterFamilies.h"

// type 13 — low shelf, fixed +12 dB gain, on the state-variable core (see SvfEqFilter). Cutoff is the corner
// frequency below which the shelf takes effect.
class LowShelfFilter : public SvfEqFilter<SvfEqKind::lowShelf> {};
