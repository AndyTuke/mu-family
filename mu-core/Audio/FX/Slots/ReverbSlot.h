#pragma once

#include "FXSlotBase.h"
#include "FXAlgorithmDef.h"
#include <atomic>
#include <vector>

// Send-style reverb slot using Signalsmith FDN reverb (MIT, header-only).
// Dry signal is unaffected — wet reverb is added on top.
class ReverbSlot : public FXSlotBase
{
public:
    enum class Algorithm { Room = 0, Hall, Plate, Spring };

    ReverbSlot();
    ~ReverbSlot();

    void prepare(double sampleRate, int blockSize) override;
    void process(juce::AudioBuffer<float>&) override;

    // Silence the tail: the reverb network and the pre-delay line. Audio thread; no allocation.
    void reset();

    juce::String getName()     override { return "Reverb"; }
    juce::String getCategory() override { return "Send"; }
    juce::Component* createEditor() override { return nullptr; }
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

    bool isEnabled() const     { return enabled.load(std::memory_order_relaxed); }
    void setEnabled(bool e)    { enabled.store(e, std::memory_order_relaxed); }
    void setLevel(float v)     { level.store(juce::jlimit(0.0f, 1.0f, v), std::memory_order_relaxed); }

    // Send-bus processing: overwrites buffer with wet-only reverb output.
    void processReturn(juce::AudioBuffer<float>&);

    void setAlgorithm(int index);
    int  getAlgorithmIndex() const { return algorithmIndex; }

    // Primary, allocation-free overload — string literals at the call sites bind here
    // (no juce::String constructed), so the audio-thread automation path and
    // mu-on's per-block RumbleEngine push don't heap-allocate.
    void setParam(const char* id, float value);
    // Convenience overload for callers that already hold a juce::String.
    void setParam(const juce::String& id, float value) { setParam(id.toRawUTF8(), value); }

    // Per-param getters — used by the UI / APVTS-push path right after
    // setAlgorithm to read the algorithm's new defaults out of the slot and
    // push them into APVTS so the visible knobs match the audible state.
    float getSize()      const noexcept { return size; }
    float getDecay()     const noexcept { return decay; }
    float getPreDelay()  const noexcept { return preDelay.load(std::memory_order_relaxed); }
    float getDiffusion() const noexcept { return diffusion; }
    float getDamp()      const noexcept { return damp; }
    float getMod()       const noexcept { return mod; }
    float getDirt()      const noexcept { return dirt.load(std::memory_order_relaxed); }

    static std::vector<FXAlgorithmDef> allDefs() { return FXAlgorithmRegistry::reverbAlgorithms(); }

private:
    void applyAlgorithmPreset();
    void updateReverb();
    // copy any pending param snapshot into the Signalsmith reverb's public
    // fields. Audio thread only — call at the top of processReturn before reverb.process.
    void applyPendingReverbParams();
    void runPreDelay(const juce::AudioBuffer<float>& src, int numSamples);

    // fields read on the audio thread are atomic to avoid torn reads when
    // setEnabled / setLevel / setParam writes from the message thread.
    std::atomic<bool>  enabled  { true };
    std::atomic<float> level    { 1.0f };
    // Written by the UI or by host automation, read by whichever thread runs updateReverb: all atomic.
    std::atomic<int>   algorithmIndex { 0 };

    std::atomic<float> size      { 0.5f };
    std::atomic<float> preDelay  { 10.0f };   // read by runPreDelay (audio thread)
    std::atomic<float> diffusion { 0.7f };
    std::atomic<float> damp      { 0.4f };
    std::atomic<float> mod       { 0.2f };
    std::atomic<float> dirt      { 0.0f };    // read by processReturn (audio thread)
    std::atomic<float> decay     { 2.0f };    // RT60: seconds to decay by 60 dB (set per algorithm, then by the Decay knob)

    double sr = 44100.0;

    // Pre-delay buffer
    static constexpr int MaxPreDelaySamples = 192000 / 10;  // ~100ms at 192kHz
    std::vector<float> preDelayBufL, preDelayBufR;
    int preDelayWrite = 0;
    // Audio thread: the pre-delay glides to the knob (a jump of the read point was a step at the reverb input), the level ramps
    // from the last block's, and the enabled state the last block ran with (switching off fades the tail out; on starts clean).
    float preDelaySmoothed = -1.0f;   // samples; < 0 = snap at the next block
    float preDelayCoeff    = 0.0f;
    float lastLevel        = -1.0f;   // < 0 = start at the target
    bool  wasEnabled       = true;

    // Wet work buffers (allocated in prepare, never in process)
    std::vector<float> wetL, wetR;

    // Signalsmith FDN reverb — included in the .cpp to keep windows.h out of this header
    struct ReverbImpl;
    std::unique_ptr<ReverbImpl> impl;
};
