#pragma once
#include <atomic>

namespace mu_audio
{

// The largest left / right peak since a meter last looked: the audio thread raises it every block and the meter takes it
// (exchange to 0) at its own frame rate, so a transient or an over between two meter frames still shows.
struct MeterHold
{
    std::atomic<float> l { 0.0f }, r { 0.0f };

    void raise(float pl, float pr) noexcept
    {
        if (! (pl <= l.load(std::memory_order_relaxed))) l.store(pl, std::memory_order_relaxed);
        if (! (pr <= r.load(std::memory_order_relaxed))) r.store(pr, std::memory_order_relaxed);
    }
    float takeL() noexcept { return l.exchange(0.0f, std::memory_order_relaxed); }
    float takeR() noexcept { return r.exchange(0.0f, std::memory_order_relaxed); }
    void  clear() noexcept { l.store(0.0f, std::memory_order_relaxed); r.store(0.0f, std::memory_order_relaxed); }
};

} // namespace mu_audio
