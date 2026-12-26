#include "KnobWithLabel.h"
#include "Audio/InsertSlotConfig.h"

KnobWithLabel::KnobWithLabel(const juce::String& label,
                             MuLookAndFeel::ColourIds categoryColour)
    : labelText(label), knobColour(categoryColour)
{
    slider.setSliderStyle(juce::Slider::RotaryVerticalDrag);
    addMouseListener(this, true);   // sees the slider's clicks too, for the right-click menu
    slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    // State the sweep explicitly rather than inheriting JUCE's default, so the angle
    // the rotary is drawn against and the one the overlays below use are the same
    // constant and cannot drift apart.
    MuLookAndFeel::applyRotarySweep(slider);
    // Scroll-wheel events from the DAW (timeline scroll during playback) would
    // otherwise change knob values on hover. Disable to prevent accidental edits.
    slider.setScrollWheelEnabled(false);
    slider.setColour(juce::Slider::rotarySliderFillColourId,
                     MuLookAndFeel::colour(knobColour));
    slider.setColour(juce::Slider::rotarySliderOutlineColourId,
                     MuLookAndFeel::colour(MuLookAndFeel::segmentInactiveBorder));
    slider.setDoubleClickReturnValue(false, slider.getMinimum());

    slider.onValueChange = [this]
    {
        repaint();  // refresh value text in dead zone
        if (settingRange) return;   // suppress callbacks from setRange clip
        if (onStatusUpdate)
            onStatusUpdate(labelText, statusValueText());
        if (onValueChanged)
            onValueChanged(slider.getValue());
    };

    slider.addMouseListener(this, false);
    addAndMakeVisible(slider);
}

juce::String KnobWithLabel::statusValueText()
{
    return statusTextFromValue ? statusTextFromValue(slider.getValue()) : slider.getTextFromValue(slider.getValue());
}

bool KnobWithLabel::isSteppedControl() const
{
    return MuLookAndFeel::steppedSegments(slider) >= 0;   // same rule the ticks use
}

void KnobWithLabel::setRange(double min, double max, double step)
{
    // JUCE's Slider::setRange clips the current value to the new range
    // and fires onValueChange even when the caller would have wanted dontSendNotification.
    // Programmatic range refreshes (EuclideanPanel::updateRangesA/B/C) would otherwise
    // cascade through APVTS into repeated updatePattern() calls; the sequencer's
    // "absorb current step" snapshot logic then drops audible hits while the user
    // drags the steps knob. Suppress the callback here — the owning panel reloads
    // its values from the canonical APVTS state right after.
    // A collapsed range (max <= min, e.g. a pad with no room left) is invalid for JUCE's
    // NormalisableRange and divides by zero in its 0..1 mapping, so keep a one-step range;
    // the owning panel's layout clamp pulls any value above the real maximum back.
    if (max <= min)
        max = min + (step > 0.0 ? step : 1.0);

    settingRange = true;
    slider.setRange(min, max, step);
    settingRange = false;
}

void KnobWithLabel::setValue(double v, juce::NotificationType n)
{
    slider.setValue(v, n);
}

double KnobWithLabel::getValue() const
{
    return slider.getValue();
}

void KnobWithLabel::setLabel(const juce::String& newLabel)
{
    labelText = newLabel;
    repaint();
}

void KnobWithLabel::setIsModulated(bool b)
{
    if (isModulated != b) { isModulated = b; repaint(); }
}

void KnobWithLabel::setModulatedNorm(float norm01)
{
    if (! std::isnan(norm01))
        norm01 = juce::jlimit(0.0f, 1.0f, norm01);
    // Repaint only when the ring moves visibly (or appears / disappears): a live modulated
    // value changes a little every tick, and each repaint redraws the whole knob.
    const bool wasShown = ! std::isnan(modulatedNorm);
    const bool nowShown = ! std::isnan(norm01);
    if (wasShown != nowShown || (nowShown && std::abs(norm01 - modulatedNorm) >= kModRepaintStep))
    {
        modulatedNorm = norm01;
        repaint();
    }
}

void KnobWithLabel::setModulatedActual(float actualValue) noexcept
{
    // Route the actual value through the slider's own proportion-of-length so
    // the arc respects the slider's skew (setSkewFactor / setSkewFactorFromMidPoint)
    // by construction — same path as the needle's baseAngle in paintOverChildren.
    // Without this, a snapshot pre-normalised via a different curve (e.g. pure
    // log) than the slider (e.g. midPoint skew) makes the arc cross over the
    // needle: appearing as a "negative" indicator below the midPoint and
    // "positive" above. Original bug visible on Filter Cutoff at low values
    // (mod ring drew counter-clockwise from the needle) vs high values (drew
    // clockwise) — same mod amount, different visual.
    if (std::isnan(actualValue))
    {
        setModulatedNorm(std::numeric_limits<float>::quiet_NaN());
        return;
    }
    setModulatedNorm((float) slider.valueToProportionOfLength((double) actualValue));
}

void KnobWithLabel::setLockMarks(bool locked, double ghostValue)
{
    const float ghost = std::isnan(ghostValue) ? std::numeric_limits<float>::quiet_NaN()
                                               : (float) slider.valueToProportionOfLength(ghostValue);
    if (locked == lockLed && ((std::isnan(ghost) && std::isnan(lockGhostNorm)) || ghost == lockGhostNorm)) return;
    lockLed = locked;
    lockGhostNorm = ghost;
    repaint();
}

void KnobWithLabel::setOverrideMode(OverrideMode mode)
{
    if (mode == overrideMode) return;
    overrideMode = mode;
    // The ring fill is the category colour, or the absolute (amber) tint in Absolute.
    slider.setColour(juce::Slider::rotarySliderFillColourId,
                     MuLookAndFeel::colour(mode == OverrideMode::absolute ? MuLookAndFeel::indicatorAbsoluteTint : knobColour));
    if (mode == OverrideMode::absolute) slider.getProperties().set(MuLookAndFeel::kKnobOwnTint, true);   // over the app colour
    else                                slider.getProperties().remove(MuLookAndFeel::kKnobOwnTint);
    repaint();
}

void KnobWithLabel::resized()
{
    using mu_ui::s;
    const int labelH = s(MuLookAndFeel::kKnobLabelH);
    const int topPad = s(MuLookAndFeel::kKnobTopPad);
    slider.setBounds(0, topPad, getWidth(), getHeight() - labelH - topPad);
}

void KnobWithLabel::mouseDown(const juce::MouseEvent& e)
{
    if (! e.mods.isPopupMenu() || ! contextMenuProvider) return;
    const auto entries = contextMenuProvider();
    if (entries.empty()) return;
    auto actions = std::make_shared<std::vector<MenuEntry>>(entries);
    juce::PopupMenu menu;
    for (size_t i = 0; i < actions->size(); ++i)
    {
        if ((*actions)[i].separatorBefore) menu.addSeparator();
        menu.addItem((int) i + 1, (*actions)[i].text, true, (*actions)[i].ticked);
    }
    juce::Component::SafePointer<KnobWithLabel> safe(this);   // the actions act on the knob's owner, which goes when the knob does
    menu.showMenuAsync(juce::PopupMenu::Options(), [safe, actions](int picked)
    {
        if (safe != nullptr && picked > 0 && (*actions)[(size_t) picked - 1].action) (*actions)[(size_t) picked - 1].action();
    });
}

void KnobWithLabel::mouseDoubleClick(const juce::MouseEvent&)
{
    if (doubleClickOverride && doubleClickOverride()) return;
    showInlineEditor();
}

void KnobWithLabel::showInlineEditor()
{
    using mu_ui::s;
    using mu_ui::sf;
    const int   labelH  = s(MuLookAndFeel::kKnobLabelH);
    const int   topPad  = s(MuLookAndFeel::kKnobTopPad);
    const float sliderH = (float)(getHeight() - labelH - topPad);
    const float radius  = juce::jmin((float)getWidth(), sliderH) * 0.5f - sf(2.0f);
    const float cy      = (float)topPad + sliderH * 0.5f;
    const int   valueY  = (int)(cy + radius * 0.75f) - s(5);

    inlineEditor = std::make_unique<juce::TextEditor>();
    auto* ed = inlineEditor.get();

    ed->setFont(MuLookAndFeel::uiFont(sf(MuLookAndFeel::kKnobValueFont)));
    ed->setJustification(juce::Justification::centred);
    ed->setColour(juce::TextEditor::backgroundColourId,
                  MuLookAndFeel::colour(MuLookAndFeel::panelBackground));
    ed->setColour(juce::TextEditor::textColourId,
                  MuLookAndFeel::colour(MuLookAndFeel::labelText));
    ed->setColour(juce::TextEditor::outlineColourId,
                  MuLookAndFeel::colour(MuLookAndFeel::knobEuclidean));
    ed->setBounds(1, valueY, getWidth() - 2, s(12));
    ed->setText(slider.getTextFromValue(slider.getValue()), false);
    ed->selectAll();

    // Deleting the TextEditor synchronously from inside its own callback causes
    // re-entrant destruction (the destructor fires focusLost → onFocusLost → commit).
    // Instead: null all callbacks first to break re-entrancy, then schedule deletion.
    juce::Component::SafePointer<KnobWithLabel> safeThis(this);
    auto asyncClose = [safeThis]
    {
        if (safeThis)
        {
            safeThis->inlineEditor.reset();
            safeThis->repaint();
        }
    };

    auto commitValue = [this, ed, asyncClose]
    {
        const double v = slider.getValueFromText(ed->getText());
        ed->onReturnKey = nullptr;
        ed->onEscapeKey = nullptr;
        ed->onFocusLost = nullptr;
        slider.setValue(juce::jlimit(slider.getMinimum(), slider.getMaximum(), v));
        juce::MessageManager::callAsync(asyncClose);
    };
    auto cancelEdit = [ed, asyncClose]
    {
        ed->onReturnKey = nullptr;
        ed->onEscapeKey = nullptr;
        ed->onFocusLost = nullptr;
        juce::MessageManager::callAsync(asyncClose);
    };

    ed->onReturnKey = commitValue;
    ed->onEscapeKey = cancelEdit;
    ed->onFocusLost = commitValue;

    addAndMakeVisible(ed);
    ed->grabKeyboardFocus();
}

void KnobWithLabel::mouseEnter(const juce::MouseEvent&)
{
    if (onStatusUpdate)
        onStatusUpdate(labelText, statusValueText());
}

void KnobWithLabel::paint(juce::Graphics& g)
{
    using mu_ui::s;
    using mu_ui::sf;
    const int labelH = s(MuLookAndFeel::kKnobLabelH);

    // Cast shadow under the rotary (the child slider paints over it), falling down-left
    // away from the top-right light. Drawn here because the cell has room round the dial.
    if (auto* mlf = dynamic_cast<MuLookAndFeel*>(&getLookAndFeel()))
    {
        const auto geo = mlf->getRotaryGeometry(slider.getBounds());
        MuLookAndFeel::drawKnobCastShadow(g, geo.centre, geo.radius);
    }

    // Label below knob
    g.setFont(MuLookAndFeel::uiFont(sf(MuLookAndFeel::kKnobLabelFont)));
    g.setColour(MuLookAndFeel::colour(MuLookAndFeel::labelText));
    const juce::Rectangle<int> labelArea(0, getHeight() - labelH, getWidth(), labelH);
    if (MuLookAndFeel::isMetal(*this))
        MuLookAndFeel::drawEngravedText(g, labelText, labelArea, juce::Justification::centred,
                                        MuLookAndFeel::colour(MuLookAndFeel::labelText));
    else
        g.drawText(labelText, labelArea, juce::Justification::centred, true);

    // Value text is drawn in paintOverChildren, after the rotary — see there.
}

void KnobWithLabel::bindModulation(const char*             destId,
                                   const ModulationMatrix* matrix,
                                   std::function<float()>  liveValueFn,
                                   bool                    normMode)
{
    modDestId    = destId ? destId : "";
    modMatrix    = matrix;
    modLiveValue = std::move(liveValueFn);
    modNormMode  = normMode;
    hasModBind   = true;
    lastModRevision   = -1;      // force a rescan against the (possibly new) matrix on next tick
    modAssignedCached = false;
    if (!isTimerRunning()) startTimerHz(mu_ui::kUiRefreshHz);
}

void KnobWithLabel::clearModBinding() noexcept
{
    hasModBind   = false;
    modMatrix    = nullptr;
    modLiveValue = nullptr;
    modDestId.clear();
    setIsModulated(false);
    setModulatedNorm(std::numeric_limits<float>::quiet_NaN());
    if (!grSource) stopTimer();
}

void KnobWithLabel::setGRSource(const std::atomic<float>* gr)
{
    grSource     = gr;
    meterIsLevel   = false;
    grDisplay      = 0.0f;
    levelGRDisplay = 0.0f;
    if (gr) startTimerHz(mu_ui::kUiRefreshHz);
    else if (!hasModBind) stopTimer();
    repaint();
}

void KnobWithLabel::setLevelSource(const std::atomic<float>* level)
{
    setGRSource(level);
    meterIsLevel = level != nullptr;
}

void KnobWithLabel::timerCallback()
{
    if (! isShowing()) return;   // panel hidden — the ring + GR arc catch up when it is shown

    if (hasModBind)
    {
        // The "is this destination modulated?" flag only changes when the matrix's
        // assignment list does — re-scan it only when the revision moved, not every tick.
        if (modMatrix)
        {
            // Read the published snapshot, not the live list: a state restore may rebuild it off this thread.
            const auto snap = modMatrix->assignedSnapshot();
            const int rev = snap != nullptr ? snap->revision : 0;
            if (rev != lastModRevision)
            {
                bool assigned = false;
                if (snap != nullptr)
                    for (const auto& d : snap->destinations)
                        if (d == modDestId) { assigned = true; break; }
                modAssignedCached = assigned;
                lastModRevision   = rev;
            }
        }
        else
        {
            modAssignedCached = false;
        }
        const bool assigned = modAssignedCached;
        setIsModulated(assigned);
        const float kNaN = std::numeric_limits<float>::quiet_NaN();
        const float live = (assigned && modLiveValue) ? modLiveValue() : kNaN;
        if (modNormMode) setModulatedNorm(live);
        else             setModulatedActual(live);
    }

    // A level source carries the level and the gain reduction packed together; a GR source is the gain reduction alone.
    float incoming = grSource ? grSource->load() : 0.0f;
    float incomingGR = 0.0f;
    if (meterIsLevel) mu_ui::unpackLevelAndGR(incoming, incoming, incomingGR);

    // Instant rise, smoothed fall, for each meter.
    const auto follow = [](float shown, float in)
    {
        return juce::jlimit(0.0f, 1.0f, in > shown ? in : kGRRelease * shown + (1.0f - kGRRelease) * in);
    };
    const float prev   = grDisplay;
    const float prevGR = levelGRDisplay;
    grDisplay      = follow(grDisplay, incoming);
    levelGRDisplay = follow(levelGRDisplay, incomingGR);
    const auto changed = [](float a, float b) { return (a > 0.005f) != (b > 0.005f) || std::abs(a - b) > 0.001f; };
    if (changed(prev, grDisplay) || changed(prevGR, levelGRDisplay))
        repaint();
}

void KnobWithLabel::paintOverChildren(juce::Graphics& g)
{
    // Value text. Drawn here rather than in paint() because paint() runs before the
    // child slider does: a style that fills the area the text sits in would bury it.
    // The text is ours, its placement is the style's.
    if (auto* mlf = dynamic_cast<MuLookAndFeel*>(&getLookAndFeel()))
        mlf->drawKnobValueText(g, slider.getBounds(),
                               slider.getTextFromValue(slider.getValue()),
                               isSteppedControl() || overrideMode == OverrideMode::absolute);   // an Absolute knob always shows its actual value

    // Modulation indicator ring and GR arc overlay.
    if (! isModulated && std::isnan(modulatedNorm) && grDisplay <= 0.005f && levelGRDisplay <= 0.005f
        && ! lockLed && std::isnan(lockGhostNorm)) return;

    using mu_ui::sf;

    // Ask whoever draws the rotary where its ring is, rather than assuming. Any
    // LookAndFeel that isn't ours falls back to the standard placement.
    MuLookAndFeel::RotaryGeometry geo;
    if (auto* mlf = dynamic_cast<MuLookAndFeel*>(&getLookAndFeel()))
        geo = mlf->getRotaryGeometry(slider.getBounds());
    else
    {
        const auto b = slider.getBounds().toFloat();
        geo = { b.getCentre(), juce::jmin(b.getWidth(), b.getHeight()) * 0.5f - sf(2.0f),
                MuLookAndFeel::kRotaryStartAngle, MuLookAndFeel::kRotaryEndAngle };
    }

    const float cx = geo.centre.x;
    const float cy = geo.centre.y;
    const float radius     = geo.radius;
    const float startAngle = geo.startAngle;
    const float endAngle   = geo.endAngle;

    // Annotation offsets scale with the knob: a style that insets its ring can leave
    // only a pixel or two of headroom at the smallest sizes, which fixed offsets
    // would overrun.
    const float ringOff = juce::jmax(sf(2.0f), radius * 0.08f);
    const float arcR    = radius + juce::jmax(sf(4.0f), radius * 0.16f);

    const auto modCol = MuLookAndFeel::colour(MuLookAndFeel::indicatorModulationTint);

    // Static "this knob is modulated" ring. Follows the rotary's own sweep rather
    // than closing a full circle, so it doesn't cut across the dead zone.
    if (isModulated)
    {
        const float r = radius + ringOff;
        juce::Path ring;
        ring.addCentredArc(cx, cy, r, r, 0.0f, startAngle, endAngle, true);
        g.setColour(modCol.withAlpha(0.55f));
        g.strokePath(ring, juce::PathStrokeType(sf(1.2f), juce::PathStrokeType::curved,
                                                juce::PathStrokeType::rounded));
    }

    // Live arc tracking the modulated value — originates at the knob's current
    // set position and sweeps to the modulator's current position. Uses
    // `Slider::valueToProportionOfLength` so the base angle respects the
    // slider's skew (setSkewFactor / setSkewFactorFromMidPoint) and lines up
    // visually with the needle. Without this, a skewed knob (e.g. log cutoff)
    // sees the arc start at the LINEAR proportional position — which can be
    // far from the visible needle, so the arc draws "through" the needle
    // creating the illusion of an indicator on both sides.
    // The arc reads as an amount added to or subtracted from the set value, so it is
    // always anchored at the set position and the far end carries a tip marking the
    // modulated position. Stroking alone can't convey that: the same pixels result
    // whichever way round the two angles are, leaving add and subtract identical.
    if (! std::isnan(modulatedNorm))
    {
        const float setNorm = (float) slider.valueToProportionOfLength(slider.getValue());
        const float baseAngle = startAngle + setNorm        * (endAngle - startAngle);
        const float modAngle  = startAngle + modulatedNorm  * (endAngle - startAngle);

        juce::Path arc;
        arc.addCentredArc(cx, cy, arcR, arcR, 0.0f,
                          juce::jmin(baseAngle, modAngle), juce::jmax(baseAngle, modAngle), true);
        g.setColour(modCol.withAlpha(0.85f));
        g.strokePath(arc, juce::PathStrokeType(sf(1.5f), juce::PathStrokeType::curved,
                                                     juce::PathStrokeType::rounded));

        const float tipR = juce::jmax(sf(1.6f), radius * 0.06f);
        g.setColour(modCol);
        g.fillEllipse(cx + arcR * std::sin(modAngle) - tipR,
                      cy - arcR * std::cos(modAngle) - tipR, tipR * 2.0f, tipR * 2.0f);
    }

    // GR arc — orange arc sweeping from the max end (5 o'clock) backward
    // proportional to current gain reduction. 1.0 = 24 dB GR = full arc.
    if (meterIsLevel)
    {
        // Two thin rings: the level (green, outer) grows from the minimum end, the gain reduction (orange, inner) falls from
        // the maximum end, so the two read like the Compressor's meter and never hide each other.
        const float w = sf(1.5f);
        const auto stroke = juce::PathStrokeType(w, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
        if (grDisplay > 0.005f)
        {
            const float r = arcR + w * 0.75f;
            juce::Path levelArc;
            levelArc.addCentredArc(cx, cy, r, r, 0.0f, startAngle, startAngle + grDisplay * (endAngle - startAngle), true);
            g.setColour(MuLookAndFeel::colour(MuLookAndFeel::vuMeterGreen).withAlpha(0.85f));
            g.strokePath(levelArc, stroke);
        }
        if (levelGRDisplay > 0.005f)
        {
            const float r = arcR - w * 0.75f;
            juce::Path grArc;
            grArc.addCentredArc(cx, cy, r, r, 0.0f, endAngle - levelGRDisplay * (endAngle - startAngle), endAngle, true);
            g.setColour(MuLookAndFeel::colour(MuLookAndFeel::indicatorGRTint).withAlpha(0.85f));
            g.strokePath(grArc, stroke);
        }
    }
    else if (grDisplay > 0.005f)
    {
        const float grArcStart = endAngle - grDisplay * (endAngle - startAngle);
        juce::Path grArc;
        grArc.addCentredArc(cx, cy, arcR, arcR, 0.0f,
                            grArcStart, endAngle, true);
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::indicatorGRTint).withAlpha(0.85f));
        g.strokePath(grArc, juce::PathStrokeType(sf(2.5f), juce::PathStrokeType::curved,
                                                       juce::PathStrokeType::rounded));
    }

    // Parameter lock: the red LED in the centre, and the ghost line on the outside at the unlocked value.
    const auto lockCol = MuLookAndFeel::colour(MuLookAndFeel::indicatorLockTint);
    if (lockLed)
    {
        const float r = juce::jmax(sf(2.0f), radius * 0.1f);
        g.setColour(lockCol.withAlpha(0.3f));
        g.fillEllipse(cx - r * 1.8f, cy - r * 1.8f, r * 3.6f, r * 3.6f);
        g.setColour(lockCol);
        g.fillEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);
    }
    if (! std::isnan(lockGhostNorm))
    {
        const float a = startAngle + lockGhostNorm * (endAngle - startAngle);
        const float r0 = radius + ringOff * 0.5f, r1 = arcR + juce::jmax(sf(2.0f), radius * 0.08f);
        g.setColour(lockCol.withAlpha(0.9f));
        g.drawLine(cx + r0 * std::sin(a), cy - r0 * std::cos(a), cx + r1 * std::sin(a), cy - r1 * std::cos(a), sf(1.6f));
    }
}
