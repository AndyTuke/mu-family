#include "DelayRow.h"
#include "UI/StatusSink.h"
#include "ValueFormat.h"

// modeDropdown IDs: 1=Free, 2=1/32, 3=1/16, 4=1/8, 5=1/4
static int denomToDropdownId(int denom)
{
    switch (denom)
    {
        case 32: return 2;
        case 16: return 3;
        case  8: return 4;
        case  4: return 5;
        default: return 5;  // fall back to 1/4
    }
}

static int dropdownIdToDenom(int id)
{
    switch (id)
    {
        case 2: return 32;
        case 3: return 16;
        case 4: return  8;
        case 5: return  4;
        default: return 4;
    }
}

DelayRow::DelayRow()
{
    enableButton.setClickingTogglesState(true);
    enableButton.setToggleState(true, juce::dontSendNotification);
    enableButton.onClick = [this]
    {
        isEnabled = enableButton.getToggleState();
        if (onEnabledChanged) onEnabledChanged(isEnabled);
        if (onStatusUpdate) onStatusUpdate("Delay Enable", isEnabled ? "On" : "Off");
        repaint();
    };
    addAndMakeVisible(enableButton);

    modeDropdown.addItem("Free", 1);
    modeDropdown.addItem("1/32", 2);
    modeDropdown.addItem("1/16", 3);
    modeDropdown.addItem("1/8",  4);
    modeDropdown.addItem("1/4",  5);
    modeDropdown.setSelectedId(1, false);
    modeDropdown.onChange = [this](int id)
    {
        const bool nowSync = (id != 1);
        if (nowSync != syncMode)
        {
            syncMode = nowSync;
            updateModeVisibility();
            if (onSyncChanged) onSyncChanged(syncMode);
        }
        if (syncMode)
            fireSyncParams();
        if (onStatusUpdate) onStatusUpdate("Delay Time", modeDropdown.getText());
    };
    addAndMakeVisible(modeDropdown);

    modifierSegment.onChange = [this](int index)
    {
        fireSyncParams();
        static const char* const names[] = { "Straight", "Dotted", "Triplet" };
        if (onStatusUpdate) onStatusUpdate("Delay Time Feel", names[juce::jlimit(0, 2, index)]);
    };
    addAndMakeVisible(modifierSegment);

    multipleKnob.setRange(1.0, 8.0, 1.0);
    multipleKnob.setValue(1.0, juce::dontSendNotification);
    multipleKnob.getSlider().textFromValueFunction = [](double v) -> juce::String {
        return juce::String((int)std::round(v));
    };
    multipleKnob.onValueChanged = [this](double) { fireSyncParams(); };
    multipleKnob.onStatusUpdate = [this](const juce::String& n, const juce::String& v)
    {
        if (onStatusUpdate) onStatusUpdate(n, v);
    };
    addAndMakeVisible(multipleKnob);

    msKnob.setRange(1.0, 4000.0, 1.0);
    msKnob.getSlider().setSkewFactorFromMidPoint(250.0);   // matches the parameter's curve
    msKnob.setValue(250.0, juce::dontSendNotification);
    msKnob.getSlider().textFromValueFunction = [](double v) -> juce::String {
        return juce::String((int)std::round(v));
    };
    msKnob.onValueChanged = [this](double v)
    {
        if (onFreeMsChanged) onFreeMsChanged(static_cast<float>(v));
    };
    msKnob.onStatusUpdate = [this](const juce::String&, const juce::String&)
    {
        if (onStatusUpdate) onStatusUpdate("Time", juce::String((int)std::round(msKnob.getValue())) + " ms");
    };
    addAndMakeVisible(msKnob);

    feedbackKnob.setRange(0.0, 100.0, 1.0);
    feedbackKnob.setValue(40.0, juce::dontSendNotification);
    feedbackKnob.getSlider().textFromValueFunction = [](double v) -> juce::String {
        return juce::String((int)std::round(v));
    };
    feedbackKnob.onValueChanged = [this](double v)
    {
        if (onFeedbackChanged) onFeedbackChanged(static_cast<float>(v) / 100.0f);
    };
    feedbackKnob.setStatusUnit(mu_fmt::Unit::Percent100);
    feedbackKnob.onStatusUpdate = [this](const juce::String& n, const juce::String& v)
    {
        if (onStatusUpdate) onStatusUpdate(n, v);
    };
    addAndMakeVisible(feedbackKnob);

    spreadKnob.setRange(0.0, 100.0, 0.1);
    spreadKnob.setValue(0.0, juce::dontSendNotification);
    spreadKnob.getSlider().textFromValueFunction = [](double v) -> juce::String {
        return juce::String((int)std::round(v));
    };
    spreadKnob.onValueChanged = [this](double v)
    {
        if (onSpreadChanged) onSpreadChanged(static_cast<float>(v) / 100.0f);
    };
    spreadKnob.setStatusUnit(mu_fmt::Unit::Percent100);
    spreadKnob.onStatusUpdate = [this](const juce::String& n, const juce::String& v)
    {
        if (onStatusUpdate) onStatusUpdate(n, v);
    };
    addAndMakeVisible(spreadKnob);

    dirtKnob.setRange(0.0, 100.0, 0.1);
    dirtKnob.setValue(0.0, juce::dontSendNotification);
    dirtKnob.getSlider().textFromValueFunction = [](double v) -> juce::String {
        return juce::String((int)std::round(v));
    };
    dirtKnob.onValueChanged = [this](double v)
    {
        if (onDirtChanged) onDirtChanged(static_cast<float>(v) / 100.0f);
    };
    dirtKnob.setStatusUnit(mu_fmt::Unit::Percent100);
    dirtKnob.onStatusUpdate = [this](const juce::String& n, const juce::String& v)
    {
        if (onStatusUpdate) onStatusUpdate(n, v);
    };
    addAndMakeVisible(dirtKnob);

    // Tone: a low-pass on the repeats, 500 Hz..20 kHz on a log taper (centre 3.16 kHz, as the parameter); 20 kHz is open.
    toneKnob.setRange(500.0, 20000.0, 1.0);
    toneKnob.getSlider().setSkewFactorFromMidPoint(3162.0);
    toneKnob.setValue(20000.0, juce::dontSendNotification);
    toneKnob.getSlider().textFromValueFunction = [](double v) -> juce::String { return mu_fmt::freq(v, false); };
    toneKnob.onValueChanged = [this](double v)
    {
        if (onToneChanged) onToneChanged(static_cast<float>(v));
    };
    toneKnob.setStatusUnit(mu_fmt::Unit::Hz);
    toneKnob.onStatusUpdate = [this](const juce::String& n, const juce::String& v)
    {
        if (onStatusUpdate) onStatusUpdate(n, v);
    };
    addAndMakeVisible(toneKnob);

    // Stereo mode: Stereo or Ping-Pong. It reports to the status bar through its status name (not onStatusUpdate, or it would
    // report twice).
    stereoModeSegment.onChange = [this](int index)
    {
        if (onPingPongChanged) onPingPongChanged(index == 1);
    };
    mu_ui::setStatusName(stereoModeSegment, "Stereo Mode");
    addAndMakeVisible(stereoModeSegment);

    updateModeVisibility();
}

void DelayRow::setEnabled(bool e, juce::NotificationType n)
{
    isEnabled = e;
    enableButton.setToggleState(e, n);
    repaint();
}

void DelayRow::setSyncMode(bool sync)
{
    syncMode = sync;
    if (!sync)
        modeDropdown.setSelectedId(1, false);
    else if (modeDropdown.getSelectedId() == 1)
        modeDropdown.setSelectedId(5, false);  // default to 1/4
    updateModeVisibility();
}

void DelayRow::setFreeMs(float ms)
{
    msKnob.setValue(static_cast<double>(ms), juce::dontSendNotification);
}

void DelayRow::setSyncParams(int denominator, bool dotted, bool triplet, int count)
{
    modeDropdown.setSelectedId(denomToDropdownId(denominator), false);
    modifierSegment.setSelectedIndex(dotted ? 1 : triplet ? 2 : 0, false);
    multipleKnob.setValue(static_cast<double>(count), juce::dontSendNotification);
}

void DelayRow::setShowHeader(bool show)
{
    showHeader = show;
    enableButton.setVisible(show);
    resized();
    repaint();
}

void DelayRow::setFeedback(float v) { feedbackKnob.setValue(v * 100.0, juce::dontSendNotification); }
void DelayRow::setSpread(float v)   { spreadKnob.setValue(v * 100.0, juce::dontSendNotification); }
void DelayRow::setDirt(float v)     { dirtKnob.setValue(v * 100.0, juce::dontSendNotification); }
void DelayRow::setTone(float hz)    { toneKnob.setValue(hz, juce::dontSendNotification); }
void DelayRow::setPingPong(bool on) { stereoModeSegment.setSelectedIndex(on ? 1 : 0, false); }

void DelayRow::updateModeVisibility()
{
    modifierSegment.setVisible(syncMode);
    multipleKnob      .setVisible(syncMode);
    msKnob         .setVisible(!syncMode);
    resized();
    repaint();
}

void DelayRow::fireSyncParams()
{
    if (!onSyncParamChanged) return;
    const int id          = modeDropdown.getSelectedId();
    const int denominator = dropdownIdToDenom(id);
    const int mod         = modifierSegment.getSelectedIndex();
    const bool dotted     = (mod == 1);
    const bool triplet    = (mod == 2);
    const int count       = juce::jmax(1, static_cast<int>(multipleKnob.getValue()));
    onSyncParamChanged(denominator, dotted, triplet, count);
}

void DelayRow::resized()
{
    using mu_ui::s;
    const int h = getHeight();
    int x = s(kPad);

    // Knob size is fixed (Size 1) — both width AND height. Never derived from
    // the row's getHeight() so the visible circle stays the same regardless
    // of the parent's allocation.
    const int knobW = s(MuLookAndFeel::kKnobSize1W);
    const int knobH = s(MuLookAndFeel::kKnobSize1H);
    const int knobY = (h - knobH) / 2;

    if (showHeader)
    {
        enableButton.setBounds(x, (h - s(22)) / 2, s(kToggleW), s(22));
        x += s(kToggleW + kPad);
        x += s(kNameW + kPad);  // name label is drawn, not a component
    }

    if (syncMode)
    {
        // Dropdown and modifier stacked vertically in the same column
        const int colH = s(24 + kPad + 24);
        const int colY = (h - colH) / 2;
        modeDropdown   .setBounds(x, colY,                 s(MuLookAndFeel::kDropdownW), s(MuLookAndFeel::kDropdownH));
        modifierSegment.setBounds(x, colY + s(MuLookAndFeel::kDropdownH + kPad),  s(MuLookAndFeel::kDropdownW), s(MuLookAndFeel::kDropdownH));
        x += s(MuLookAndFeel::kDropdownW + kPad);
        multipleKnob   .setBounds(x, knobY, knobW, knobH);
        x += knobW + s(kPad);
    }
    else
    {
        modeDropdown.setBounds(x, (h - s(MuLookAndFeel::kDropdownH)) / 2, s(MuLookAndFeel::kDropdownW), s(MuLookAndFeel::kDropdownH));
        x += s(MuLookAndFeel::kDropdownW + kPad);
        msKnob.setBounds(x, knobY, knobW, knobH);
        x += knobW + s(kPad);
    }

    // Feedback, Tone, Dirt, Spread, then the stereo-mode switch (design-ui-family.md section 6, DelayRow).
    feedbackKnob.setBounds(x,             knobY, knobW, knobH);
    toneKnob    .setBounds(x + knobW,     knobY, knobW, knobH);
    dirtKnob    .setBounds(x + knobW * 2, knobY, knobW, knobH);
    spreadKnob  .setBounds(x + knobW * 3, knobY, knobW, knobH);
    stereoModeSegment.setBounds(x + knobW * 4 + s(kPad), (getHeight() - s(MuLookAndFeel::kDropdownH)) / 2,
                                s(MuLookAndFeel::kDropdownW), s(MuLookAndFeel::kDropdownH));
}

void DelayRow::paint(juce::Graphics& g)
{
    // Metal style: the row sits in a raised box the mixer paints behind it, its name engraved.
    const bool metal = MuLookAndFeel::isMetal(*this);
    if (! metal)
    {
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::panelBackground));
        g.fillRect(getLocalBounds());
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::segmentInactiveBorder));
        g.drawLine(0.0f, static_cast<float>(getHeight() - 1),
                   static_cast<float>(getWidth()), static_cast<float>(getHeight() - 1), 0.5f);
    }

    if (showHeader)
    {
        // The name slot just right of the On button, at the same scale as the controls resized() places.
        const juce::Rectangle<int> nameR { mu_ui::s(kPad + kToggleW + kPad), 0, mu_ui::s(kNameW), getHeight() };
        g.setFont(MuLookAndFeel::uiFont(mu_ui::sf(11.0f)));
        if (metal)
            MuLookAndFeel::drawEngravedText(g, "Delay", nameR,
                                            juce::Justification::centredLeft,
                                            MuLookAndFeel::colour(MuLookAndFeel::labelText), false);
        else
        {
            g.setColour(MuLookAndFeel::colour(MuLookAndFeel::labelText));
            g.drawText("Delay", nameR, juce::Justification::centredLeft);
        }
    }

    if (!isEnabled)
    {
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::backgroundFxRowDim));
        g.fillRect(getLocalBounds());
    }
}
