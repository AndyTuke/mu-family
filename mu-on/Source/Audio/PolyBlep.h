#pragma once

// PolyBLEP: the correction that removes a hard edge's aliasing (Valimaki and Huovilainen 2007). `x` is the phase and `dt` its
// step per sample, both in cycles.
namespace mu_on
{
inline float polyBlep(float x, float dt) noexcept
{
    if (x < dt)        { x /= dt; return x + x - x * x - 1.0f; }
    if (x > 1.0f - dt) { x = (x - 1.0f) / dt; return x * x + x + x + 1.0f; }
    return 0.0f;
}
} // namespace mu_on
