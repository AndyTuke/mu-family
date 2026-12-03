#pragma once

#include "FilterFamilies.h"

// type 5 — 24 dB/oct highpass: the zero-delay-feedback Moog-style ladder (see LadderFilter24), unity passband.
class Hp24Filter : public LadderFilter24<LadderMode::highpass> {};
