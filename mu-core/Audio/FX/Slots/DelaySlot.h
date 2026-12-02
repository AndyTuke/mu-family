#pragma once

#include "FXSlotBase.h"
#include <atomic>
#include <vector>

// Insert-style stereo delay with sync/free time, feedback path saturation (dirt),
// and stereo spread. Same insert blending curve as EffectSlot.
class DelaySlot : public FXSlotBase
{
public:
    enum class TimeMode { Sync, Free };

    DelaySlot();

    void prepare(double sampleRate, int blockSize) override;
    void process(juce::AudioBuffer<float>&) override;

    juce::String getName()     override { return "Delay"; }
    juce::String getCategory() override { return "Insert"; }
    juce::Component* createEditor() override { return nullptr; }
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

    bool isEnabled() const  { return enabled.load(std::memory_order_relaxed); }
    void setEnabled(bool e) { enabled.store(e, std::memory_order_relaxed); }

    // Send-bus processing: runs delay with no dry/wet blend (wet-only output).
    void processReturn(juce::AudioBuffer<float>&);

    // Silence the delay lines and the feedback state. Audio thread; no allocation.
    void reset();

    // Free mode
    void setDelayMs(float ms);

    // Sync mode: denominator of note value (1=whole, 2=half, 4=quarter, 8=eighth, etc.)
    // dotted and triplet modify the time.  count multiplies the resulting duration.
    void setTimeDivision(int denominator, bool dotted, bool triplet);
    void setTimeMode(TimeMode m) { timeMode.store(m, std::memory_order_relaxed); }   // the targets follow at the next block
    void setTimeCount(int count);
    TimeMode getTimeMode() const { return timeMode.load(std::memory_order_relaxed); }

    void setFeedback(float fb)  { feedback.store(juce::jlimit(0.0f, 0.98f, fb), std::memory_order_relaxed); }
    // Spread widens the right-channel delay target (derived with the others at the top of each block).
    void setSpread(float s)     { spread.store(juce::jlimit(0.0f, 1.0f, s), std::memory_order_relaxed); }
    void setDirt(float d)       { dirt.store(juce::jlimit(0.0f, 1.0f, d), std::memory_order_relaxed); }
    // Tone: a low-pass on every repeat, 500 Hz..20 kHz (20 kHz = open, the repeats unchanged).
    void setTone(float hz)      { tone.store(juce::jlimit(500.0f, 20000.0f, std::isfinite(hz) ? hz : 20000.0f), std::memory_order_relaxed); }
    // Ping-pong: the input enters the left line and each line feeds the other, so the repeats alternate left and right.
    void setPingPong(bool on)   { pingPong.store(on, std::memory_order_relaxed); }
    void setHostBpm(double bpm) { hostBpm.store(bpm, std::memory_order_relaxed); }

private:
    void updateDelayFromMode();
    void setDelaySamplesLR(float sampL, float sampR);
    static float processDirt(float x, float d) noexcept;
    float toneTarget() const noexcept;   // the Tone low-pass coefficient for the current setting (1 = open)
    // One block of the delay. `inGain` scales the input (0 = run the tail on silence); the output ramps from outGain0 to outGain1.
    void render(juce::AudioBuffer<float>& buffer, float inGain, float outGain0, float outGain1);

    // Delay line length in samples. 4 s at 192 kHz was the old fixed size; that clamped a long sync time
    // (8 quarters at 60 BPM) at high rates, so the length is at least this and at least kMinDelaySeconds
    // at the prepared rate. Set by the constructor and prepare only.
    static constexpr int    kBaseDelaySamples = 4 * 192000;
    static constexpr double kMinDelaySeconds  = 8.5;
    int maxDelaySamples = kBaseDelaySamples;

    // Fields read on the audio thread are atomic — setEnabled / setFeedback /
    // setDirt / setSpread / setTimeMode can be called from parameterChanged on
    // any thread when a DAW automates delay parameters. Mirrors ReverbSlot.
    std::atomic<bool>     enabled  { true };
    std::atomic<float>    feedback { 0.45f };
    std::atomic<float>    spread   { 0.0f };
    std::atomic<float>    dirt     { 0.0f };
    std::atomic<float>    tone     { 20000.0f };
    std::atomic<bool>     pingPong { false };
    double sr         = 44100.0;
    std::atomic<double> hostBpm { 120.0 };

    std::atomic<TimeMode> timeMode { TimeMode::Free };
    // Time settings: written by automation or the UI on any thread (setDelayMs, setTimeDivision, setTimeCount,
    // setSpread, setHostBpm), read by whichever thread re-derives the targets, so all atomic.
    std::atomic<float> delayMs         { 250.0f };
    std::atomic<int>   syncDenominator { 4 };
    std::atomic<bool>  syncDotted      { false };
    std::atomic<bool>  syncTriplet     { false };
    std::atomic<int>   syncCount       { 1 };

    std::atomic<float> targetDelayL { 0.0f };  // in samples (target); written by prepare and the audio thread
    std::atomic<float> targetDelayR { 0.0f };
    // Exponentially smoothed toward the target (50 ms glide), in double: in float the glide stalled up to ~3 ms short of a long target.
    double smoothedDelayL = 0.0;
    double smoothedDelayR = 0.0;
    double smoothCoeff    = 1.0;
    float  paramCoeff     = 1.0f;     // one-pole coefficient for the Feedback and Dirt glides (20 ms)
    float  fbSmoothed     = 0.45f, dirtSmoothed = 0.0f;
    float  dcCoeff        = 1.0f;     // the 20 Hz DC blocker in the feedback loop
    float  dcInL = 0.0f, dcOutL = 0.0f, dcInR = 0.0f, dcOutR = 0.0f;
    float  toneAlpha = 1.0f, toneL = 0.0f, toneR = 0.0f;   // the Tone low-pass: its glided coefficient (1 = open) and states
    float  pingMix = 0.0f;                                 // 0 = stereo, 1 = ping-pong, glided so a switch crossfades

    std::vector<float> bufL, bufR;
    int writePosL = 0, writePosR = 0;
    // Samples written since the last reset (up to the line length): a read older than this is silence, so reset() never has to
    // clear the multi-megabyte lines on the audio thread.
    int filled = 0;
    bool wasEnabled = true;   // audio thread: the enabled state the last block ran with
    float feedL = 0.0f, feedR = 0.0f;  // feedback state
};
