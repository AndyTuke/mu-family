#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include "Audio/VoiceParams.h"
#include "Audio/InsertSlotConfig.h"

// Shorthand: read the algorithm's actual (de-normalised + skewed) slot value
// from the generic insertParam[N] storage. Equivalent to
//   mu_ui::normToActual(p.insertParam[slot], p.insertAlgo, slot)
// but reads naturally inside each algorithm's process() body.
inline float insertSlot(const VoiceParams& p, int slot) noexcept
{
    return mu_ui::normToActual(p.insertParam[slot], p.insertAlgo, slot);
}

// Sets a smoother's target, or jumps straight to it when the algorithm has not run since its last reset (`primed` false), so the
// first block after a reset, an algorithm switch or a stop starts at the knob values instead of ramping from a default.
template <typename Smoothed, typename T>
inline void setSmoothed(Smoothed& s, T target, bool primed) noexcept
{
    if (primed) s.setTargetValue(target);
    else        s.setCurrentAndTargetValue(target);
}

// abstract base for per-voice insert effect algorithms. Mirrors the
// FX-rack pattern in Source/Audio/Processing/SendFX/EffectAlgorithmBase.h but
// stays in-place (no oversampling, no send-mode wrapping) because inserts run
// inside the voice chain's per-sample inner loop.
//
// Each concrete algorithm is one driveChar code (see VoiceParams::driveChar):
//   1 = SoftClip, 2 = HardClip, 3 = Fold, 4 = Bitcrusher, 5 = Clipper,
//   6 = 3-Band EQ, 7 = Compressor, 8 = Limiter, 9 = RingMod, 10 = TapeSat,
//   11 = Karplus-Strong, 12 = Vocoder, 13 = VocoderSt, 14 = Overdrive, 15 = TapeDelay, 16 = TapeSpring.
//   0 = None — handled by NoneInsert (a no-op for dispatch consistency).
//
// All algorithms own their DSP state internally. process() runs in-place on the
// supplied buffer; the algorithm reads whichever VoiceParams fields it needs.
// `grOut` is filled with the algorithm's peak gain reduction normalised to 0..1
// (1 ≡ 24 dB). Only Compressor / Limiter write non-zero; everyone else leaves
// it at 0. InsertProcessor stores the result into its UI-visible atomic.
class InsertAlgorithmBase
{
public:
    virtual ~InsertAlgorithmBase() = default;

    virtual void prepare(double sampleRate, int blockSize) = 0;

    // Long delay memory shared across one InsertProcessor's algorithms (only one runs at a time, and a switch resets the
    // newcomer; docs/design-fx.md "Insert memory"). An algorithm with a line of half a second or more says how many floats
    // it needs at a rate, and is lent that much of the shared block before its prepare(). Default: none, it owns its state.
    virtual size_t sharedMemoryNeeded(double sampleRate) const { juce::ignoreUnused(sampleRate); return 0; }
    virtual void   useSharedMemory(juce::Span<float> memory) { juce::ignoreUnused(memory); }

    // Tells the algorithm which slot (layer) it serves, so a noise source can seed per slot and two
    // layers do not produce the same sequence. Called at setup, never on the audio thread. A reset
    // slot still equals a fresh slot of the same index. Default: nothing to seed.
    virtual void setSlotIndex(int slotIndex) { juce::ignoreUnused(slotIndex); }

    // Clear all DSP state (delay lines, envelope followers, DC blockers, etc.)
    // without re-allocating. Called from InsertProcessor::reset() — should be
    // safe to invoke from the audio thread under suspendProcessing.
    virtual void reset() = 0;

    virtual void process(juce::AudioBuffer<float>& buf,
                         int ns, int nCh,
                         const VoiceParams& p,
                         float& grOut) = 0;

    // The tempo (bpm) the owner runs at, set by InsertProcessor before each process(); read by the algorithms that
    // can sync to it (see mu_ui::kInsertSyncSlot).
    double tempoBpm = 120.0;
};
