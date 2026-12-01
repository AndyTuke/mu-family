#pragma once

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <vector>

// Alias measurement for a periodic test tone, shared by the mu-core and product alias probes.
// A Blackman-Harris spectrum of x[start, start + 2^order) is split into the true harmonics of f0 below Nyquist (and DC) and
// everything else; whatever is not a harmonic is an alias, an interpolation image or noise. Pick f0 so that sr is not a multiple
// of it (1990 Hz rather than 2 kHz at 48 kHz), or the folded harmonics land exactly on true ones and hide.
namespace mu_test::alias
{
    struct Report
    {
        double strongestDb = -300.0;   // the strongest non-harmonic tone, relative to the fundamental (dB)
        double strongestHz = 0.0;      // where it is
        double audibleDb   = -300.0;   // the strongest non-harmonic tone below kAudibleHz, relative to the fundamental (dB)
        double audibleHz   = 0.0;      // where it is
        double floorDb     = -300.0;   // all non-harmonic power relative to all power (dB): the alias-and-noise floor
        bool   finite      = true;     // every analysed sample was finite
    };

    // Folds near Nyquist are inaudible to most listeners; the strongest one below this is reported on its own.
    constexpr double kAudibleHz = 15000.0;

    inline double powerDb(double ratio) { return 10.0 * std::log10(std::max(1.0e-30, ratio)); }

    inline Report analyse(const std::vector<float>& x, int start, int order, double f0, double sr)
    {
        Report r;
        const int n = 1 << order;
        std::vector<float> buf((size_t) n * 2, 0.0f);
        // Four-term Blackman-Harris window: sidelobes 92 dB down, main lobe +-4 bins.
        constexpr double kTwoPi = 6.283185307179586476925286766559;
        for (int i = 0; i < n; ++i)
        {
            const double v = (double) x[(size_t) (start + i)];
            if (! std::isfinite(v)) r.finite = false;
            const double t = kTwoPi * (double) i / (double) n;
            const double w = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2.0 * t) - 0.01168 * std::cos(3.0 * t);
            buf[(size_t) i] = (float) (w * (std::isfinite(v) ? v : 0.0));
        }
        juce::dsp::FFT fft(order);
        fft.performFrequencyOnlyForwardTransform(buf.data(), true);

        const int bins = n / 2;
        const double hzPerBin = sr / (double) n;
        std::vector<double> p((size_t) bins);
        for (int b = 0; b < bins; ++b) p[(size_t) b] = (double) buf[(size_t) b] * (double) buf[(size_t) b];

        // Mask DC and every true harmonic below Nyquist (+-8 bins, twice the main lobe).
        constexpr int kMask = 8, kLobe = 4;
        std::vector<bool> harmonic((size_t) bins, false);
        auto mark = [&](double hz)
        {
            const int c = (int) std::lround(hz / hzPerBin);
            for (int b = std::max(0, c - kMask); b <= std::min(bins - 1, c + kMask); ++b) harmonic[(size_t) b] = true;
        };
        mark(0.0);
        for (int k = 1; (double) k * f0 < 0.5 * sr; ++k) mark((double) k * f0);

        // A tone's power: the bins of its main lobe summed, so a tone between two bins reads the same as one on a bin.
        auto lobePower = [&](int c)
        {
            double s = 0.0;
            for (int b = std::max(0, c - kLobe); b <= std::min(bins - 1, c + kLobe); ++b) s += p[(size_t) b];
            return s;
        };
        const double fund = lobePower((int) std::lround(f0 / hzPerBin));

        // Walk the spectrum once: total power, non-harmonic power, and the strongest non-harmonic bin.
        double total = 0.0, other = 0.0, peak = -1.0, peakLow = -1.0;
        int peakBin = -1, peakLowBin = -1;
        for (int b = kMask + 1; b < bins; ++b)
        {
            total += p[(size_t) b];
            if (harmonic[(size_t) b]) continue;
            other += p[(size_t) b];
            if (p[(size_t) b] > peak) { peak = p[(size_t) b]; peakBin = b; }
            if ((double) b * hzPerBin < kAudibleHz && p[(size_t) b] > peakLow) { peakLow = p[(size_t) b]; peakLowBin = b; }
        }
        if (peakBin >= 0)
        {
            r.strongestDb = powerDb(lobePower(peakBin) / std::max(1.0e-30, fund));
            r.strongestHz = (double) peakBin * hzPerBin;
        }
        if (peakLowBin >= 0)
        {
            r.audibleDb = powerDb(lobePower(peakLowBin) / std::max(1.0e-30, fund));
            r.audibleHz = (double) peakLowBin * hzPerBin;
        }
        r.floorDb = powerDb(other / std::max(1.0e-30, total));
        return r;
    }
}
