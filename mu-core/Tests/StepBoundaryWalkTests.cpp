// The in-block step walk (Sequencer/StepBoundaryWalk.h): each 1/16 boundary inside a block gets its own pass on the
// sample it falls on, a block that starts a hair behind the furthest beat already walked does not walk it again, and
// a real jump back (a step or more) or a reset walks from the block's own start.

#include <juce_core/juce_core.h>
#include "Sequencer/StepBoundaryWalk.h"

#include <vector>

class StepBoundaryWalkTest : public juce::UnitTest
{
public:
    StepBoundaryWalkTest() : juce::UnitTest ("Step boundary walk", "Sequencer") {}

    struct Pass { double beat; int offset; };

    // One block's passes.
    static std::vector<Pass> walkBlock (mu_core::StepBoundaryWalk& w, double startBeat, double bps, int n, double step)
    {
        std::vector<Pass> out;
        w.walk (startBeat, bps, n, step, [&out] (double beat, int offset) { out.push_back ({ beat, offset }); });
        return out;
    }

    void runTest() override
    {
        constexpr double kStep = 0.25;                     // a 1/16 in beats
        constexpr double kBps  = (120.0 / 60.0) / 48000.0; // 120 bpm at 48 kHz: a step is 6000 samples

        beginTest ("each boundary inside a block gets a pass on its own sample; one past the last sample belongs to the next block");
        {
            mu_core::StepBoundaryWalk w;
            // 13000 samples from beat 0: the start, then boundaries at samples 6000 and 12000.
            const auto p = walkBlock (w, 0.0, kBps, 13000, kStep);
            expectEquals ((int) p.size(), 3);
            if (p.size() == 3)
            {
                expectEquals (p[0].offset, 0);
                expectEquals (p[1].offset, 6000);
                expectEquals (p[2].offset, 12000);
                expectWithinAbsoluteError (p[2].beat, 2 * kStep, 1e-12);
            }
            // A block whose sample after its last sits on the boundary: the boundary is not walked here.
            mu_core::StepBoundaryWalk v;
            expectEquals ((int) walkBlock (v, 0.0, kBps, 6000, kStep).size(), 1, "a boundary at sample n is the next block's");
        }

        beginTest ("a block starting two samples behind a boundary the last block walked on its last sample does not walk it again");
        {
            mu_core::StepBoundaryWalk w;
            // Block k: 512 samples ending with the boundary at beat 0.5 (sample 12000) on its last sample.
            const double startK = (12000.0 - 511.0) * kBps;
            const auto k = walkBlock (w, startK, kBps, 512, kStep);
            expectEquals ((int) k.size(), 2, "block k: its start and the boundary");
            if (k.size() == 2) expectEquals (k[1].offset, 511, "on its last sample");

            // Block k+1 starts 2 samples' worth of beats before that boundary (the host's beat jittered back).
            const auto next = walkBlock (w, 0.5 - 2.0 * kBps, kBps, 512, kStep);
            expect (! next.empty() && next[0].offset == 0);
            if (! next.empty())
                expectWithinAbsoluteError (next[0].beat, 0.5, 1e-12, "its first pass is the beat already walked, not one behind it");
            int boundaryPasses = 0;
            for (const auto& p : next) if (p.offset > 0) ++boundaryPasses;
            expectEquals (boundaryPasses, 0, "and no further pass: the 0.5 boundary is not walked twice, the next one is 6000 samples away");
        }

        beginTest ("a real jump back of a step or more, and a reset, walk from the block's own start");
        {
            // Each jump size from a walk that reached beat 0.5: the block must start where the host says.
            for (const double jump : { 1.5 * kStep, kStep })
            {
                mu_core::StepBoundaryWalk w;
                walkBlock (w, (12000.0 - 511.0) * kBps, kBps, 512, kStep);   // walked up to beat 0.5
                const auto back = walkBlock (w, 0.5 - jump, kBps, 512, kStep);
                expect (! back.empty());
                if (! back.empty())
                    expectWithinAbsoluteError (back[0].beat, 0.5 - jump, 1e-12,
                                               "a jump back of " + juce::String (jump / kStep, 1) + " steps is taken");
            }

            mu_core::StepBoundaryWalk r;
            walkBlock (r, (12000.0 - 511.0) * kBps, kBps, 512, kStep);
            r.reset();
            const auto afterReset = walkBlock (r, 0.5 - 2.0 * kBps, kBps, 512, kStep);
            expect (! afterReset.empty());
            if (! afterReset.empty()) expectWithinAbsoluteError (afterReset[0].beat, 0.5 - 2.0 * kBps, 1e-12, "after a reset the block's own start");
            int crossings = 0;
            for (const auto& p : afterReset) if (p.offset > 0) ++crossings;
            expectEquals (crossings, 1, "and the boundary two samples in is walked again, at offset 2");
            if (afterReset.size() == 2) expectEquals (afterReset[1].offset, 2);
        }

        beginTest ("a stopped clock (no tempo), a one-sample block and a fast tempo stay bounded");
        {
            mu_core::StepBoundaryWalk w;
            expectEquals ((int) walkBlock (w, 1.0, 0.0, 512, kStep).size(), 1, "no tempo: the start only");
            mu_core::StepBoundaryWalk one;
            expectEquals ((int) walkBlock (one, 0.0, kBps, 1, kStep).size(), 1, "one sample: the start only");
            mu_core::StepBoundaryWalk fast;
            // 2000 boundaries inside one block: capped at 1024 passes after the start.
            const auto many = walkBlock (fast, 0.0, kStep / 4.0, 8000, kStep);
            expect ((int) many.size() <= 1025, "at most 1024 boundary passes (got " + juce::String ((int) many.size()) + ")");
        }
    }
};

static StepBoundaryWalkTest stepBoundaryWalkTest;
