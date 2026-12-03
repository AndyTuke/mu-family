#pragma once

#include "FilterFamilies.h"

// type 11 — 6 dB/oct one-pole highpass (see OnePoleFilter6). Cheapest filter on offer; useful as a DC blocker /
// rumble cut more than a tonal filter.
class Hp6Filter : public OnePoleFilter6<true> {};
