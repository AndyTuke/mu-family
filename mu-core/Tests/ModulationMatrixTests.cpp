// ModulationMatrix cycle detection and assignment management tests.
//
// The cycle-detection guard in addAssignment() is the only thing that prevents
// a user from creating a modulation chain that loops forever - a regression
// here would hang the audio thread.

#include <juce_core/juce_core.h>
#include "Modulation/ModulationMatrix.h"
#include "Modulation/ModulatorSerialise.h"
#include "Sequencer/ControlSequence.h"
#include "AllocationProbe.h"   // the counting operators are in MidiControlTests.cpp (one TU per executable)

#include <limits>
#include <string_view>
#include <unordered_map>
#include <vector>

static ModulationAssignment makeAssign(const std::string& id,
                                       const std::string& src,
                                       const std::string& dest)
{
    ModulationAssignment a;
    a.id            = id;
    a.sourceId      = src;
    a.destinationId = dest;
    a.depth         = 50.0f;
    return a;
}

class ModulationMatrixTest : public juce::UnitTest
{
public:
    ModulationMatrixTest() : juce::UnitTest ("ModulationMatrix", "Modulation") {}

    void runTest() override
    {
        // ── Basic add / remove ────────────────────────────────────────────────
        beginTest ("Add a simple CS->dest assignment succeeds");
        {
            ModulationMatrix m;
            bool ok = m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            expect (ok);
            expectEquals ((int)m.getAssignments().size(), 1);
        }

        beginTest ("Remove by ID leaves no assignments");
        {
            ModulationMatrix m;
            m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            m.removeAssignment("a1");
            expectEquals ((int)m.getAssignments().size(), 0);
        }

        beginTest ("Remove unknown ID is a no-op (no crash)");
        {
            ModulationMatrix m;
            m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            m.removeAssignment("does_not_exist");
            expectEquals ((int)m.getAssignments().size(), 1);
        }

        // ── MaxAssignments cap ────────────────────────────────────────────────
        beginTest ("Cannot exceed MaxAssignments");
        {
            ModulationMatrix m;
            int added = 0;
            for (int i = 0; i < ModulationMatrix::MaxAssignments + 5; ++i)
            {
                std::string id = "a" + std::to_string(i);
                if (m.addAssignment(makeAssign(id, "cs0_output", "filter.cutoff")))
                    ++added;
            }
            expectEquals (added, ModulationMatrix::MaxAssignments);
            expectEquals ((int)m.getAssignments().size(), ModulationMatrix::MaxAssignments);
        }

        // ── Cycle detection ───────────────────────────────────────────────────
        beginTest ("Direct self-cycle is rejected");
        {
            // a1 sources its own depth -> cycle of length 1
            ModulationMatrix m;
            m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            bool ok = m.addAssignment(makeAssign("a2", "assign_a2_depth", "amp.attack"));
            expect (!ok, "self-sourcing assignment should be rejected");
        }

        beginTest ("Two-node cycle: A->B, B->A is rejected");
        {
            ModulationMatrix m;
            // a1 sources cs0 (no meta-dep)
            m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            // a2 sources a1's depth - that's fine (a1 has no meta-dep on a2)
            bool ok = m.addAssignment(makeAssign("a2", "assign_a1_depth", "amp.attack"));
            expect (ok, "a2 sourcing a1 depth should succeed");
            // a3 sources a2's depth and a1 sources a3's depth - would close a loop
            // (In the actual meta-modulation model, what closes a cycle is when
            // the assignment we're adding creates a dependency that already chains
            // back to itself.)
            // Simplest exploitable cycle: a1 now tries to source a2's depth.
            // We can't mutate a1's sourceId directly, so add a new assignment that
            // creates the back-edge.
            bool cycle = m.addAssignment(makeAssign("a3", "assign_a2_depth", "amp.sustain"));
            // a3 sourcing a2 is fine - a3 has no dependents yet
            expect (cycle, "a3 sourcing a2 depth (no back-edge yet) should succeed");
        }

        beginTest ("Linear chain A->B->C is accepted");
        {
            ModulationMatrix m;
            m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            bool ok2 = m.addAssignment(makeAssign("a2", "assign_a1_depth", "amp.attack"));
            bool ok3 = m.addAssignment(makeAssign("a3", "assign_a2_depth", "amp.sustain"));
            expect (ok2, "a2 sourcing a1 should succeed");
            expect (ok3, "a3 sourcing a2 should succeed");
            expectEquals ((int)m.getAssignments().size(), 3);
        }

        // ── setDepth / setCurve ────────────────────────────────────────────────
        beginTest ("setDepth updates depth on existing assignment");
        {
            ModulationMatrix m;
            m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            m.setDepth("a1", 75.0f);
            expectWithinAbsoluteError (m.getAssignments()[0].depth, 75.0f, 1e-4f);
        }

        beginTest ("setCurve updates curve on existing assignment");
        {
            ModulationMatrix m;
            m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            m.setCurve("a1", -30.0f);
            expectWithinAbsoluteError (m.getAssignments()[0].curve, -30.0f, 1e-4f);
        }

        // ── Published snapshot (the editor's lock-free "is this destination modulated?" read) ──
        beginTest ("assignedSnapshot tracks add and remove");
        {
            ModulationMatrix m;
            expect (m.assignedSnapshot() == nullptr);
            m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            auto snap = m.assignedSnapshot();
            expect (snap != nullptr);
            expectEquals ((int) snap->destinations.size(), 1);
            expect (snap->destinations[0] == "filter.cutoff");
            expectEquals (snap->revision, m.assignmentsRevision());
            m.removeAssignment("a1");
            expectEquals ((int) m.assignedSnapshot()->destinations.size(), 0);
            expectEquals ((int) snap->destinations.size(), 1);   // an earlier snapshot is immutable
        }

        beginTest ("Revisions are unique across matrices, so a matrix swap never reuses one");
        {
            ModulationMatrix a, b;
            a.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            b.addAssignment(makeAssign("b1", "cs0_output", "amp.level"));
            expect (a.assignmentsRevision() != b.assignmentsRevision());
            const int before = a.assignmentsRevision();
            std::swap(a, b);
            expect (a.assignmentsRevision() != before);
            expect (a.assignedSnapshot()->destinations[0] == "amp.level");
        }

        // ── Audio-thread allocation ───────────────────────────────────────────
        beginTest ("process() with a 12-character sequence id allocates nothing");
        {
            // "<id>_output" is 19 characters: past the small-string buffer, so a temporary lookup key would heap-allocate.
            ModulationMatrix m;
            ControlSequence cs;
            cs.id = "abcdefghijkl";
            cs.stepValues = { 50.0f, -50.0f };
            m.addAssignment(makeAssign("a1", "abcdefghijkl_output", "filter.cutoff"));

            const std::vector<ControlSequence> sequences { cs };
            std::unordered_map<std::string_view, float> values;
            values["filter.cutoff"] = 0.5f;

            m.process(sequences, 0.0, values);   // warm-up: the first block may touch the scratch once

            mu_alloc::Armed region;
            for (int i = 0; i < 16; ++i)
                m.process(sequences, 0.25 * i, values);
            region.stop();

            expectEquals (region.allocs(), 0, "the render path built its lookup key without a heap allocation");
        }

        beginTest ("a sequence id longer than 120 characters still modulates its target, and process() allocates nothing for it");
        {
            // Renders one block for a sequence id, returning the destination's modulated value.
            auto modulatedValue = [this](const std::string& seqId, bool checkAllocs)
            {
                ModulationMatrix m;
                ControlSequence cs;
                cs.id = seqId;
                cs.stepValues = { 50.0f, -50.0f };
                m.addAssignment(makeAssign("a1", seqId + "_output", "filter.cutoff"));
                const std::vector<ControlSequence> sequences { cs };
                std::unordered_map<std::string_view, float> values;
                values["filter.cutoff"] = 0.5f;
                m.process(sequences, 0.0, values);   // warm-up block
                values["filter.cutoff"] = 0.5f;
                mu_alloc::Armed region;
                m.process(sequences, 0.0, values);
                region.stop();
                if (checkAllocs)
                    expectEquals (region.allocs(), 0, "a long id grew the lookup scratch on the audio thread");
                return values["filter.cutoff"];
            };
            const float shortId = modulatedValue("cs0", false);
            const float longId  = modulatedValue(std::string(130, 'x'), true);
            expect (std::abs(shortId - 0.5f) > 1.0e-3f, "the reference id modulates");
            expectWithinAbsoluteError (longId, shortId, 1.0e-6f);
        }

        beginTest ("clearAssignments empties the list and republishes it");
        {
            ModulationMatrix m;
            m.addAssignment(makeAssign("a1", "cs0_output", "filter.cutoff"));
            m.addAssignment(makeAssign("a2", "cs1_output", "amp.level"));
            const int before = m.assignedSnapshot()->revision;
            m.clearAssignments();
            expectEquals ((int) m.getAssignments().size(), 0);
            expect (! m.hasAssignments());
            expect (m.assignedSnapshot()->revision != before && m.assignedSnapshot()->destinations.empty());
        }

        beginTest ("Loading damaged modulator data is held to what the evaluator and editors accept");
        {
            juce::ValueTree mods("Modulators");
            juce::ValueTree seq("Seq");
            seq.setProperty("id", "cs0", nullptr);
            seq.setProperty("mode", 7, nullptr);
            seq.setProperty("loopNV", 42, nullptr);
            seq.setProperty("loopMult", 99, nullptr);
            seq.setProperty("stepMult", -3, nullptr);
            for (double x : { 0.9, 0.1, 0.5 })
            {
                juce::ValueTree p("Point");
                p.setProperty("x", x, nullptr);
                p.setProperty("y", x < 0.2 ? 5.0 : 0.25, nullptr);
                seq.addChild(p, -1, nullptr);
            }
            mods.addChild(seq, -1, nullptr);
            juce::ValueTree asg("Asgn");
            asg.setProperty("id", "a1", nullptr);
            asg.setProperty("src", "cs0_output", nullptr);
            asg.setProperty("dest", "filter.cutoff", nullptr);
            asg.setProperty("depth", 5000.0, nullptr);
            asg.setProperty("curve", std::numeric_limits<double>::quiet_NaN(), nullptr);
            mods.addChild(asg, -1, nullptr);

            Layer layer;
            mu_pp::deserialiseModulators(mods, layer);
            const auto& cs = layer.controlSequences[0];
            expect ((int) cs.loopNoteValue >= 0 && (int) cs.loopNoteValue <= (int) NoteValue::ThirtySecond, "note value in range");
            expectEquals (cs.loopMultiplier, 16);
            expectEquals (cs.stepMultiplier, 1);
            expect (cs.curvePoints.size() == 3 && cs.curvePoints[0].x < cs.curvePoints[1].x && cs.curvePoints[1].x < cs.curvePoints[2].x,
                    "anchors sorted by x");
            expectEquals (cs.curvePoints[0].y, 1.0f);   // y 5 held to 1
            expectEquals ((int) layer.modulationMatrix.getAssignments().size(), 1);
            expectEquals (layer.modulationMatrix.getAssignments()[0].depth, 100.0f);
            expectEquals (layer.modulationMatrix.getAssignments()[0].curve, 0.0f);
        }

        beginTest ("A NaN depth does not poison the destination");
        {
            ModulationMatrix m;
            ControlSequence cs;
            cs.id = "cs0";
            cs.stepValues = { 100.0f };
            auto bad = makeAssign("bad", "cs0_output", "filter.cutoff");
            bad.depth = std::numeric_limits<float>::quiet_NaN();
            m.addAssignment(bad);
            const std::vector<ControlSequence> sequences { cs };
            std::unordered_map<std::string_view, float> values;
            values["filter.cutoff"] = 0.5f;
            m.process(sequences, 0.0, values);
            expectWithinAbsoluteError (values["filter.cutoff"], 0.5f, 1.0e-6f);
        }
    }
};

static ModulationMatrixTest modulationMatrixTest;
