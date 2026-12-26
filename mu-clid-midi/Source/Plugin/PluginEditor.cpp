#include "Plugin/PluginEditor.h"
#include "Plugin/ParameterLayout.h"
#include "Sequencer/Rhythm.h"

namespace mu_clid_midi {

PluginEditor::PluginEditor(PluginProcessor& p)
    // Apply stored scale before any child component constructs — same pattern as EditorShellBase.
    : AudioProcessorEditor((mu_ui::scale = juce::jlimit(ProcessorBase::kUiScaleMedium,
                                                        ProcessorBase::kUiScaleLarge,
                                                        p.getUiScale()),
                             &p)),
      proc(p),
      transportBar(p), masterLoop(p), euclidPanel(p)
{
    setLookAndFeel(&lookAndFeel);

    // Keep the master-loop section but drop the preset / mixer chrome (a MIDI effect has no
    // preset library and no mixer overlay).
    transportBar.setLogoText(juce::String(juce::CharPointer_UTF8("\xce\xbc-Clid MIDI")));
    transportBar.setLoopSection(&masterLoop, masterLoop.getPreferredWidth());
    transportBar.setShowPresetControls(false);
    transportBar.setShowMixerToggle(false);
    transportBar.setShowSettingsButton(false);

    addAndMakeVisible(transportBar);
    addAndMakeVisible(rhythmCircle);
    addAndMakeVisible(euclidPanel);
    euclidPanel.setVoiceModeSwitchesVisible(false);   // a MIDI effect has no voice mode or legato
    addAndMakeVisible(statusBar);

    aboutOverlay.setProductInfo(
        juce::String(juce::CharPointer_UTF8("\xce\xbc")) + "-Clid MIDI",
        juce::StringArray {
            juce::String(juce::CharPointer_UTF8("JUCE \xe2\x80\x94 AGPLv3")),
            juce::String(juce::CharPointer_UTF8("clap-juce-extensions \xe2\x80\x94 MIT")),
            juce::String(juce::CharPointer_UTF8("Bj\xc3\xb6rklund algorithm \xe2\x80\x94 public domain")),
        });
    aboutOverlay.setVersion(proc.getVersionString());
    aboutOverlay.onDismiss = [this] { aboutOverlay.setVisible(false); };
    addChildComponent(aboutOverlay);

    // Update check: no Settings page here, so the opt-out is a tick box on the About card.
    aboutOverlay.setUpdateCheck(true, mu_core::update_check::isEnabled(proc.getAppSettingsFile()));
    aboutOverlay.onUpdateCheckChanged = [this](bool on)
    {
        mu_core::update_check::setEnabled(proc.getAppSettingsFile(), on);
        if (proc.onUpdateCheckToggled) proc.onUpdateCheckToggled();
    };
    updateNotice.start();
    transportBar.onLogoClicked = [this]
    {
        aboutOverlay.setVisible(true);
        aboutOverlay.toFront(false);
    };

    {
        const auto colour = findColour(MuLookAndFeel::ringEuclidA);
        rhythmCircle.setPlayState(&proc.rhythmPlayState,
                                  &proc.sequencerPlaying,
                                  colour);
        // The knobs' live modulation arcs, while the host plays (set before setRhythm binds them).
        euclidPanel.modulationSnapshot = [this](int, int snapIndex)
        {
            return proc.sequencerPlaying.load() ? proc.liveModValue(snapIndex) : std::numeric_limits<float>::quiet_NaN();
        };
        euclidPanel.setRhythm(0);
        euclidPanel.setRhythmColour(colour);
        refreshCircle();
    }

    // Note selector — populated with all 128 MIDI note names, wired to APVTS.
    for (int n = 0; n < 128; ++n)
        noteSelector.addItem(midiNoteName(n), n + 1); // DropdownSelect id = note + 1
    {
        const int initNote = (int)proc.apvts.getRawParameterValue(kMidiNoteId)->load();
        noteSelector.setSelectedId(initNote + 1, false);
    }
    noteSelector.onChange = [this](int id)
    {
        const int note = id - 1;
        if (auto* param = proc.apvts.getParameter(kMidiNoteId))
            param->setValueNotifyingHost(param->convertTo0to1((float)note));
    };
    noteSelectorLabel.setText("MIDI Note", juce::dontSendNotification);
    noteSelectorLabel.setFont(juce::Font(juce::FontOptions{}.withHeight(MuLookAndFeel::kEngravedCaptionFont)));
    noteSelectorLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(noteSelector);
    addAndMakeVisible(noteSelectorLabel);

    // Logic dropdown is wired by euclidPanel; the circle has no free corner here, so it
    // sits at the end of the controls row instead.
    logicLabel.setText("Logic", juce::dontSendNotification);
    logicLabel.setFont(juce::Font(juce::FontOptions{}.withHeight(MuLookAndFeel::kEngravedCaptionFont)));
    logicLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(logicLabel);
    addAndMakeVisible(euclidPanel.getLogicControl());

    // Accent velocity knob, wired to the accent parameter.
    accentKnob.setRange(0.0, 100.0, 1.0);
    {
        const float initAmt = proc.apvts.getRawParameterValue(kAccentAmtId)->load();
        accentKnob.setValue(initAmt, juce::dontSendNotification);
    }
    accentKnob.onValueChanged = [this](double v)
    {
        if (auto* p = proc.apvts.getParameter(kAccentAmtId))
            p->setValueNotifyingHost(p->convertTo0to1((float)v));
    };
    accentKnob.onStatusUpdate = [this](const juce::String& name, const juce::String& val)
    {
        statusBar.showParam(name, val);
    };
    addAndMakeVisible(accentKnob);

    // The rhythm's modulators, aimed at the Euclid rows and Accent (MuClidMidiModDest.h).
    modulatorPanel.setDestProvider(&destProvider);
    modulatorPanel.setLayer(&proc.getModulatorLayer());
    addAndMakeVisible(modulatorPanel);

    // The Accent knob's live arc (a modulation target like the Euclid knobs), in its own units while the host plays.
    accentKnob.bindModulation("midi.accent", &proc.getModulatorLayer().modulationMatrix, [this]
    {
        return proc.sequencerPlaying.load() ? proc.liveAccent() : std::numeric_limits<float>::quiet_NaN();
    });

    euclidPanel.onPatternChanged = [this]() { refreshCircle(); };
    euclidPanel.onStatusUpdate   = [this](const juce::String& name, const juce::String& value)
    {
        statusBar.showParam(name, value);
    };

    // Catch host automation of the note and accent params so the dropdown + knob track DAW automation lanes.
    proc.apvts.addParameterListener(kMidiNoteId,  this);
    proc.apvts.addParameterListener(kAccentAmtId, this);
    startTimerHz(mu_ui::kUiRefreshHz);   // drains the flags the parameter listener raises

    // Size dropdown — Normal / Large, right-aligned in the transport bar row.
    sizeDropdown.setStatusName("Size");
    sizeDropdown.addItem("Normal", 1);
    sizeDropdown.addItem("Large",  2);
    {
        const bool isLarge = (proc.getUiScale() >= ProcessorBase::kUiScaleLarge);
        sizeDropdown.setSelectedId(isLarge ? 2 : 1, false);
    }
    sizeDropdown.onChange = [this](int id)
    {
        const float scale = (id == 2) ? ProcessorBase::kUiScaleLarge : ProcessorBase::kUiScaleMedium;
        proc.setUiScale(scale); // fires onUiScaleChanged below
    };
    addAndMakeVisible(sizeDropdown);

    // React to scale changes (from size dropdown or external trigger).
    juce::Component::SafePointer<PluginEditor> safeThis(this);
    proc.onUiScaleChanged = [safeThis](float scale)
    {
        if (auto* self = safeThis.getComponent())
        {
            mu_ui::scale = scale;
            self->setResizeLimits(mu_ui::s(kWindowW), mu_ui::s(kWindowH), 16384, 16384);
            self->setSize(mu_ui::s(kWindowW), mu_ui::s(kWindowH));
            self->sendLookAndFeelChange();
            self->resized();
            self->repaint();
        }
    };

    // The window opens at the size for the current scale, which is also its minimum; the host's
    // frame can make it larger, and the Euclid panel takes the extra width.
    setResizable(true, false);
    setResizeLimits(mu_ui::s(kWindowW), mu_ui::s(kWindowH), 16384, 16384);
    setSize(mu_ui::s(kWindowW), mu_ui::s(kWindowH));

    // The family metal look (LCD dropdowns, engraved labels, metal panel).
    lookAndFeel.setMetalStyle(true);
    lookAndFeel.setAppAccent(MuLookAndFeel::colour(MuLookAndFeel::appPurple));
    sendLookAndFeelChange();
}

PluginEditor::~PluginEditor()
{
    stopTimer();
    modulatorPanel.setLayer(nullptr);   // before the editor goes: the panel must not keep a pointer into the processor
    accentKnob.clearModBinding();
    proc.onUiScaleChanged = nullptr;
    proc.apvts.removeParameterListener(kAccentAmtId, this);
    proc.apvts.removeParameterListener(kMidiNoteId,  this);
    setLookAndFeel(nullptr);
}

void PluginEditor::parameterChanged(const juce::String& parameterID, float /*newValue*/)
{
    if (parameterID == kMidiNoteId)
        noteDirty.store(true, std::memory_order_release);
    else if (parameterID == kAccentAmtId)
        accentDirty.store(true, std::memory_order_release);
}

void PluginEditor::timerCallback()
{
    mu_ui::bindButtonsIn(*this);   // every button reports its clicks to the status bar
    modulatorPanel.setPlayheadBeat(proc.lastBeatPos.load());

    // The circle follows the pattern being played: redraw when the modulated Euclid values change, or when modulation stops.
    mu_core::EuclidOverrides ov;
    bool modulated = false;
    if (proc.appliedOverrides(ov, modulated) && (modulated != circleModulated || (modulated && ov != lastCircleOverrides)))
        refreshCircle();
    if (noteDirty.exchange(false, std::memory_order_acq_rel))
        if (const auto* note = proc.apvts.getRawParameterValue(kMidiNoteId))
            noteSelector.setSelectedId((int) note->load() + 1, false);
    if (accentDirty.exchange(false, std::memory_order_acq_rel))
        if (const auto* amt = proc.apvts.getRawParameterValue(kAccentAmtId))
            accentKnob.setValue((double) amt->load(), juce::dontSendNotification);
}

void PluginEditor::paint(juce::Graphics& g)
{
    using Id = MuLookAndFeel::ColourIds;
    using mu_ui::s;
    // Window background behind transport and status bars.
    g.fillAll(MuLookAndFeel::colour(Id::windowBackground));
    // Content area matches full-plugin RhythmPanel background (#232322 panelBackground).
    const auto content = getLocalBounds().withTrimmedTop(s(kTransportH)).withTrimmedBottom(s(kStatusH));
    g.setColour(MuLookAndFeel::colour(Id::panelBackground));
    g.fillRect(content);
    if (MuLookAndFeel::isMetal(*this))
        MuLookAndFeel::drawAccentPanel(g, content.reduced(2).toFloat(), MuLookAndFeel::appAccent(*this));
}

void PluginEditor::resized()
{
    using mu_ui::s;
    auto area = getLocalBounds();

    // Transport bar row: size dropdown right-aligned, transport bar fills the rest.
    auto transportRow = area.removeFromTop(s(kTransportH));
    const int dropW   = s(kSizeDropW);
    const int dropGap = s(MuLookAndFeel::kSpaceS);
    const int dropH   = s(MuLookAndFeel::kDropdownH);
    sizeDropdown.setBounds(transportRow.removeFromRight(dropW + dropGap)
                                        .reduced(dropGap / 2, (s(kTransportH) - dropH) / 2));
    transportBar.setBounds(transportRow);

    statusBar.setBounds(area.removeFromBottom(s(kStatusH)));

    // The rhythm controls keep their fixed band at the top; the modulators take the rest, inset like the layer panels' modulator
    // strip (at least the family's modulator height, and all the extra height of a taller window).
    modulatorPanel.setBounds(area.withTrimmedTop(s(kRhythmAreaH)).reduced(s(MuLookAndFeel::kChannelInset)));
    area = area.removeFromTop(s(kRhythmAreaH));

    const int circleSize = juce::jmin(area.getHeight(), s(MuLookAndFeel::kCircleSize));
    rhythmCircle.setBounds(area.removeFromLeft(circleSize + s(kCircleMargin))
                               .withSizeKeepingCentre(circleSize, circleSize));

    // Controls row: [Accent knob (Size 1)] [gap] [MIDI Note label] [Note dropdown (fitted)]
    auto controlsRow = area.removeFromBottom(s(kControlsH));

    // Indent by EuclideanPanel's border inset so the accent knob's left edge
    // aligns with the Steps knobs above.
    controlsRow.removeFromLeft(s(mu_ui::EuclideanPanel::kPanelInset));

    const int knobW = s(MuLookAndFeel::kKnobSize1W);
    const int knobH = s(MuLookAndFeel::kKnobSize1H);
    auto knobArea = controlsRow.removeFromLeft(knobW);
    accentKnob.setBounds(knobArea.withSizeKeepingCentre(knobW, juce::jmin(knobH, knobArea.getHeight())));

    controlsRow.removeFromLeft(s(MuLookAndFeel::kSpaceXS));
    const int labelW = s(kNoteLabelW);
    noteSelectorLabel.setBounds(controlsRow.removeFromLeft(labelW).withSizeKeepingCentre(labelW, s(kRowLabelH)));
    const int noteDropW = s(kNoteDropW);
    noteSelector.setBounds(controlsRow.removeFromLeft(noteDropW).withSizeKeepingCentre(noteDropW, s(MuLookAndFeel::kDropdownH)));

    controlsRow.removeFromLeft(s(MuLookAndFeel::kSpaceL));
    const int logicLabelW = s(kLogicLabelW);
    logicLabel.setBounds(controlsRow.removeFromLeft(logicLabelW).withSizeKeepingCentre(logicLabelW, s(kRowLabelH)));
    const int logicW = s(mu_ui::EuclideanPanel::kLogicDropW);
    euclidPanel.getLogicControl().setBounds(controlsRow.removeFromLeft(logicW).withSizeKeepingCentre(logicW, s(MuLookAndFeel::kDropdownH)));

    euclidPanel.setBounds(area);
    aboutOverlay.setBounds(getLocalBounds());
}

void PluginEditor::refreshCircle()
{
    // The modulated pattern while modulation is applied (as mu-Clid's circle), else the rhythm's own.
    const mu_core::Rhythm& r = proc.getRhythm();
    mu_core::EuclidOverrides ov;
    bool modulated = false;
    if (proc.appliedOverrides(ov, modulated) && modulated)
        rhythmCircle.setPatterns(r.genA.getStepTypes(ov.a), r.genB.getStepTypes(ov.b), r.genC.getStepTypes(ov.c));
    else
    {
        modulated = false;
        rhythmCircle.setPatterns(r.genA.getStepTypes(), r.genB.getStepTypes(), r.genC.getStepTypes());
    }
    circleModulated     = modulated;
    lastCircleOverrides = ov;
}

juce::String PluginEditor::midiNoteName(int note)
{
    static const char* names[] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    return juce::String(names[note % 12]) + juce::String(note / 12 - 1);
}

juce::AudioProcessorEditor* PluginProcessor::createEditor()
{
    return new PluginEditor(*this);
}

} // namespace mu_clid_midi
