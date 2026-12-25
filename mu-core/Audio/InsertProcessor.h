#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <memory>
#include <atomic>
#include <vector>

#include "AudioFilters.h"
#include "VoiceParams.h"
#include "Audio/FX/Algorithms/InsertAlgorithmBase.h"

// Standing constraint: no insert algorithm reports latency, and none adds delay except the Gate's fixed 2 ms and the
// Limiter's fixed 1.5 ms look-ahead (both accepted by Andy, not compensated; see docs/design-fx.md). The group buses (MixerEngine::BusState) sum
// channels on parallel paths without delay compensation, so any further latency would need the buses to
// compensate (every channel path to the master delayed to the longest bus path) first.
//
// Self-contained insert-effect processor used by VoiceEngine (per-channel) and MixerEngine
// (master bus and group buses). Owns all DSP state; parameters are passed in
// as a const VoiceParams& each block so there is no internal copy to keep in
// sync.
//
// Refactored from a single ~600-line switch statement into a dispatch
// table over insertAlgo → InsertAlgorithmBase*. Each insertAlgo code maps to a
// concrete subclass living in Source/Audio/Processing/InsertFX/. All algorithms are pre-
// allocated in the constructor so prepare() / param-change paths never heap-
// allocate — matches the FX-rack pattern used across the send/return chain.
//
// Compressor (insertAlgo = 7) and Limiter (insertAlgo = 8) share a single
// CompressorLimiterInsert instance: the dispatch table aliases both slots to
// the same object so switching between them preserves the envelope-follower
// state (bit-identical to the pre-refactor switch-case behaviour).
class InsertProcessor
{
public:
    InsertProcessor();

    void prepare(double sampleRate, int blockSize);
    void reset();

    // Which slot (layer) this processor serves; seeds the noise inserts per slot. Setup only.
    void setSlotIndex(int slotIndex);

    // Apply the selected insert effect (insertAlgo dispatch + post-drive tone
    // filter for cases 0–5) in place.
    void process(juce::AudioBuffer<float>& buf, int ns, int nCh, const VoiceParams& p);

    // Audio thread: the owner has been passing its sound through without calling process(), so the next algorithm crossfades
    // in from the dry sound as it would from None.
    void beenDry() noexcept { if (lastIdx < 0) lastIdx = 0; }

    // Audio thread: clear only the algorithm that ran last (the idle ones hold no live signal); cheap next to reset().
    void resetActive() noexcept;

    // True when the last process() met a NaN or infinite sample (and silenced it), so the owner can clear
    // any state upstream of the insert that may hold the same bad value.
    bool hadNonFinite() const noexcept { return lastBlockNonFinite; }

    // The tempo the owner runs at, for the tempo-synced algorithms; set once per block (any thread).
    void setTempo(double bpm) noexcept { tempo.store(bpm, std::memory_order_relaxed); }

    // Peak gain-reduction for the current block, 0..1 (1 ≡ 24 dB).
    // Written by the audio thread inside process(); read by the UI at 30 Hz.
    // Non-zero only during Compressor (7) / Limiter (8) modes.
    std::atomic<float> grReduction { 0.0f };

    static constexpr int kNumInsertAlgos = 30;   // + Karplus + Vocoder + VocoderSt + Overdrive + TapeDelay + TapeSpring + Chorus + Flanger + Phaser + PitchDelay + Tremolo + AutoPan + Gate + Waveshaper + Comb + FreqShift + Formant + Stutter + LoFi

private:

    // Ownership: one instance per algorithm. Held
    // in a vector reserved at construction time so the raw pointers stored in
    // `dispatch[]` below stay valid for the InsertProcessor's lifetime.
    std::vector<std::unique_ptr<InsertAlgorithmBase>> owned;

    // The long delay memory the heavy algorithms share (sized and lent in prepare). Invariant: two algorithms of one
    // processor never run in the same block and an idle one never touches its memory (docs/design-fx.md "Insert memory").
    std::vector<float> sharedMemory;

    // Dispatch: insertAlgo value → pointer into `owned`.
    std::array<InsertAlgorithmBase*, kNumInsertAlgos> dispatch { };

    // kNumInsertAlgos must equal the UI slot table size and the algorithm-names count.
    // Caught here at compile time so adding an algorithm to one table without updating
    // the others fails the build immediately.
    static_assert(kNumInsertAlgos == mu_ui::kInsertAlgoCount,
                  "InsertProcessor::kNumInsertAlgos != mu_ui::kInsertAlgoCount — update both");

    double currentSampleRate = 44100.0;
    std::atomic<double> tempo { 120.0 };
    int lastIdx = -1;   // audio thread: the algorithm that ran last block (a switch resets the newly selected one)
    bool lastBlockNonFinite = false;

    // Algorithm switch without a hard cut, and never two algorithms in one block: the switch block runs the old algorithm on its
    // own last parameters and crossfades it to the dry input; the next block crossfades the newcomer in from the dry input.
    juce::AudioBuffer<float> bridgeDry;   // the dry input of a bridge block, allocated in prepare
    VoiceParams lastParams;               // the parameters the last block ran with
    bool fadeInPending = false;
    // Runs one algorithm (and the post-drive tone) on the buffer; returns its gain reduction.
    float runAlgorithm(int idx, juce::AudioBuffer<float>& buf, int ns, int nCh, const VoiceParams& p);
    // Crossfades the buffer (wet) with bridgeDry: the dry share ramps from dry0 to dry1 over the block.
    void blendDry(juce::AudioBuffer<float>& buf, int ns, int nCh, float dry0, float dry1) noexcept;

    // Post-drive tone filter — runs after the algorithm dispatch ONLY for
    // insertAlgo < 6, where p.insertTone is interpreted as a 1-pole LP cutoff.
    // EQ (6), Compressor/Limiter (7, 8), RingMod (9), TapeSat (10), Overdrive (14) repurpose
    // insertTone for other meanings and skip this step. Lives here (not in any
    // single algorithm) because it's a property of the drive-family, not of
    // any one algorithm's DSP.
    OnePoleLP postDriveTone[2];
};
