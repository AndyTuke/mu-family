#pragma once

#include "FilterFamilies.h"

// type 6 — 24 dB/oct bandpass: the zero-delay-feedback Moog-style ladder (see LadderFilter24). Its centre gain, which
// climbs steeply with resonance, is divided out exactly, so the band stays at 0 dB at every resonance, as Bp12 does.
class Bp24Filter : public LadderFilter24<LadderMode::bandpass> {};
