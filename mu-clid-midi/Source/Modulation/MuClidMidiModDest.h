#pragma once

#include "Modulation/ModTarget.h"         // mu-core: the standard target row
#include "Modulation/EuclidModulation.h"  // mu-core: EuclidLanes

#include <string>

// μ-Clid MIDI's modulation targets: mu-Clid's Euclid rows (the same ids and the same r0_ parameters, so a modulator saved here
// means the same thing in mu-Clid), plus the Accent velocity knob, which is this product's own parameter. There are no voice,
// filter, insert or mixer rows: a MIDI effect has none of those. The Euclid rows are in the order the Euclid panel reports its
// live arcs (mu_ui::EuclidSnap), so a row index is also the arc index.
namespace mu_clid_midi
{

using ModDest = mu_mod::ModTarget;

inline constexpr ModDest kModDestTable[] = {
    { "euclid.a.hits",    "Euclid A Hits",          "Euclid A", "hitsA" },
    { "euclid.a.rotate",  "Euclid A Rotate",        "Euclid A", "rotA" },
    { "euclid.a.prePad",  "Euclid A Pre Pad",       "Euclid A", "prePadA" },
    { "euclid.a.postPad", "Euclid A Post Pad",      "Euclid A", "postPadA" },
    { "euclid.a.insSt",   "Euclid A Insert Start",  "Euclid A", "insStA" },
    { "euclid.a.insLen",  "Euclid A Insert Length", "Euclid A", "insLenA" },
    { "euclid.b.hits",    "Euclid B Hits",          "Euclid B", "hitsB" },
    { "euclid.b.rotate",  "Euclid B Rotate",        "Euclid B", "rotB" },
    { "euclid.b.prePad",  "Euclid B Pre Pad",       "Euclid B", "prePadB" },
    { "euclid.b.postPad", "Euclid B Post Pad",      "Euclid B", "postPadB" },
    { "euclid.b.insSt",   "Euclid B Insert Start",  "Euclid B", "insStB" },
    { "euclid.b.insLen",  "Euclid B Insert Length", "Euclid B", "insLenB" },
    { "euclid.c.hits",    "Euclid C Hits",          "Euclid C", "hitsC" },
    { "euclid.c.rotate",  "Euclid C Rotate",        "Euclid C", "rotC" },
    { "euclid.c.prePad",  "Euclid C Pre Pad",       "Euclid C", "prePadC" },
    { "euclid.c.postPad", "Euclid C Post Pad",      "Euclid C", "postPadC" },
    { "euclid.c.insSt",   "Euclid C Insert Start",  "Euclid C", "insStC" },
    { "euclid.c.insLen",  "Euclid C Insert Length", "Euclid C", "insLenC" },
    { "midi.accent",      "Accent",                 "MIDI",     "lite_accentAmt" },   // a whole parameter id, not an r0_ suffix
};

// The row indices: MUST match kModDestTable order.
enum ModDestIndex
{
    D_aHits, D_aRot, D_aPre, D_aPost, D_aInsSt, D_aInsLen,
    D_bHits, D_bRot, D_bPre, D_bPost, D_bInsSt, D_bInsLen,
    D_cHits, D_cRot, D_cPre, D_cPost, D_cInsSt, D_cInsLen,
    D_accent,
    kNumModDests,
    kNumEuclidDests = D_accent   // the rows before Accent are the Euclid rows, with ranges that follow the layout
};

static_assert((int) (sizeof(kModDestTable) / sizeof(kModDestTable[0])) == kNumModDests, "kModDestTable size must equal kNumModDests");

// The three generators' Euclid rows, for the shared Euclid helpers.
inline constexpr mu_mod::EuclidLanes kEuclidLanes[3] = {
    { D_aHits, D_aRot, D_aPre, D_aPost, D_aInsSt, D_aInsLen },
    { D_bHits, D_bRot, D_bPre, D_bPost, D_bInsSt, D_bInsLen },
    { D_cHits, D_cRot, D_cPre, D_cPost, D_cInsSt, D_cInsLen },
};

inline bool isValidModDest(const std::string& id)
{
    for (const auto& d : kModDestTable) if (id == d.id) return true;
    return false;
}

} // namespace mu_clid_midi
