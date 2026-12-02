#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <chrono>

// Shared timing helpers for the per-sample perf probes (categories ending "-perf", run only by name; see TestSelection.h).
// A probe logs numbers and never fails: timings depend on the machine, its load and the build configuration.
namespace mu_test::perf
{
    // The best of `rounds` timed runs of `run` (each processes `samplesPerRun` samples), in nanoseconds per sample. The best,
    // not the mean, so a preemption in one round does not set the figure; the first round doubles as the warm-up.
    template <typename Fn>
    double bestNsPerSample(int samplesPerRun, int rounds, Fn&& run)
    {
        double best = 1.0e30;
        for (int r = 0; r < rounds; ++r)
        {
            const auto t0 = std::chrono::steady_clock::now();
            run();
            const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
            best = std::min(best, ns / (double) samplesPerRun);
        }
        return best;
    }

    // Share of one core, in percent, that `instances` copies costing `nsPerSample` each take at 48 kHz.
    inline double corePercentAt48k(double nsPerSample, int instances = 1)
    {
        return nsPerSample * 48000.0 * (double) instances / 1.0e9 * 100.0;
    }

    // One log line: a label, the cost per sample, the share of a core for one instance and for `instances`.
    inline juce::String costLine(const juce::String& label, double nsPerSample, int instances)
    {
        return label + juce::String::formatted(": %.2f ns/sample, %.3f %% of a core per instance at 48 kHz, %.2f %% for %d",
                                               nsPerSample, corePercentAt48k(nsPerSample), corePercentAt48k(nsPerSample, instances), instances);
    }

    // The build configuration, for the log (Debug timings are many times the Release ones).
    inline const char* config()
    {
       #if defined(NDEBUG) && ! defined(_DEBUG)
        return "Release";
       #else
        return "Debug";
       #endif
    }
}
