#pragma once

#include <algorithm>

// For a switch that rewires a sound, so there is nothing to crossfade between: the level dips to silence, the switch is taken
// there, and the level comes back (2.5 ms each way). Multiply the signal by next(); when it reports the bottom, change the
// setting. Plain data, no allocation.
namespace mu_core
{
class SwitchDip
{
public:
    void prepare (double sampleRate) noexcept { step = (float) (1.0 / std::max (1.0, 0.0025 * sampleRate)); reset(); }
    void reset() noexcept { gain = 1.0f; falling = false; }
    void start() noexcept { falling = true; }
    bool isActive() const noexcept { return falling || gain < 1.0f; }

    float next (bool& atBottom) noexcept
    {
        atBottom = false;
        if (falling)
        {
            gain = std::max (0.0f, gain - step);
            if (gain == 0.0f) { falling = false; atBottom = true; }
        }
        else gain = std::min (1.0f, gain + step);
        return gain * gain * (3.0f - 2.0f * gain);   // no corner at either end
    }

private:
    float gain = 1.0f, step = 0.01f;
    bool  falling = false;
};
} // namespace mu_core
