#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

// How loud is the click? Play something dark and low, so that anything above 2 kHz is the click and not the note, and feed the
// meter every sample the engine makes, the first one after the change included.
namespace mu_click
{
// The loudest burst above 2 kHz (a fourth-order Butterworth high-pass) after `from`, in dB below the signal's own peak.
inline double clickDb (const std::vector<float>& signal, double sampleRate, size_t from = 0)
{
    const double w = 6.283185307179586 * 2000.0 / sampleRate, c = std::cos (w);
    const double q[2] = { 0.5411961, 1.3065630 };
    double b[2], a1[2], a2[2], z1[2] = {}, z2[2] = {};
    for (int i = 0; i < 2; ++i)
    {
        const double alpha = std::sin (w) / (2.0 * q[i]), a0 = 1.0 + alpha;
        b[i]  = (1.0 + c) / 2.0 / a0;
        a1[i] = -2.0 * c / a0;
        a2[i] = (1.0 - alpha) / a0;
    }
    double click = 0.0, peak = 1.0e-9;
    for (size_t n = 0; n < signal.size(); ++n)
    {
        double x = signal[n];
        peak = std::max (peak, std::fabs (x));
        for (int i = 0; i < 2; ++i)
        {
            const double y = b[i] * x + z1[i];
            z1[i] = -2.0 * b[i] * x - a1[i] * y + z2[i];
            z2[i] = b[i] * x - a2[i] * y;
            x = y;
        }
        if (n >= from) click = std::max (click, std::fabs (x));
    }
    return 20.0 * std::log10 (click / peak + 1.0e-12);
}
} // namespace mu_click
