#pragma once

#include "FilterFamilies.h"

// type 9 — 12 dB/oct all-pass on the state-variable core (see SvfEqFilter). Doesn't change magnitude but shifts phase
// around the cutoff — useful for phaser-style effects when mixed with the dry signal or chained in a serial network.
class Ap12Filter : public SvfEqFilter<SvfEqKind::allPass> {};
