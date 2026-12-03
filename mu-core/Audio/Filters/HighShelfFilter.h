#pragma once

#include "FilterFamilies.h"

// type 14 — high shelf, fixed +12 dB gain, on the state-variable core (see SvfEqFilter). Cutoff is the corner
// frequency above which the shelf takes effect.
class HighShelfFilter : public SvfEqFilter<SvfEqKind::highShelf> {};
