#include "FXRow.h"

static juce::String fmtHzNum(double v)
{
    if (v < 1000.0)  return juce::String((int)std::round(v));
    if (v < 10000.0) return juce::String(v / 1000.0, 2);
    return juce::String(v / 1000.0, 1);
}

FXRow::FXRow(const juce::String& name,
             const std::vector<FXAlgorithmDef>& algorithms,
             MuLookAndFeel::ColourIds colour)
    : slotName(name), algorithmDefs(algorithms), knobColour(colour)
{
    addAndMakeVisible(enableButton);
    enableButton.setClickingTogglesState(true);
    enableButton.setToggleState(true, juce::dontSendNotification);
    enableButton.onClick = [this]
    {
        isEnabled = enableButton.getToggleState();
        if (onEnabledChanged) onEnabledChanged(isEnabled);
        if (onStatusUpdate) onStatusUpdate(slotName + " Enable", isEnabled ? "On" : "Off");
    };

    addAndMakeVisible(algorithmDropdown);
    int id = 1;
    for (auto& def : algorithmDefs)
        algorithmDropdown.addItem(def.name, id++);

    algorithmDropdown.setSelectedId(1, juce::dontSendNotification);
    algorithmDropdown.onChange = [this](int selectedId)
    {
        currentAlgorithm = selectedId - 1;
        rebuildKnobs(currentAlgorithm);
        if (onAlgorithmChanged) onAlgorithmChanged(currentAlgorithm);
        if (onStatusUpdate) onStatusUpdate(slotName + " Algorithm", algorithmDropdown.getText());
        resized();
        repaint();
    };

    if (!algorithmDefs.empty())
        rebuildKnobs(0);
}

void FXRow::setEnabled(bool enabled, juce::NotificationType n)
{
    isEnabled = enabled;
    enableButton.setToggleState(enabled, n);
}

void FXRow::setSelectedAlgorithm(int index, juce::NotificationType n)
{
    const int clamped = juce::jlimit(0, (int)algorithmDefs.size() - 1, index);

    // No-op when the algorithm hasn't actually changed. Critical: this method is
    // called from MixerOverlay::loadFromApvts on every APVTS change, and the old
    // unconditional rebuildKnobs() destroyed the slider the user was actively
    // dragging — the user's first turn would register, then the rebuild would
    // kill mouse capture and the rest of the drag went nowhere.
    if (clamped == currentAlgorithm) return;

    currentAlgorithm = clamped;
    algorithmDropdown.setSelectedId(currentAlgorithm + 1, false);
    rebuildKnobs(currentAlgorithm);

    if (n == juce::sendNotification && onAlgorithmChanged)
        onAlgorithmChanged(currentAlgorithm);

    resized();
    repaint();
}

void FXRow::setParamValue(const juce::String& id, float value)
{
    for (auto& k : knobs)
    {
        if (k->getSlider().getName() == id)
        {
            k->setValue(static_cast<double>(value), juce::dontSendNotification);
            return;
        }
    }
}

void FXRow::hideParameter(const juce::String& id)
{
    if (! hiddenParamIds.contains(id))
        hiddenParamIds.add(id);
    rebuildKnobs(currentAlgorithm);
    resized();
}

void FXRow::setKnobsVisible(bool visible)
{
    knobsVisible = visible;
    for (auto& k : knobs)
        k->setVisible(visible);
    resized();
    repaint();
}

void FXRow::resized()
{
    // Every literal pixel value goes through mu_ui::s() so toggling the UI
    // scale (Small / Medium / Large) propagates uniformly. At Medium (scale
    // = 1.0) s() is the identity, so visual output is unchanged.
    using mu_ui::s;
    const int h = getHeight();
    int x = s(kPadding);

    enableButton.setBounds(x, (h - s(22)) / 2, s(kToggleW), s(22));
    x += s(kToggleW + kPadding);

    // Name label area is painted, not a component — advance x past it.
    x += s(kNameW + kPadding);

    algorithmDropdown.setBounds(x, (h - s(MuLookAndFeel::kDropdownH)) / 2, s(MuLookAndFeel::kDropdownW), s(MuLookAndFeel::kDropdownH));
    x += s(MuLookAndFeel::kDropdownW + kPadding);

    // Knob size is fixed (Size 1) — both width AND height. Never derived from
    // the row's getHeight() so the visible circle stays the same regardless
    // of the parent's allocation. Excess vertical space becomes padding
    // above/below the knob cell.
    if (knobsVisible)
    {
        const int knobW = s(MuLookAndFeel::kKnobSize1W);
        const int knobH = s(MuLookAndFeel::kKnobSize1H);
        const int knobY = (h - knobH) / 2;
        for (auto& k : knobs)
        {
            k->setBounds(x, knobY, knobW, knobH);
            x += knobW;
        }
    }
}

void FXRow::paint(juce::Graphics& g)
{
    // Metal style: the row sits in a raised box the mixer paints behind it, its name engraved.
    const bool metal = MuLookAndFeel::isMetal(*this);
    // The name slot just right of the On button, at the same scale as the controls resized() places.
    const juce::Rectangle<int> nameR { mu_ui::s(kPadding + kToggleW + kPadding), 0, mu_ui::s(kNameW), getHeight() };
    g.setFont(MuLookAndFeel::uiFont(mu_ui::sf(11.0f)));
    if (metal)
    {
        MuLookAndFeel::drawEngravedText(g, slotName, nameR,
                                        juce::Justification::centredLeft,
                                        MuLookAndFeel::colour(MuLookAndFeel::labelText), false);
    }
    else
    {
        // Row background, bottom separator line, slot name.
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::panelBackground));
        g.fillRect(getLocalBounds());
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::segmentInactiveBorder));
        g.drawLine(0.0f, static_cast<float>(getHeight() - 1),
                   static_cast<float>(getWidth()), static_cast<float>(getHeight() - 1), 0.5f);
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::labelText));
        g.drawText(slotName, nameR, juce::Justification::centredLeft);
    }

    // Dim overlay when disabled
    if (!isEnabled)
    {
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::backgroundFxRowDim));
        g.fillRect(getLocalBounds());
    }

}

void FXRow::rebuildKnobs(int algorithmIndex)
{
    for (auto& k : knobs)
        removeChildComponent(k.get());
    knobs.clear();

    if (algorithmIndex < 0 || algorithmIndex >= (int)algorithmDefs.size())
        return;

    const auto& def = algorithmDefs[algorithmIndex];
    for (auto& param : def.params)
    {
        if (hiddenParamIds.contains(param.id)) continue; // e.g. "mix" hidden in send/return rows
        auto knob = std::make_unique<KnobWithLabel>(param.name, knobColour);
        knob->setRange(param.minVal, param.maxVal);
        if (param.isSkewed()) knob->getSlider().setSkewFactorFromMidPoint(param.centre);   // the curve the stored knob position maps through
        knob->setValue(param.defaultVal, juce::dontSendNotification);
        knob->getSlider().setName(param.id);

        if (param.units == "Hz")
        {
            knob->setLabel(param.name);
            knob->getSlider().textFromValueFunction = [](double v) -> juce::String {
                return fmtHzNum(v);
            };
            knob->getSlider().valueFromTextFunction = [](const juce::String& t) -> double {
                const juce::String s = t.trim().toLowerCase();
                if (s.containsIgnoreCase("khz"))
                    return s.getDoubleValue() * 1000.0;
                return s.getDoubleValue();
            };
        }
        else if (param.units == "%")
        {
            knob->getSlider().textFromValueFunction = [](double v) -> juce::String {
                return juce::String((int)std::round(v));
            };
            knob->getSlider().valueFromTextFunction = [](const juce::String& s) -> double {
                return s.retainCharacters("-0123456789.").getDoubleValue();
            };
        }
        else if (param.units == "ms")
        {
            knob->setLabel(param.name);
            knob->getSlider().textFromValueFunction = [](double v) -> juce::String {
                if (v < 1000.0) return juce::String((int)std::round(v));
                return juce::String(v / 1000.0, 2);
            };
            knob->getSlider().valueFromTextFunction = [](const juce::String& t) -> double {
                const juce::String s = t.trim().toLowerCase();
                if (s.endsWith("s") && !s.endsWith("ms"))
                    return s.dropLastCharacters(1).getDoubleValue() * 1000.0;
                return s.retainCharacters("-0123456789.").getDoubleValue();
            };
        }
        else if (param.units == "s")
        {
            // seconds (reverb Decay): two decimals below one second (Spring is 0.35), one above, so the short
            // values are readable and typed numbers parse as they are written.
            knob->getSlider().textFromValueFunction = [](double v) -> juce::String {
                return juce::String(v, v < 1.0 ? 2 : 1);
            };
            knob->getSlider().valueFromTextFunction = [](const juce::String& s) -> double {
                return s.retainCharacters("-0123456789.").getDoubleValue();
            };
        }
        else if (param.minVal == 0.0f && param.maxVal == 1.0f)
        {
            // unitless 0..1 params (reverb Size, Diffusion, Damp, Mod, Dirt)
            // displayed as 0..100 integer so users see what they're adjusting.
            knob->getSlider().textFromValueFunction = [](double v) -> juce::String {
                return juce::String((int)std::round(v * 100.0));
            };
            knob->getSlider().valueFromTextFunction = [](const juce::String& s) -> double {
                return juce::jlimit(0.0, 1.0,
                    s.retainCharacters("-0123456789.").getDoubleValue() / 100.0);
            };
        }
        else
        {
            knob->getSlider().setNumDecimalPlacesToDisplay(0);
        }

        // The status bar reads number and unit together, whatever the knob's own (bare-number) readout shows.
        if      (param.units == "Hz") knob->setStatusUnit(mu_fmt::Unit::Hz);
        else if (param.units == "%")  knob->setStatusUnit(mu_fmt::Unit::Percent100);
        else if (param.units == "ms") knob->setStatusUnit(mu_fmt::Unit::Ms);
        else if (param.units == "s")  knob->setStatusUnit(mu_fmt::Unit::Seconds);
        else if (param.minVal == 0.0f && param.maxVal == 1.0f) knob->setStatusUnit(mu_fmt::Unit::Percent01);

        knob->onStatusUpdate = [this](const juce::String& n, const juce::String& v)
        {
            if (onStatusUpdate) onStatusUpdate(n, v);
        };

        knob->onValueChanged = [this, id = param.id](double value)
        {
            if (onParamChanged) onParamChanged(id, static_cast<float>(value));
        };

        addAndMakeVisible(*knob);
        knobs.push_back(std::move(knob));
    }
}
