#pragma once

#include "BuildNumber.h"   // MU_VERSION_STRING

#include <juce_audio_utils/juce_audio_utils.h>
#include "Plugin/ProcessorBase.h"
#include "Sequencer/MidiRhythmCore.h"

#include <atomic>

namespace mu_clid_midi {

// mu-Clid MIDI: one Euclidean rhythm that plays MIDI notes on the host transport. No audio, no
// samples, no presets, no licensing; it shares Rhythm and the Euclid parameter set with mu-Clid.
class PluginProcessor : public ProcessorBase,
                        private juce::Timer
{
    // First member: the references below point into it.
    MidiRhythmCore core;

public:
    PluginProcessor();
    ~PluginProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using ProcessorBase::processBlockBypassed;
    // A bypassed MIDI effect still lets a pending note-off out, so the note never hangs.
    void processBlockBypassed(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override;
    juce::String getProductSlug() const override { return "mu-clid-midi"; }   // key in latest.json
    juce::String getVersionString() const override { return MU_VERSION_STRING; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }
    // A MIDI effect makes no audio, so there is no tail for the host to keep rendering.
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // The one rhythm. EuclideanPanel reads it through the ProcessorBase layer accessors.
    Rhythm&       getRhythm()       { return core.sequencer.getRhythm(0); }
    const Rhythm& getRhythm() const { return core.sequencer.getRhythm(0); }
    int          getNumLayers() const override { return 1; }
    Layer*       getLayer(int i) override { return i == 0 ? &getRhythm() : nullptr; }
    using ProcessorBase::getLayer;
    int          getMaxLayers() const override { return 1; }
    juce::String getLayerName(int idx) const override { return idx == 0 ? juce::String(getRhythm().name) : juce::String(); }
    int          getLayerColourIndex(int idx) const override { return idx == 0 ? getRhythm().colourIndex : 0; }

    // Master loop: the shared MasterLoopSection reads these.
    int getMasterLoopSteps() const override       { return core.sequencer.getMasterLoopSteps(); }
    int getMasterLoopCurrentStep() const override { return core.sequencer.getMasterLoopCurrentStep(); }

    // A rhythm preset is the one thing mu-Clid MIDI shares with mu-Clid (.muRhythm); this product
    // has no preset browser yet, so these only satisfy the shared base.
    juce::File   getLayerPresetDir() const override       { return getContentDir().getChildFile("Rhythms"); }
    juce::String getLayerPresetExtension() const override { return "muRhythm"; }
    // Empty on purpose: this product has no full-preset format (its state is the host session and
    // the .muRhythm layer preset), and the preset controls are hidden, so nothing reads this.
    juce::String getFullPresetExtension() const override  { return {}; }

    // UI play state: written by the audio thread, read by the editor at 30 Hz.
    RhythmPlayState&     rhythmPlayState;
    std::atomic<float>&  beatFraction;       // fractional position within the current 1/16 step
    std::atomic<bool>&   sequencerPlaying;
    std::atomic<double>& lastBeatPos;        // most recent beat position (for the UI playhead)

    // True while a state restore or a bulk parameter push is running, so editor listeners skip
    // their per-parameter refresh.
    bool isApvtsLoading() const noexcept { return core.isApvtsLoading(); }

    // The rhythm's modulators, for the editor's modulator panel (message thread).
    Layer& getModulatorLayer() noexcept { return core.rhythm; }
    // A Euclid knob's live modulated value for its arc (mu_ui::EuclidSnap order), NaN when not modulated (any thread).
    float liveModValue(int euclidIndex) const noexcept { return core.liveModValue(euclidIndex); }
    float liveAccent() const noexcept { return core.liveAccent(); }   // the modulated Accent, NaN when not modulated
    // The Euclid values of the pattern being played, for the circle (see MidiRhythmCore::appliedOverrides).
    bool appliedOverrides(mu_core::EuclidOverrides& out, bool& active) const noexcept { return core.appliedOverrides(out, active); }

protected:
    // This product never loads full presets, so a MIDI program change has nothing to do.
    void applyFullMidiPreset(const juce::File&) override {}

private:
    // Message-thread poll for a pattern rebuild that a parameter change on the audio thread asked for.
    void timerCallback() override { core.servicePendingRebuild(); }

    // Reads the host transport and publishes it for the UI.
    struct BlockTransport { bool playing; double beatPos; double beatsPerSample; };
    BlockTransport deriveTransport(int numSamples);

    double currentSampleRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginProcessor)
};

} // namespace mu_clid_midi
