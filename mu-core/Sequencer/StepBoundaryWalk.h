#pragma once

#include <juce_core/juce_core.h>   // juce::jmax

#include <cmath>

// Walks the fixed-grid step boundaries (1/16ths for the Euclid rhythms) that fall inside one host block or render
// call, so a step clocked once per pass fires on the sample its boundary falls on rather than at the block start.
// The block's first pass runs at its start (offset 0); each further boundary inside it gets its own pass at the
// first sample at or after it. A boundary past the last sample belongs to the next block.
//
// The walk remembers the furthest beat it passed. A next block that starts less than one step before that beat
// (the tempo dropped inside the block, so the walk ran ahead of the host, or the host beat jittered) starts from the
// remembered beat instead: a clock fed a beat behind one it already stepped past would read it as a backward jump
// (a repeated hit, a false loop wrap). A real jump back (a step or more) or a reset() walks from the block's start.
//
// Plain data, audio thread only; one per clock.
namespace mu_core
{

class StepBoundaryWalk
{
public:
    // Transport (re)start or a real backward jump: the next block walks from its own start.
    void reset() noexcept { lastWalked = kNone; }

    // Calls `pass(beat, offset)` for the block's start and for every boundary of `stepBeats` inside the block's
    // `numSamples` frames, in order, each with the sample offset it lands on. Returns the beat the block ends on
    // (for the play state's fraction). Bounded: at most 1024 boundaries.
    template <typename Pass>
    double walk(double startBeat, double beatsPerSample, int numSamples, double stepBeats, Pass&& pass)
    {
        const double from = (startBeat < lastWalked && startBeat > lastWalked - stepBeats) ? lastWalked : startBeat;
        pass(from, 0);
        double walked = from, endBeat = startBeat;
        if (beatsPerSample > 0.0 && numSamples > 1 && stepBeats > 0.0)
        {
            endBeat = startBeat + beatsPerSample * (double) numSamples;
            double boundary = (std::floor(from / stepBeats + 1e-9) + 1.0) * stepBeats;
            for (int guard = 0; boundary < endBeat - 1e-9 && guard < 1024; ++guard, boundary += stepBeats)
            {
                // The first sample the step clock reads as in the new step: its tolerance is 1e-9 of a step
                // (RhythmSequencer::beatToStep), so a host beat with a little rounding still lands on the boundary sample.
                const double due = boundary - 1e-9 * stepBeats;
                const int offset = juce::jmax(1, (int) std::ceil((due - startBeat) / beatsPerSample));
                if (offset >= numSamples) break;
                pass(boundary, offset);
                walked = boundary;
            }
        }
        lastWalked = walked;
        return juce::jmax(endBeat, walked);
    }

private:
    static constexpr double kNone = -1.0e300;
    double lastWalked = kNone;
};

} // namespace mu_core
