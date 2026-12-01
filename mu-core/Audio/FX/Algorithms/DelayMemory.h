#pragma once

#include <juce_core/juce_core.h>
#include <algorithm>
#include <vector>

// The memory behind one delay line: borrowed from a block its owner lends (an InsertProcessor's shared delay memory,
// see docs/design-fx.md "Insert memory"), or owned when nothing was lent (a building block used on its own, as in the
// tests). allocate() runs in prepare, on the message thread; nothing here allocates on the audio thread.
namespace mu_audio
{
class DelayMemory
{
public:
    DelayMemory() = default;
    DelayMemory(const DelayMemory&) = delete;   // a copy would point into the source's own memory
    DelayMemory& operator=(const DelayMemory&) = delete;
    DelayMemory(DelayMemory&&) noexcept = default;   // a moved vector keeps its buffer, so the pointer stays valid
    DelayMemory& operator=(DelayMemory&&) noexcept = default;

    // The block to take the memory from at the next allocate(); an empty span means "own it".
    void borrow(juce::Span<float> memory) noexcept { lent = memory; }

    // `count` floats, zeroed: from the lent block when it is big enough, else owned.
    void allocate(size_t count)
    {
        if (count > 0 && lent.size() >= count)
        {
            own = {};
            ptr = lent.data();
        }
        else
        {
            jassert(lent.empty());   // a lent block too small for its user is a sizing bug in sharedMemoryNeeded
            own.assign(count, 0.0f);
            ptr = own.data();
        }
        n = count;
        clear();
    }

    void clear() noexcept { if (ptr != nullptr) std::fill(ptr, ptr + n, 0.0f); }

    float*  data()  const noexcept { return ptr; }
    size_t  size()  const noexcept { return n; }
    bool    empty() const noexcept { return ptr == nullptr || n == 0; }
    float&  operator[](size_t i) const noexcept { return ptr[i]; }

private:
    juce::Span<float>  lent;
    std::vector<float> own;
    float*             ptr = nullptr;
    size_t             n = 0;
};
} // namespace mu_audio
