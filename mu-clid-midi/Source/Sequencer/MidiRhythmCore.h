#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Audio/MidiOutputEngine.h"
#include "Sequencer/RhythmSequencer.h"
#include "Persistence/RhythmParamTable.h"   // kRhythmParamCount for the pending slots
#include "Sequencer/RhythmPlayState.h"    // shared with RhythmCircle (mu-core)
#include "Sequencer/StepBoundaryWalk.h"   // mu-core: the in-block step boundaries
#include "Modulation/MuClidMidiModDest.h"

#include <array>
#include <atomic>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace mu_clid_midi {

using mu_core::Rhythm;
using mu_core::RhythmPlayState;
using mu_core::RhythmSequencer;

// The saved state's child node that holds the modulators.
inline const juce::Identifier kModulatorNode("MidiRhythmModulators");

// The one rhythm, whose modulators (the control sequences and matrix every mu layer has) may aim only at this product's
// targets (MuClidMidiModDest.h).
struct MidiRhythm : Rhythm
{
    bool isValidDest(const std::string& id) const override { return isValidModDest(id); }
};

// Everything mu-Clid MIDI does between the host block and its MIDI output, with no AudioProcessor
// around it: the one rhythm, the note engine, the parameter sync and the lock that keeps the message
// thread edits and the audio thread apart. PluginProcessor delegates to it, and the tests drive it
// from a bare processor, so the audio path they check is the shipped one.
class MidiRhythmCore : private juce::AudioProcessorValueTreeState::Listener
{
public:
    explicit MidiRhythmCore(juce::AudioProcessorValueTreeState& apvtsToUse);
    ~MidiRhythmCore() override;

    void prepare(double sampleRate, int samplesPerBlock);

    // Audio thread. Steps the sequencer and emits this block's MIDI. Takes no lock: it reads only the
    // sequencer's own pattern snapshot and atomics. A block that starts during a session restore is
    // skipped, but a pending note-off is still flushed.
    // `beatsPerSample` lets every 1/16 step inside the block fire at its own sample; 0 (unknown) fires only the step at the block's
    // start, at sample 0, as before.
    void processBlock(bool playing, double beatPos, juce::MidiBuffer& midi, int numSamples, double beatsPerSample = 0.0);

    // Audio thread. Emits the note-off of the last note once its 20 ms are up, without triggering
    // anything: for a bypassed or skipped block, which must not leave a note hanging.
    void flushPendingNoteOff(juce::MidiBuffer& midi, int numSamples);

    // Message thread. Restores a host session under the rhythm lock and rebuilds the rhythm from the
    // parameters; the caller suspends processing around it. False with `error` set if unreadable.
    bool restoreSession(const juce::String& xml, juce::String& error);

    // Message thread. The session as text: the parameters, plus the modulators as a child node of their own.
    juce::String saveSession() const;

    // Message thread (the 30 Hz timer). Applies the rhythm parameter changes that arrived off the
    // message thread, then rebuilds the pattern if any of them needs it.
    void servicePendingRebuild();

    bool isApvtsLoading() const noexcept { return apvtsLoading.load(std::memory_order_acquire); }

    // Blocks the audio thread skipped (only a restore does that); a test checks that parameter
    // drains never add to it.
    int getSkippedBlockCount() const noexcept { return skippedBlocks.load(std::memory_order_relaxed); }

    // The lock that serialises the message-thread writers of the rhythm (drain, restore). The audio
    // thread never takes it; exposed so a test can hold it from a second thread and see no block skip.
    juce::CriticalSection& getRhythmLock() noexcept { return rhythmsLock; }

    // The one rhythm, owned here and bound to the sequencer's slot 0 (the sequencer does not own rhythms).
    MidiRhythm      rhythm;
    RhythmSequencer sequencer;

    // UI (any thread): a Euclid knob's live modulated value for its arc (mu_ui::EuclidSnap order), NaN when not modulated.
    float liveModValue(int euclidIndex) const noexcept
    {
        return euclidIndex >= 0 && euclidIndex < kNumEuclidDests ? modLive[(size_t) euclidIndex].load(std::memory_order_relaxed)
                                                                 : std::numeric_limits<float>::quiet_NaN();
    }
    // UI (any thread): the modulated Accent in parameter units for the knob's arc, NaN when not modulated.
    float liveAccent() const noexcept
    {
        const float a = modulatedAccent.load(std::memory_order_relaxed);
        return a >= 0.0f ? a : std::numeric_limits<float>::quiet_NaN();
    }
    // UI (message thread): the whole-step Euclid values of the pattern being played, with `active` false when no modulation is
    // applied (the circle then draws the rhythm's own pattern). False when a write kept the read busy: keep the last drawing.
    bool appliedOverrides(mu_core::EuclidOverrides& out, bool& active) const noexcept;

    // UI play state: written by the audio thread, read by the editor at 30 Hz.
    RhythmPlayState     rhythmPlayState;
    std::atomic<float>  beatFraction     { 0.0f };   // fractional position within the current 1/16 step
    std::atomic<bool>   sequencerPlaying { false };
    std::atomic<double> lastBeatPos      { 0.0 };    // most recent beat position (for the UI playhead)

private:
    void parameterChanged(const juce::String& parameterID, float newValue) override;
    void syncRhythmParam(const char* suffix);
    void drainPendingParams();
    void publishStepCounts();
    int  findParamIndex(const char* suffix) const noexcept;
    bool isMessageThread() const;
    void syncRhythmFromApvts();
    void pushRhythmToApvts();
    void advanceSequencer(bool playing, double beatPos, juce::MidiBuffer& midi, int numSamples, double beatsPerSample);
    void applyModulation(double beat) noexcept;

    juce::AudioProcessorValueTreeState& apvts;
    MidiOutputEngine midiEngine;
    mu_core::StepBoundaryWalk stepWalk;   // audio thread: each block's step boundaries, each on its own sample

    // Serialises the message-thread writers of the Rhythm (the drain, a restore). The audio thread
    // never takes it: it reads no Rhythm field (the pattern comes through the sequencer's own
    // snapshot under its pattern lock, the step counts for the UI are published from here), so there
    // is nothing for it to protect on that side. The generator writes also hold the rhythm's
    // voiceParamsLock briefly, which the modulation pass only tries before it reads the generators.
    // Lock order: this, then voiceParamsLock (released before the rebuild), then the sequencer's pattern lock.
    juce::CriticalSection rhythmsLock;

    // Raised for the whole of a restore so the audio thread skips blocks while the parameters, the
    // loop length and the pattern are replaced as a set instead of seeing them half applied.
    std::atomic<bool> restoreInProgress { false };
    std::atomic<int>  skippedBlocks     { 0 };

    // Raised for the whole of a bulk push or restore so parameterChanged skips the pattern rebuild.
    std::atomic<bool> apvtsLoading { false };

    // Rhythm parameter changes from off the message thread (VST3 automation runs on the audio
    // thread), one dirty flag per suffix of kRhythmParamDefs. The value is not queued: the drain reads
    // the parameter's own atomic, so it can never apply something older than the parameter. A burst of
    // changes to one suffix coalesces into one apply, and the producer never allocates or waits. Only
    // the message thread writes the Rhythm fields (under rhythmsLock, then the sequencer's pattern
    // lock), so the audio thread never writes them.
    std::array<std::atomic<bool>, mu_core::kRhythmParamCount> pendingDirty {};

    // Per kRhythmParamDefs entry, the parameter's raw value (null if this product has no such
    // parameter); built once in the constructor so no lookup by id happens afterwards.
    std::array<std::atomic<float>*, mu_core::kRhythmParamCount> rawParams {};

    // Suffix to index in kRhythmParamDefs, sorted by suffix, for the audio thread's lookup by binary
    // search instead of a scan. Built in the constructor and never changed.
    struct SuffixIndex { const char* suffix; int index; };
    std::array<SuffixIndex, mu_core::kRhythmParamCount> suffixIndex {};
    int suffixIndexCount = 0;

    // Set when a drain wanted a pattern rebuild but a bulk load was running; the next service does it.
    std::atomic<bool> patternRebuildPending { false };

    // Where a MessageManager does not exist (a headless test), the thread that built the core.
    std::thread::id ownerThread;

    // Cached parameter pointers, so processBlock pays no per-block id lookup.
    std::atomic<float>* midiNotePtr  = nullptr;
    std::atomic<float>* accentAmtPtr = nullptr;

    // Modulation (audio thread unless noted). The Euclid targets' ranges follow the generators' layout and are set each block
    // from a copy of the generators taken under the rhythm's voiceParamsLock (a missed lock keeps the last copy); Accent's range
    // is its parameter's. The pass runs after each block's step walk, and the modulated pattern goes straight into the
    // sequencer's own pattern (RhythmSequencer::tryUpdatePatternFromModulation).
    std::array<const char*, kNumModDests>                    modIds {};
    std::array<juce::NormalisableRange<float>, kNumModDests> modRange {};
    std::array<float, kNumModDests>                          modBase {};
    std::array<float, kNumModDests>                          modOut {};
    std::unordered_map<std::string_view, float>              modParamValues;   // pre-seeded in the constructor: never inserts here
    std::array<mu_core::HitGenerator, 3>                     genSnapshot {};
    mu_core::EuclidOverrides                                 prevOverrides {};
    bool                                                     prevHadAssignments = false;
    bool                                                     appliedOnce = false;
    uint32_t                                                 seenHandOvers = 0;   // the sequencer's base hand-overs at the last apply
    std::atomic<float>                                       modulatedAccent { -1.0f };   // < 0: use the parameter
    std::array<std::atomic<float>, kNumEuclidDests>          modLive {};

    // The applied overrides for the UI's circle, as a sequence lock: the audio thread (the only writer) makes the count odd,
    // writes the fields, makes it even; the reader retries a read that overlapped a write. No lock on the audio side.
    std::array<std::atomic<int>, 18> uiOverrides {};
    std::atomic<uint32_t>            uiOverridesSeq { 0 };
    std::atomic<bool>                uiOverridesActive { false };
    void publishOverrides(const mu_core::EuclidOverrides& ov, bool active) noexcept;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MidiRhythmCore)
};

} // namespace mu_clid_midi
