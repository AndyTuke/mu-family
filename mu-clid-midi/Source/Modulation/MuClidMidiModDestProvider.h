#pragma once

#include "UI/TableModDestProvider.h"       // mu-core: the table-driven destination provider
#include "Modulation/MuClidMidiModDest.h"

// The modulator panel's destination dropdown for the table in MuClidMidiModDest.h (UI only: the audio path never includes this).
namespace mu_clid_midi
{

inline ModDestProvider makeModDestProvider()
{
    return mu_mod::makeTableDestProvider(kModDestTable, kNumModDests);   // no insert effect: the dropdown is handed insert algorithm 0
}

} // namespace mu_clid_midi
