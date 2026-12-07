#pragma once

#include <juce_data_structures/juce_data_structures.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <thread>
#include "Sequencer/Layer.h"
#include "Modulation/ModulationAssignment.h"
#include "Audio/AlgorithmNames.h"

// Generic modulator serialisation — the per-slot ControlSequences +
// ModulationMatrix assignments are mu-core types, so the (de)serialise lives in
// mu-core and every product shares it (no duplication). It operates on the
// shared Layer base; a product passes its own source/destination ID
// validators (mu-clid → ModDest::, mu-tant → its kModDestTable) so invalid
// assignments are dropped per-product. Pass empty validators to skip the check
// (the ModulationMatrix still rejects cycles / overflow on add).

namespace mu_pp {

// Optional per-product validator for a modulation source / destination ID.
using ModIdValidator = std::function<bool(const std::string&)>;

// Write an enum value as its stable name string; falls back to the integer if
// the index is out of range.
inline juce::var enumName(const char* const* table, int idx)
{
    if (const char* n = mu_audio::nameFromIndex(table, idx))
        return juce::var(juce::String(n));
    return juce::var(idx);
}

// Read an enum property as int whether it was written as a name string or a
// legacy integer index.
inline int readEnumIndex(const juce::ValueTree& tree,
                         const juce::Identifier& propId,
                         const char* const* nameTable,
                         int defaultIndex)
{
    if (! tree.hasProperty(propId))
        return defaultIndex;

    const auto v = tree.getProperty(propId);
    if (v.isString())
    {
        const int idx = mu_audio::indexFromName(nameTable, v.toString());
        if (idx >= 0)
            return idx;
    }
    return (int) v;
}

// A saved number held to [lo, hi]; a missing, NaN or infinite one becomes `fallback`.
inline float finiteOr(float v, float lo, float hi, float fallback) noexcept
{
    return std::isfinite(v) ? juce::jlimit(lo, hi, v) : fallback;
}

// Holds a loaded sequence's loop and step timing inside what the editors offer, so a damaged or hand-edited
// state cannot leave an enum out of range (it indexes the editors' tables) or a multiplier that makes the loop empty.
inline void sanitiseTiming(ControlSequence& cs) noexcept
{
    auto noteValue = [](NoteValue v) { return (int) v >= 0 && (int) v <= (int) NoteValue::ThirtySecond ? v : NoteValue::Whole; };
    auto noteMod   = [](NoteMod v)   { return (int) v >= 0 && (int) v <= (int) NoteMod::Dotted ? v : NoteMod::None; };
    cs.mode           = (int) cs.mode     == 0 || (int) cs.mode     == 1 ? cs.mode     : ControlSequence::Mode::Stepped;
    cs.polarity       = (int) cs.polarity == 0 || (int) cs.polarity == 1 ? cs.polarity : ControlSequence::Polarity::Unipolar;
    cs.loopNoteValue  = noteValue(cs.loopNoteValue);
    cs.loopNoteMod    = noteMod(cs.loopNoteMod);
    cs.stepNoteValue  = noteValue(cs.stepNoteValue);
    cs.stepNoteMod    = noteMod(cs.stepNoteMod);
    cs.loopMultiplier = juce::jlimit(1, 16, cs.loopMultiplier);   // NoteLengthControl::kMaxMultiplier
    cs.stepMultiplier = juce::jlimit(1, 16, cs.stepMultiplier);
}

// Serialise all ControlSequences + ModulationMatrix assignments for `slot` into
// a <Modulators> ValueTree subtree.
// Marks modulator data saved under the family depth standard (depth = % of the target knob's
// range, Modulation/ModTarget.h). Data without it predates the standard; a product whose old
// depth units differed upgrades it on load (mu-Clid's pad targets).
inline constexpr const char* kDepthUnitsProperty = "depthUnits";
inline constexpr const char* kDepthUnitsRange    = "range";

inline juce::ValueTree serialiseModulators(const Layer& slot)
{
    juce::ValueTree mods("Modulators");
    mods.setProperty(kDepthUnitsProperty, kDepthUnitsRange, nullptr);

    // Copy the modulators under the lock, then write from the copies: a host may ask for the state from a thread
    // other than the one editing them (an autosave while an LFO is being drawn), and the editors resize these vectors.
    std::vector<ControlSequence>      sequences;
    std::vector<ModulationAssignment> assignments;
    {
        mu_core::ScopedSpinLock hold(slot.modLock);
        sequences   = slot.controlSequences;
        assignments = slot.modulationMatrix.getAssignments();
    }

    for (const auto& cs : sequences)
    {
        juce::ValueTree seq("Seq");
        seq.setProperty("id",       juce::String(cs.id),                                               nullptr);
        seq.setProperty("mode",     enumName(mu_audio::kModulatorModeNames,     (int)cs.mode),          nullptr);
        seq.setProperty("polarity", enumName(mu_audio::kModulatorPolarityNames, (int)cs.polarity),      nullptr);
        seq.setProperty("loopNV",   enumName(mu_audio::kNoteValueNames,         (int)cs.loopNoteValue), nullptr);
        seq.setProperty("loopMod",  enumName(mu_audio::kNoteModNames,           (int)cs.loopNoteMod),   nullptr);
        seq.setProperty("loopMult", cs.loopMultiplier,                                                  nullptr);
        seq.setProperty("stepNV",   enumName(mu_audio::kNoteValueNames,         (int)cs.stepNoteValue), nullptr);
        seq.setProperty("stepMod",  enumName(mu_audio::kNoteModNames,           (int)cs.stepNoteMod),   nullptr);
        seq.setProperty("stepMult", cs.stepMultiplier,                                                  nullptr);

        for (const auto v : cs.stepValues)
        {
            juce::ValueTree st("Step");
            st.setProperty("v", v, nullptr);
            seq.addChild(st, -1, nullptr);
        }
        for (const auto& pt : cs.curvePoints)
        {
            juce::ValueTree p("Point");
            p.setProperty("x",   pt.x,                          nullptr);
            p.setProperty("y",   pt.y,                          nullptr);
            p.setProperty("bez", pt.hasBezierHandle ? 1 : 0,    nullptr);
            p.setProperty("hx",  pt.handleX,                    nullptr);
            p.setProperty("hy",  pt.handleY,                    nullptr);
            seq.addChild(p, -1, nullptr);
        }

        mods.addChild(seq, -1, nullptr);
    }

    for (const auto& a : assignments)
    {
        juce::ValueTree asgn("Asgn");
        asgn.setProperty("id",    juce::String(a.id),            nullptr);
        asgn.setProperty("src",   juce::String(a.sourceId),      nullptr);
        asgn.setProperty("dest",  juce::String(a.destinationId), nullptr);
        asgn.setProperty("depth", a.depth,                       nullptr);
        asgn.setProperty("curve", a.curve,                       nullptr);
        mods.addChild(asgn, -1, nullptr);
    }

    return mods;
}

// Deserialise a <Modulators> ValueTree into `slot`. `isValidSource`/`isValidDest`
// (if set) gate each assignment; empty validators skip the check. Returns a list
// of dropped-assignment descriptions (empty on success).
inline juce::StringArray deserialiseModulators(const juce::ValueTree& mods, Layer& slot,
                                               const ModIdValidator& isValidSource = {},
                                               const ModIdValidator& isValidDest   = {})
{
    juce::StringArray dropped;

    if (!mods.isValid() || mods.getType() != juce::Identifier("Modulators"))
        return dropped;

    while (slot.modLock.exchange(true, std::memory_order_acquire))
        std::this_thread::yield();

    for (int ci = 0; ci < mods.getNumChildren(); ++ci)
    {
        auto node = mods.getChild(ci);

        if (node.getType() == juce::Identifier("Seq"))
        {
            const juce::String id = node.getProperty("id").toString();
            for (auto& cs : slot.controlSequences)
            {
                if (juce::String(cs.id) != id) continue;
                cs.mode          = (ControlSequence::Mode)     readEnumIndex(node, "mode",     mu_audio::kModulatorModeNames,     (int)cs.mode);
                cs.polarity      = (ControlSequence::Polarity) readEnumIndex(node, "polarity", mu_audio::kModulatorPolarityNames, (int)cs.polarity);
                cs.loopNoteValue = (NoteValue)                 readEnumIndex(node, "loopNV",   mu_audio::kNoteValueNames,         (int)cs.loopNoteValue);
                cs.loopNoteMod   = (NoteMod)                   readEnumIndex(node, "loopMod",  mu_audio::kNoteModNames,           (int)cs.loopNoteMod);
                cs.loopMultiplier =                            (int)node.getProperty("loopMult", cs.loopMultiplier);
                cs.stepNoteValue = (NoteValue)                 readEnumIndex(node, "stepNV",   mu_audio::kNoteValueNames,         (int)cs.stepNoteValue);
                cs.stepNoteMod   = (NoteMod)                   readEnumIndex(node, "stepMod",  mu_audio::kNoteModNames,           (int)cs.stepNoteMod);
                cs.stepMultiplier =                            (int)node.getProperty("stepMult", cs.stepMultiplier);
                sanitiseTiming(cs);

                cs.stepValues.clear();
                cs.curvePoints.clear();
                for (int j = 0; j < node.getNumChildren(); ++j)
                {
                    auto child = node.getChild(j);
                    if (child.getType() == juce::Identifier("Step"))
                    {
                        cs.stepValues.push_back(finiteOr((float)(double)child.getProperty("v", 0.0), -100.0f, 100.0f, 0.0f));
                    }
                    else if (child.getType() == juce::Identifier("Point"))
                    {
                        ControlSequence::CurvePoint pt;
                        pt.x               = (float)(double)child.getProperty("x", 0.0);
                        pt.y               = (float)(double)child.getProperty("y", 0.0);
                        pt.hasBezierHandle = (int)child.getProperty("bez", 0) != 0;
                        pt.handleX         = (float)(double)child.getProperty("hx", 0.0);
                        pt.handleY         = (float)(double)child.getProperty("hy", 0.0);
                        pt.x       = finiteOr(pt.x, 0.0f, 1.0f, 0.0f);
                        pt.y       = finiteOr(pt.y, -1.0f, 1.0f, 0.0f);
                        pt.handleX = finiteOr(pt.handleX, -1.0f, 1.0f, 0.0f);
                        pt.handleY = finiteOr(pt.handleY, -2.0f, 2.0f, 0.0f);
                        cs.curvePoints.push_back(pt);
                    }
                }
                // The evaluator and the editor assume anchors sorted by x; a hand-edited preset may not be.
                std::stable_sort(cs.curvePoints.begin(), cs.curvePoints.end(),
                                 [](const ControlSequence::CurvePoint& a, const ControlSequence::CurvePoint& b) { return a.x < b.x; });

                // Self-heal: a mode/data mismatch — a preset with mode="Smooth" but
                // only <Step>s (or mode="Stepped" with only <Point>s) — would load
                // with the active mode's array empty, so evaluate() outputs a
                // constant 0: modulation that looks wired but is silently inert.
                // Flip the mode to match the data actually present. Both-empty is a
                // legitimately undrawn LFO, so it's left alone.
                if (cs.mode == ControlSequence::Mode::Smooth
                        && cs.curvePoints.empty() && ! cs.stepValues.empty())
                {
                    cs.mode = ControlSequence::Mode::Stepped;
                }
                else if (cs.mode == ControlSequence::Mode::Stepped
                        && cs.stepValues.empty() && ! cs.curvePoints.empty())
                {
                    cs.mode = ControlSequence::Mode::Smooth;
                }

                break;
            }
        }
        else if (node.getType() == juce::Identifier("Asgn"))
        {
            ModulationAssignment a;
            a.id            = node.getProperty("id").toString().toStdString();
            a.sourceId      = node.getProperty("src").toString().toStdString();
            a.destinationId = node.getProperty("dest").toString().toStdString();
            a.depth         = (float)(double)node.getProperty("depth", 0.0);
            a.curve         = (float)(double)node.getProperty("curve", 0.0);
            a.depth         = finiteOr(a.depth, -100.0f, 100.0f, 0.0f);   // the matrix contract: -100..+100
            a.curve         = finiteOr(a.curve, -100.0f, 100.0f, 0.0f);

            if (isValidSource && ! isValidSource(a.sourceId))
            {
                dropped.add("invalid source '" + juce::String(a.sourceId) + "'");
                continue;
            }
            if (isValidDest && ! isValidDest(a.destinationId))
            {
                dropped.add("invalid destination '" + juce::String(a.destinationId) + "'");
                continue;
            }

            if (! slot.modulationMatrix.addAssignment(a))
                dropped.add("matrix rejected '" + juce::String(a.destinationId) + "' (cycle or full)");
        }
    }

    slot.modLock.store(false, std::memory_order_release);
    return dropped;
}

// Clear all CS step/curve data + matrix assignments before a deserialise so
// successive preset loads don't accumulate state.
inline void clearModulators(Layer& slot)
{
    while (slot.modLock.exchange(true, std::memory_order_acquire))
        std::this_thread::yield();

    slot.modulationMatrix.clearAssignments();   // one cache rebuild, so the lock is held briefly

    for (auto& cs : slot.controlSequences)
    {
        cs.stepValues.clear();
        cs.curvePoints.clear();
    }

    slot.modLock.store(false, std::memory_order_release);
}


// ── Pre-format-2 per-channel data ────────────────────────────────────────────
// States saved before the composed slot state (Persistence/LayerState.h) kept each channel's
// modulators in the APVTS state as
//   <VoiceData> <Voice idx="N"> <Modulators .../> [product extras] </Voice> ... </VoiceData>
// mu_pp::composeLegacyState moves each <Voice> into its slot; these name that old shape.
inline constexpr const char* kChannelDataTag = "VoiceData";
inline constexpr const char* kChannelNodeTag = "Voice";

} // namespace mu_pp

// Layer's base persistence hooks: the modulators, gated by the layer's own destination validator.
inline void Layer::writeExtras(juce::ValueTree& node) const
{
    node.appendChild(mu_pp::serialiseModulators(*this), nullptr);
}

inline void Layer::applyExtras(const juce::ValueTree& node)
{
    mu_pp::clearModulators(*this);
    mu_pp::deserialiseModulators(node.getChildWithName("Modulators"), *this, {},
                                 [this](const std::string& id) { return isValidDest(id); });
}
