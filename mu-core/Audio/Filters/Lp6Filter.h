#pragma once

#include "FilterFamilies.h"

// type 7 — 6 dB/oct one-pole lowpass (see OnePoleFilter6); resonance has no effect.
class Lp6Filter : public OnePoleFilter6<false> {};
