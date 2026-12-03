#pragma once

#include "FilterFamilies.h"

// type 12 — peak / bell filter, fixed +12 dB gain, on the state-variable core (see SvfEqFilter). Centre
// frequency is the cutoff knob; Q scales from resonance.
class PeakFilter : public SvfEqFilter<SvfEqKind::peak> {};
