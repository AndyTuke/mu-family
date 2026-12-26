#pragma once

#include <juce_core/juce_core.h>
#include <cstring>
#include <iterator>
#include "Audio/InsertSlotConfig.h"   // for the kInsertAlgoCount cross-check below

// Stage 35 Step 1: stable algorithm-name tables for the v2 preset format.
//
// Preset XML (.muRhythm / .muClid, v2+) saves algorithm-selector parameters as
// string names rather than raw integer indices. That way the user can reorder /
// insert / remove algorithms in the dispatch table without invalidating every
// saved preset — the names stay stable across releases, the indices don't.
//
// Hot rules:
//   - Names are APPEND-ONLY. Adding a new algorithm at the END of the dispatch
//     table is safe — existing preset names resolve to the same algorithms.
//     Inserting in the middle or reordering changes the index but old preset
//     names will still resolve to the right algorithm via the name table.
//   - Names must NEVER change after a public release. A typo fix or rename
//     requires an alias entry pointing the old name at the same index, so
//     existing presets keep loading.
//   - Names are ASCII, no spaces — they end up as XML attribute values and we
//     want them grep-able and hand-edit-able.
//
// FX (Effect / Reverb) algorithms get their stable IDs from
// `FXAlgorithmRegistry::effectAlgorithms()[i].id` / `reverbAlgorithms()[i].id`
// already (see Source/FX/FXAlgorithmDef.h). The tables in this header cover
// the two registries that don't have an equivalent: per-voice insert (driveChar)
// and per-voice filter (filterType).

namespace mu_audio {

// driveChar 0..15. Order MUST match InsertProcessor::dispatch[] in
// Source/Audio/InsertProcessor.cpp — that's the audio-thread lookup. Nullptr-
// terminated for size-introspection.
inline const char* const kInsertAlgorithmNames[] = {
    "None",         // 0
    "SoftClip",     // 1
    "HardClip",     // 2
    "Fold",         // 3
    "Bitcrusher",   // 4
    "Clipper",      // 5
    "EQ",           // 6
    "Compressor",   // 7
    "Limiter",      // 8
    "RingMod",      // 9
    "TapeSat",      // 10
    "Karplus",      // 11
    "Vocoder",      // 12
    "VocoderSt",    // 13
    "Overdrive",    // 14
    "TapeDelay",    // 15
    "TapeSpring",   // 16
    "Chorus",       // 17
    "Flanger",      // 18
    "Phaser",       // 19
    "PitchDelay",   // 20
    "Tremolo",      // 21
    "AutoPan",      // 22
    "Gate",         // 23
    "Waveshaper",   // 24
    "Comb",         // 25
    "FreqShift",    // 26
    "Formant",      // 27
    "Stutter",      // 28
    "LoFi",         // 29
    nullptr
};

// filterType 0..15. Order MUST match MultiModeFilter::algorithms[] in
// Source/Audio/MultiModeFilter.cpp.
inline const char* const kFilterTypeNames[] = {
    "LP12",         // 0
    "HP12",         // 1
    "BP12",         // 2
    "Notch12",      // 3
    "LP24",         // 4
    "HP24",         // 5
    "BP24",         // 6
    "LP6",          // 7
    "CombPlus",     // 8
    "AP12",         // 9
    "Notch24",      // 10
    "HP6",          // 11
    "Peak",         // 12
    "LowShelf",     // 13
    "HighShelf",    // 14
    "CombMinus",    // 15
    nullptr
};

// FX algorithm IDs mirror FXAlgorithmRegistry::effectAlgorithms()[i].id /
// reverbAlgorithms()[i].id. Duplicated here so non-UI code (preset save /
// load) can consume the names without including the heavier registry header.
// MUST stay in lock-step with the registry — adding a new effect there
// requires appending an entry here too.

// eff_algo 0..3 (chorus/flanger/phaser/echo). Registry currently caps at 4
// entries despite the APVTS range 0..7 (unused slots reserved for v2 plugins).
inline const char* const kEffectAlgorithmNames[] = {
    "chorus",       // 0
    "flanger",      // 1
    "phaser",       // 2
    "echo",         // 3
    nullptr
};

// rev_algo 0..3 (room/hall/plate/spring).
inline const char* const kReverbAlgorithmNames[] = {
    "room",         // 0
    "hall",         // 1
    "plate",        // 2
    "spring",       // 3
    nullptr
};

// modulator enum names. ControlSequence's `Mode`, `Polarity`, and the
// timing enums `NoteValue` / `NoteMod` live in Source/Sequencer/ControlSequence.h
// and Source/Sequencer/Rhythm.h respectively. They're saved by serialiseModulators
// as raw int indices — same drift hazard as the per-channel algorithm selectors
// fixed in Stage 35 step 1, just in the modulator subtree. Name tables here
// drive the v2-name-string serialisation; the deserialiser accepts either a
// name string or an int (legacy compat).

// ControlSequence::Mode { Smooth, Stepped }
inline const char* const kModulatorModeNames[] = {
    "Smooth",       // 0
    "Stepped",      // 1
    nullptr
};

// ControlSequence::Polarity { Unipolar, Bipolar }
inline const char* const kModulatorPolarityNames[] = {
    "Unipolar",     // 0
    "Bipolar",      // 1
    nullptr
};

// NoteValue { Whole, Half, Quarter, Eighth, Sixteenth, ThirtySecond }
inline const char* const kNoteValueNames[] = {
    "Whole",        // 0
    "Half",         // 1
    "Quarter",      // 2
    "Eighth",       // 3
    "Sixteenth",    // 4
    "ThirtySecond", // 5
    nullptr
};

// NoteMod { None, Triplet, Dotted }
inline const char* const kNoteModNames[] = {
    "None",         // 0
    "Triplet",      // 1
    "Dotted",       // 2
    nullptr
};

// Logic { OR, AND, XOR, AOnly, BOnly } — used by the product's per-channel logic selector.
// Persisted via kRhythmParamDefs as an Int today; Stage 35 follow-up could
// upgrade this entry to AlgorithmIndex pointing at the table below so
// reordering Logic enumerators stays preset-safe.
inline const char* const kLogicNames[] = {
    "OR",           // 0
    "AND",          // 1
    "XOR",          // 2
    "AOnly",        // 3
    "BOnly",        // 4
    nullptr
};

// Look up algorithm index for a given name. Returns -1 if not found.
// Linear scan — called only from preset save/load paths (interactive), so the
// O(N) cost is irrelevant.
inline int indexFromName(const char* const* table, const juce::String& name) noexcept
{
    if (table == nullptr) return -1;
    for (int i = 0; table[i] != nullptr; ++i)
        if (name == table[i])
            return i;
    return -1;
}

// Look up name for a given index. Returns nullptr if out of range. Caller
// should check and fall back to writing the integer index as a last resort
// (a fresh-from-save preset should never hit this; only would happen if the
// in-memory algorithm field somehow held a value outside the dispatch range).
inline const char* nameFromIndex(const char* const* table, int idx) noexcept
{
    if (table == nullptr || idx < 0) return nullptr;
    for (int i = 0; table[i] != nullptr; ++i)
        if (i == idx) return table[i];
    return nullptr;
}

// Count entries in a null-terminated name table. constexpr-evaluable on the
// inline tables above so the compiler folds size() at compile time.
inline constexpr int countNames(const char* const* table) noexcept
{
    int n = 0;
    while (table[n] != nullptr) ++n;
    return n;
}

// Pre-folded sizes. Prefer these over `countNames(kInsertAlgorithmNames)` at
// call sites where readability matters — same value, no function call.
// `std::size(arr) - 1` skips the trailing nullptr terminator. Works as a
// constexpr because the array's bound is a compile-time constant.
inline constexpr int kInsertAlgorithmCount = (int) (std::size(kInsertAlgorithmNames) - 1);
// The last algorithm index when the algorithm list ended at VocoderSt. Preset files written before the format-2 rows
// stored a parameter as a 0..1 fraction of its range, so an insert algorithm's fraction means "index / 13": appending
// to the list (Overdrive) would read each of those as the next algorithm up. Such a row is read on this scale instead.
inline constexpr int kLegacyNormalisedInsertAlgoMax = 13;
inline constexpr int kFilterTypeCount      = (int) (std::size(kFilterTypeNames) - 1);
inline constexpr int kLogicCount           = (int) (std::size(kLogicNames) - 1);

// Cross-check with the UI slot table and the processor — must all agree.
static_assert(kInsertAlgorithmCount == mu_ui::kInsertAlgoCount,
              "kInsertAlgorithmNames length != mu_ui::kInsertAlgoCount — update both tables");

// Canonical filter-type dropdown population helper — shared across all mu-family
// products so the display order is always the same. Item ID = algorithm index + 1,
// which matches the integer stored in the per-product "flt_type" APVTS param
// (AudioParameterInt(0, 15, 0)). Call as:
//   mu_audio::populateFilterTypeDropdown([&d](const char* n, int id){ d.addItem(n, id); });
//
// Display order: LP family (6/12/24) → BP family → HP family → Notch → AP → Comb → EQ.
// Matches mu-clid's FilterSubsection ordering (see FilterSubsection.cpp).
template <typename AddItemFn>
inline void populateFilterTypeDropdown(AddItemFn&& addItem)
{
    // kFilterTypeNames index → ID (= index + 1) → display name
    addItem("LP 6",    8);  addItem("LP 12",   1);
    addItem("LP 24",   5);  addItem("BP 12",   3);
    addItem("BP 24",   7);  addItem("HP 6",   12);
    addItem("HP 12",   2);  addItem("HP 24",   6);
    addItem("Notch",   4);  addItem("Notch 24",11);
    addItem("AP 12",  10);  addItem("Comb +",   9);
    addItem("Comb -", 16);  addItem("Peak",    13);
    addItem("Lo Shf", 14);  addItem("Hi Shf",  15);
}

// One row of the insert-algorithm selector: which algorithm (its index in kInsertAlgorithmNames), the name the menu shows,
// and where it sits in the list. The menu is sorted by `order` (ties keep table order), so reordering the list is a
// one-number edit here and a new algorithm is one appended row; nothing else (item ids, stored indices) is touched.
struct InsertMenuEntry
{
    int         algoIndex;   // index in kInsertAlgorithmNames / InsertProcessor::dispatch[]
    const char* menuName;    // the text shown in the selector
    int         order;       // display position, ascending (gaps allowed, so a row can slot in between)
};

// The family's insert menu: alphabetical with None first. Item ID shown to the selector = algoIndex + 1.
inline constexpr InsertMenuEntry kInsertMenu[] = {
    {  0, "None",        10 },
    {  6, "3-Band EQ",   20 },
    { 22, "Auto Pan",    25 },
    {  4, "Bitcrusher",  30 },
    { 17, "Chorus",      35 },
    {  5, "Clipper",     40 },
    { 25, "Comb",        45 },
    {  7, "Compressor",  50 },
    { 18, "Flanger",     55 },
    {  3, "Fold",        60 },
    { 27, "Formant",     62 },
    { 26, "Freq Shift",  64 },
    { 23, "Gate",        65 },
    {  2, "Hard Clip",   70 },
    { 11, "Karplus",     80 },
    {  8, "Limiter",     90 },
    { 29, "Lo-Fi",       95 },
    { 14, "Overdrive",  100 },
    { 19, "Phaser",     102 },
    { 20, "Pitch Delay", 104 },
    {  9, "Ring Mod",   110 },
    {  1, "Soft Clip",  120 },
    { 28, "Stutter",    122 },
    { 15, "Tape Delay", 125 },
    { 16, "Tape Spring", 126 },
    { 10, "Tape Sat",   130 },
    { 21, "Tremolo",    135 },
    { 12, "Vocoder",    140 },
    { 13, "Vocoder St", 150 },
    { 24, "Waveshaper", 160 },
};

static_assert((int) std::size(kInsertMenu) == mu_ui::kInsertAlgoCount, "kInsertMenu must list every insert algorithm once");

// The name the user knows an insert algorithm by.
inline const char* insertMenuName(int algoIndex) noexcept
{
    for (const auto& row : kInsertMenu)
        if (row.algoIndex == algoIndex) return row.menuName;
    return "";
}

// Fill an insert-algorithm selector in kInsertMenu order, shared by the voice insert, the master inserts and mu-link's master
// FX. Item ID = algorithm index + 1. Call as:
//   mu_audio::populateInsertAlgoDropdown([&d](const char* n, int id){ d.addItem(n, id); });
template <typename AddItemFn>
inline void populateInsertAlgoDropdown(AddItemFn&& addItem)
{
    // Visit the rows by ascending `order` (a selection pass, the table is tiny and this runs on the message thread).
    bool used[std::size(kInsertMenu)] = {};
    for (size_t n = 0; n < std::size(kInsertMenu); ++n)
    {
        size_t best = std::size(kInsertMenu);
        for (size_t i = 0; i < std::size(kInsertMenu); ++i)
            if (! used[i] && (best == std::size(kInsertMenu) || kInsertMenu[i].order < kInsertMenu[best].order))
                best = i;
        used[best] = true;
        addItem(kInsertMenu[best].menuName, kInsertMenu[best].algoIndex + 1);
    }
}

} // namespace mu_audio
