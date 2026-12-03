#pragma once

#include "FilterFamilies.h"

// type 4 — 24 dB/oct lowpass: the zero-delay-feedback Moog-style ladder (see LadderFilter24).
class Lp24Filter : public LadderFilter24<LadderMode::lowpass> {};
