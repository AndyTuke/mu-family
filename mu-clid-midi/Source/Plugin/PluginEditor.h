#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Plugin/PluginProcessor.h"
#include "UI/TransportBar.h"
#include "UI/MasterLoopSection.h"
#include "UI/RhythmCircle.h"      // mu-core
#include "UI/EuclideanPanel.h"    // mu-core
#include "UI/Components/StatusBar.h"
#include "UI/Components/MuLookAndFeel.h"
#include "UI/Components/DropdownSelect.h"
#include "UI/Components/KnobWithLabel.h"
#include "UI/AboutOverlay.h"
#include "UI/UpdateNotice.h"
#include "UI/ModulatorPanel.h"        // mu-core: the shared modulator panel (Mod A-H + Matrix)
#include "Modulation/MuClidMidiModDestProvider.h"

namespace mu_clid_midi {

// The mu-Clid MIDI editor: TransportBar + RhythmCircle + EuclideanPanel, with the MIDI note and
// accent controls. No sidebar, voice section or mixer.
class PluginEditor : public juce::AudioProcessorEditor,
                     public juce::AudioProcessorValueTreeState::Listener,
                     public mu_ui::StatusSink,
                     private juce::Timer
{
public:
    // A control with a status name (see StatusSink.h) reports here: the status bar shows it.
    void showControlStatus(const juce::String& name, const juce::String& value) override { statusBar.showParam(name, value); }

    explicit PluginEditor(PluginProcessor&);
    ~PluginEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

    // Host automation arrives on whatever thread setValueNotifyingHost runs on (the audio thread under DAW
    // automation), so this only raises a flag: no allocation, no UI work. timerCallback reads the parameter
    // and updates the dropdown / knob on the message thread.
    void parameterChanged(const juce::String& parameterID, float newValue) override;

private:
    void timerCallback() override;
    std::atomic<bool> noteDirty   { false };
    std::atomic<bool> accentDirty { false };

    PluginProcessor& proc;

    MuLookAndFeel lookAndFeel;

    TransportBar        transportBar;
    MasterLoopSection   masterLoop;
    mu_ui::RhythmCircle    rhythmCircle;
    mu_ui::EuclideanPanel  euclidPanel;
    StatusBar      statusBar;
    mu_ui::UpdateNotice updateNotice { proc, statusBar };   // the status-bar "Update available" link
    AboutOverlay     aboutOverlay;
    DropdownSelect noteSelector;
    DropdownSelect sizeDropdown;
    juce::Label    noteSelectorLabel;
    juce::Label    logicLabel;   // the Logic dropdown itself is euclidPanel's
    KnobWithLabel  accentKnob { "Accent", MuLookAndFeel::knobLevel };
    ModDestProvider destProvider = makeModDestProvider();
    ModulatorPanel  modulatorPanel;   // the rhythm's modulators: eight control sequences and the matrix that aims them at the Euclid rows

    // Unscaled window dimensions — multiply by mu_ui::s() / mu_ui::scale at use. The modulator panel adds the family's
    // modulator height below the rhythm controls.
    static constexpr int kTransportH   = 40;
    static constexpr int kStatusH      = 22;
    static constexpr int kRhythmAreaH  = 358;   // the circle, Euclid panel and controls row between the bars
    static constexpr int kWindowW      = 1110;
    static constexpr int kWindowH      = kTransportH + kRhythmAreaH + MuLookAndFeel::kLayerModulatorH + kStatusH;
    // Circle uses the family constant; kCircleMargin adds left inset so the
    // circle doesn't sit flush against the window edge.
    static constexpr int kCircleMargin = MuLookAndFeel::kSpaceL;
    // kControlsH raised to fit Size 1 knobs (kKnobSize1H = 70) with 2 px top/bottom margin.
    static constexpr int kControlsH    = 74;
    static constexpr int kSizeDropW    = 90;    // the window-size dropdown in the transport row
    static constexpr int kNoteLabelW   = 70;    // controls row: the captions fit their text, the note dropdown its longest name
    static constexpr int kNoteDropW    = 65;
    static constexpr int kLogicLabelW  = 40;
    static constexpr int kRowLabelH    = 22;

    void refreshCircle();
    mu_core::EuclidOverrides lastCircleOverrides {};   // the modulated values the circle last drew
    bool                     circleModulated = false;
    static juce::String midiNoteName(int note);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginEditor)
};

} // namespace mu_clid_midi
