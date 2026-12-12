#include "ArpContent.h"
#include "UI/Components/RowLayout.h"

#include <limits>

namespace mu_toni
{

ArpContent::ArpContent(ProcessorBase& base, ArpHost& h)
    : host(h), apvts(h.getArpParameters()), insertSub(base, kLayerParamLetter)
{
    addSourceControls();
    addVoiceControls();
    addArpControls();
    buildVoiceBand();

    setLayer(0);
    startTimerHz(mu_ui::kUiRefreshHz);
}

// The source section: Osc 1 / Osc 2 wavetables, X-Mod and the Mix levels.
void ArpContent::addSourceControls()
{
    using LF = MuLookAndFeel;

    // ── Oscillators, X-Mod + Mix (mu-toni source section, boxed) ─────────
    addCombo(G_OSC1, "o1_wt",  waveItems());
    addKnob (G_OSC1, "o1o",    "Oct",  LF::knobEuclidean);
    addKnob (G_OSC1, "o1f",    "Fine", LF::knobEuclidean);
    addKnob (G_OSC1, "o1_pos", "Pos",  LF::knobEuclidean);
    addCombo(G_OSC2, "o2_wt",  waveItems());
    addKnob (G_OSC2, "o2o",    "Oct",  LF::knobEuclidean);
    addKnob (G_OSC2, "o2s",    "Semi", LF::knobEuclidean);
    addKnob (G_OSC2, "o2f",    "Fine", LF::knobEuclidean);
    addKnob (G_OSC2, "o2_pos", "Pos",  LF::knobEuclidean);
    // Cross-mod (Osc 2 → Osc 1): Lane A mode + Index, Sync, Feedback; Lane B mode + Depth, SSB shift.
    addCombo (G_XMOD, "xmod_phaseMode", mu_ui::choiceNames(apvts, layerParamId(0, "xmod_phaseMode")));
    addCombo (G_XMOD, "xmod_ampMode",   mu_ui::choiceNames(apvts, layerParamId(0, "xmod_ampMode")));
    addToggle(G_XMOD, "sync",           "Sync");
    addToggle(G_XMOD, "xmod_fdbk",      "Fdbk");
    addKnob  (G_XMOD, "xmod_index", "Index", LF::knobEuclidean);
    addKnob  (G_XMOD, "xmod_depth", "Depth", LF::knobEuclidean);
    addKnob  (G_XMOD, "xmod_ssb",   "Shift", LF::knobEuclidean);
    addCombo(G_MIX, "ntype", { "White", "Pink" });
    addKnob (G_MIX, "o1l",   "Osc 1", LF::knobLevel);
    addKnob (G_MIX, "o2l",   "Osc 2", LF::knobLevel);
    addKnob (G_MIX, "noise", "Noise", LF::knobLevel);
}

// The voice controls: pitch, filter and amp (its sends bind to the ch{N}_ mixer params).
void ArpContent::addVoiceControls()
{
    using LF = MuLookAndFeel;

    // ── Pitch (target + envelope) ────────────────────────────────────────
    addCombo(G_PITCH, "ptgt", { "Osc 1+2", "Osc 2" });
    addKnob (G_PITCH, "peA", "A", LF::knobModulation);
    addKnob (G_PITCH, "peD", "D", LF::knobModulation);
    addKnob (G_PITCH, "peS", "S",  LF::knobModulation);
    addKnob (G_PITCH, "peR", "R", LF::knobModulation);
    addKnob (G_PITCH, "peDep", "Depth", LF::knobModulation);

    // ── Filter (type + drive/cutoff/reso/lowcut, envelope) ───────────────
    addCombo(G_FILTER, "ft", filterItems());
    addKnob (G_FILTER, "drv",   "Drive",   LF::knobPostPad);
    addKnob (G_FILTER, "cut",   "Cutoff",  LF::knobPostPad);
    addKnob (G_FILTER, "res",   "Reso",    LF::knobPostPad);
    addKnob (G_FILTER, "locut", "Low Cut", LF::knobPostPad);
    addKnob (G_FILTER, "feA", "A", LF::knobPostPad);
    addKnob (G_FILTER, "feD", "D", LF::knobPostPad);
    addKnob (G_FILTER, "feS", "S",  LF::knobPostPad);
    addKnob (G_FILTER, "feR", "R", LF::knobPostPad);
    addKnob (G_FILTER, "feDep", "Depth", LF::knobPostPad);

    // ── Amp (level + FX sends, envelope). Sends bind to ch{N}_ params. ───
    addKnob(G_AMP, "aeL",     "Level", LF::knobLevel);
    addKnob(G_AMP, "sendEff", "Eff",   LF::knobFxSend, "ch");
    addKnob(G_AMP, "sendDly", "Dly",   LF::knobFxSend, "ch");
    addKnob(G_AMP, "sendRev", "Rev",   LF::knobFxSend, "ch");
    addKnob(G_AMP, "aeA", "A", LF::knobLevel);
    addKnob(G_AMP, "aeD", "D", LF::knobLevel);
    addKnob(G_AMP, "aeS", "S",  LF::knobLevel);
    addKnob(G_AMP, "aeR", "R", LF::knobLevel);
}

// The Appergater (arpeggiator) controls.
void ArpContent::addArpControls()
{
    using LF = MuLookAndFeel;

    // ── Appergater (arpeggiator, boxed) ──────────────────────────────────
    addAndMakeVisible(keyScale);   // replaces the Scale dropdown and the Root knob; reports Key / Scale to the status bar itself
    addCombo (G_ARP, "chord", chordItems(),       "Chord");
    addCombo (G_ARP, "rate",  rateItems(),        "Rate");
    addCombo (G_ARP, "trig",  { "Loop", "MIDI" }, "Trigger");
    addToggle(G_ARP, "leg",   "Legato");
    addToggle(G_ARP, "snap",  "Snap");
    addKnob  (G_ARP, "roct",  "Octave",    LF::knobEuclidean);
    addKnob  (G_ARP, "inv",   "Inversion", LF::knobEuclidean);
    addKnob  (G_ARP, "octs",  "Octaves",   LF::knobEuclidean);
    addKnob  (G_ARP, "dir",   "Direction", LF::knobEuclidean);
    addKnob  (G_ARP, "gate",  "Gate",      LF::knobEuclidean);
    addKnob  (G_ARP, "porta", "Glide",     LF::knobEuclidean);
    addKnob  (G_ARP, "acc",    "Accent",   LF::knobEuclidean);
    addKnob  (G_ARP, "accLen", "Steps", LF::knobEuclidean);

    // The step pattern: the shared step editor in its three-level cell mode (Off / On / Accented), one
    // cell per step, written into the layer's stepMask and accPat bits.
    accentSteps.setLevelCells(3);
    accentSteps.setTooltip("Click: Off, On, Accented. Drag to paint. Shift+click goes back.");
    accentSteps.onStepChanged = [this](int step, float value) { setStepLevel(step, accentSteps.levelOfValue(value)); };
    accentSteps.onCellStatus = [this](int cell, int level)
    {
        static const char* const names[] = { "Off", "On", "Accented" };
        if (onStatusUpdate) onStatusUpdate("Step " + juce::String(cell + 1), names[juce::jlimit(0, 2, level)]);
    };
    addAndMakeVisible(accentSteps);
}

// Set step `step` of the current layer's pattern: Off = mask bit clear, On = mask set + accent clear,
// Accented = both set (an Off step never keeps an accent bit).
void ArpContent::setStepLevel(int step, int level)
{
    if (step < 0 || step >= ArpAccent::kMaxSteps) return;
    auto writeBit = [&](const char* suffix, bool on)
    {
        auto* p = apvts.getParameter(layerParamId(currentLayer, suffix));
        if (p == nullptr) return;
        const int was = (int) p->convertFrom0to1(p->getValue());
        const int now = on ? (was | (1 << step)) : (was & ~(1 << step));
        if (now == was) return;
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1((float) now));
        p->endChangeGesture();
    };
    writeBit("stepMask", level >= 1);
    writeBit("accPat",   level >= 2);
}

// Show the current layer's accent pattern (only when it changed) and where the arp is in it.
void ArpContent::refreshAccentSteps()
{
    // Look the layer's parameters up once per layer, not every tick.
    if (accentParamsLayer != currentLayer)
    {
        const juce::String pre = layerParamPrefix(currentLayer);
        accLenParam  = apvts.getRawParameterValue(pre + "accLen");
        accPatParam  = apvts.getRawParameterValue(pre + "accPat");
        stepMaskParam = apvts.getRawParameterValue(pre + "stepMask");
        arpRateParam = apvts.getRawParameterValue(pre + "rate");
        accentParamsLayer = currentLayer;
    }
    auto value = [](const std::atomic<float>* a) { return a != nullptr ? a->load() : 0.0f; };
    const int len = juce::jlimit(1, ArpAccent::kMaxSteps, (int) value(accLenParam));
    const int pat  = (int) value(accPatParam);
    const int mask = (int) value(stepMaskParam);
    if (len != shownAccentLen || pat != shownAccentPat || mask != shownStepMask)
    {
        shownAccentLen = len;
        shownAccentPat = pat;
        shownStepMask  = mask;
        // Off = 0, On = 50, Accented = 100; an Off step never shows its accent bit.
        std::vector<float> cells((size_t) len);
        for (int i = 0; i < len; ++i)
            cells[(size_t) i] = ((mask >> i) & 1) == 0 ? 0.0f : (((pat >> i) & 1) != 0 ? 100.0f : 50.0f);
        accentSteps.setSteps(cells);
    }
    // Loop mode: the arp's step follows the beat, so its place in the pattern does too.
    const long long step = (long long) std::floor(host.getArpTransportBeat() / rateBeats((int) value(arpRateParam)));
    accentSteps.setPlayheadPhase((float) (((step % len) + len) % len) / (float) len);
    accentSteps.setBarColour(layerColour());
}

// The shared voice band (mu-Clid's layout), its sections built from the controls above.
void ArpContent::buildVoiceBand()
{
    // ── Voice band: mu-Clid's layout, the sections built from the controls above ──
    // Pitch: target over two columns, Depth above R; A / D / S / R below.
    pitchBox.place(*findCombo("ptgt"), 0, 0, 2, true);
    pitchBox.place(*findKnob("peDep"), 0, 3);
    // Filter: type over two columns, then Drive / Cutoff / Reso / Low Cut; A / D / S / R / Depth below.
    filterBox.place(*findCombo("ft"), 0, 0, 2, true);
    // Amp: Level over A / D / S / R; the FX sends sit in the Effects box.
    ampBox.place(*findKnob("aeL"), 0, 0);
    {
        const char* const pitchEnv[]  = { "peA", "peD", "peS", "peR" };
        const char* const filterRow[] = { "drv", "cut", "res", "locut" };
        const char* const filterEnv[] = { "feA", "feD", "feS", "feR", "feDep" };
        const char* const ampEnv[]    = { "aeA", "aeD", "aeS", "aeR" };
        for (int i = 0; i < 4; ++i) pitchBox .place(*findKnob(pitchEnv[i]),  1, i);
        for (int i = 0; i < 4; ++i) filterBox.place(*findKnob(filterRow[i]), 0, i + 2);
        for (int i = 0; i < 5; ++i) filterBox.place(*findKnob(filterEnv[i]), 1, i);
        for (int i = 0; i < 4; ++i) ampBox   .place(*findKnob(ampEnv[i]),    1, i);
    }
    voiceBand.setSections(pitchBox, filterBox, ampBox, insertSub,
                          { findKnob("sendEff"), findKnob("sendDly"), findKnob("sendRev") });
    addAndMakeVisible(voiceBand);
    insertSub.getInsertGR = [this] { return host.getArpInsertGainReduction(currentLayer); };
    insertSub.onInsertAlgorithmChanged = [this](int algo) { if (onInsertAlgorithmChanged) onInsertAlgorithmChanged(algo); };
    insertSub.onStatusUpdate = [this](const juce::String& n, const juce::String& val)
    { if (onStatusUpdate) onStatusUpdate(n, val); };
}

void ArpContent::setLayer(int idx)
{
    currentLayer = juce::jmax(0, idx);

    // Drop every old binding first: a new attachment sets its control to the new layer's value,
    // and a still-live old one would write that value back into the previous layer.
    for (auto& k : knobs)   k.att.reset();
    for (auto& c : combos)  c.att.reset();
    for (auto& t : toggles) t.att.reset();

    for (auto& k : knobs)
        k.att = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
            apvts, layerParamId(k.prefix, currentLayer, k.suffix), k.comp->getSlider());
    for (auto& c : combos)
        c.att = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
            apvts, layerParamId(currentLayer, c.suffix), c.comp->getComboBox());
    for (auto& t : toggles)
        t.att = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
            apvts, layerParamId(currentLayer, t.suffix), *t.comp);

    keyScaleAtt.reset();
    keyScaleAtt = std::make_unique<mu_ui::KeyScaleAttachment>(apvts, layerParamId(currentLayer, "root"),
                                                              layerParamId(currentLayer, "scale"), keyScale);

    bindModulationArcs();
    insertSub.setChannel(currentLayer);
    shownAccentLen = shownAccentPat = shownStepMask = -1;   // redraw the new layer's accent pattern
    refreshAccentSteps();
    repaint();
}

// Give every knob that has a row in the modulation target table its live modulation arc, driven
// by the current layer's matrix and the value the audio thread published for that target.
void ArpContent::bindModulationArcs()
{
    static const float kNaN = std::numeric_limits<float>::quiet_NaN();
    const auto* matrix = &host.getArp(currentLayer).modulationMatrix;
    const int layer = currentLayer;

    for (auto& k : knobs)
    {
        // Only the layer's own a{N}_ parameters are targets (the FX sends are mixer params).
        const int dest = (k.prefix == kLayerParamLetter) ? mu_mod::indexOfParam(kModDestTable, k.suffix.toStdString()) : -1;
        if (dest < 0) { k.comp->clearModBinding(); continue; }

        k.comp->bindModulation(kModDestTable[dest].id, matrix,
            [this, layer, dest]() -> float { return host.isArpTransportPlaying() ? host.getModLive(layer, dest) : kNaN; });
    }
}

void ArpContent::paintOverChildren(juce::Graphics& g)
{
    if (! MuLookAndFeel::hasScrews(*this)) return;
    for (auto r : { srcR, voicePanelR, arpPanelR })
        MuLookAndFeel::drawPanelScrews(g, r.reduced(2).toFloat());
}

// The band's three panels, each a metal panel with its sections in raised boxes under name plates.
void ArpContent::paint(juce::Graphics& g)
{
    const auto accent = MuLookAndFeel::appAccent(*this);
    for (auto r : { srcR, voicePanelR, arpPanelR })
        MuLookAndFeel::drawAccentPanel(g, r.reduced(2).toFloat(), accent);
    // (the voice band draws its own section boxes)
    MuLookAndFeel::drawSections(g, *this, { { oscR[0], "OSCILLATOR 1" }, { oscR[1], "OSCILLATOR 2" },
                                            { oscR[2], "X-MOD" }, { oscR[3], "MIX" },
                                            { arpR, "APPERGATER" } }, accent);

    // Dropdown captions: engraved into the metal, or plain text in the flat look.
    g.setFont(MuLookAndFeel::uiFont(mu_ui::sf(11.0f)));
    if (MuLookAndFeel::isMetal(*this))
        MuLookAndFeel::drawEngravedText(g, "Key", keyCaptionR, juce::Justification::centredLeft, MuLookAndFeel::colour(MuLookAndFeel::labelText));
    else
    {
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::labelText));
        g.drawText("Key", keyCaptionR, juce::Justification::centredLeft);
    }
    for (auto& c : combos)
        if (c.caption.isNotEmpty())
        {
            if (MuLookAndFeel::isMetal(*this))
                MuLookAndFeel::drawEngravedText(g, c.caption, c.captionR, juce::Justification::centredLeft,
                                                MuLookAndFeel::colour(MuLookAndFeel::labelText));
            else
            {
                g.setColour(MuLookAndFeel::colour(MuLookAndFeel::labelText));
                g.drawText(c.caption, c.captionR, juce::Justification::centredLeft);
            }
        }
}

// Source (Osc 1 / Osc 2 / X-Mod / Mix) and voice band at their natural heights; the Appergater
// panel is the flex panel and takes the rest of the band, so the band is always fully tiled.
void ArpContent::resized()
{
    using LF = MuLookAndFeel;
    using mu_ui::s;
    const int w = getWidth(), h = getHeight();
    const int padX   = s(LF::kScrewedPanelInset);   // content in from a panel's sides
    const int padY   = s(LF::kChannelInset);        //   … and from its top / bottom
    const int plateH = s(LF::kSectionPlateH);       // name plate band above each box
    const int boxGap = s(LF::kVoiceDivW);

    // Source and Appergater boxes: a dropdown row over a Size-2 knob row.
    const int boxH = s(2 * kBoxPad + LF::kDropdownH + LF::kVoiceGap + LF::kKnobSize2H + kLabelGap);

    // Source: Osc 1 | Osc 2 | X-Mod | Mix, each sized to its controls.
    srcR = { 0, 0, w, padY + plateH + boxH + padY };
    layoutSourceRow({ padX, srcR.getY() + padY + plateH, w - 2 * padX, boxH }, boxGap);

    // Voice band (the shared mu-Clid band, inside the standard channel inset as in mu-Clid).
    voicePanelR = { 0, srcR.getBottom(), w, padY + s(VoiceBand::kHeight) + padY };
    voiceR      = voicePanelR.reduced(s(LF::kChannelInset));
    voiceBand.setBounds(voiceR);

    // Appergater: one box filling the remaining height.
    arpPanelR = { 0, voicePanelR.getBottom(), w, juce::jmax(0, h - voicePanelR.getBottom()) };
    arpR      = { padX, arpPanelR.getY() + padY + plateH, w - 2 * padX,
                  juce::jmax(boxH, arpPanelR.getHeight() - 2 * padY - plateH) };

    for (int i = 0; i < 4; ++i) layoutBox(kSourceGroups[i], oscR[(size_t) i]);
    layoutBox(G_ARP, arpR);
}

// Unscaled width a boxed section's controls need: its top row (dropdowns + toggles) or its
// knob row, whichever is wider (the widths layoutBox uses).
int ArpContent::sourceContentW(int group) const
{
    int top = 0, row = 0;
    for (auto& c : combos)  if (c.group == group) top += (c.caption.isNotEmpty() ? MuLookAndFeel::kDropdownCaptionW + MuLookAndFeel::kSpaceL : 0) + kBoxComboW + kBoxGap;
    for (auto& t : toggles) if (t.group == group) top += kBoxToggleW + kBoxGap;
    for (auto& k : knobs)   if (k.group == group) row += MuLookAndFeel::kKnobSize2W + MuLookAndFeel::kVoiceGap;
    return juce::jmax(top, row);
}

// The source row: Osc 1 | Osc 2 | X-Mod | Mix, each as wide as its controls need plus an
// equal share of what's left.
void ArpContent::layoutSourceRow(juce::Rectangle<int> row, int gap)
{
    using mu_ui::s;
    const int pad = MuLookAndFeel::kSubPanelScrewClear;
    std::vector<int> need;
    for (int i = 0; i < 4; ++i) need.push_back(s(sourceContentW(kSourceGroups[i]) + 2 * pad));
    const auto boxes = mu_ui::shareRowWidth(row, need, gap);
    for (int i = 0; i < 4; ++i) oscR[(size_t) i] = boxes[(size_t) i];
}

juce::Colour ArpContent::layerColour() const
{
    return MuLookAndFeel::layerPalette[(size_t) (host.getArpColourIndex(currentLayer)
                                                   % MuLookAndFeel::kLayerPaletteSize)];
}

// Boxed section (Osc 1/2/Mix, Appergater): dropdowns/toggles on top, Size-2 knobs flow.
void ArpContent::layoutBox(int group, juce::Rectangle<int> rect)
{
    using LF = MuLookAndFeel;
    using mu_ui::s;
    // The title sits on a plate above the box and content keeps clear of the box's corner screws.
    auto inner = rect.reduced(s(LF::kSubPanelScrewClear), s(kBoxPad));
    inner.removeFromBottom(s(kLabelGap));   // keep control labels off the panel border
    // A source box wider than its controls (a stretched window) centres them; the Appergater's pattern takes its spare.
    if (group != G_ARP)
        inner = mu_ui::centreBlock(inner, juce::jmin(inner.getWidth(), s(sourceContentW(group))));

    int nCombos = 0, nToggles = 0, nKnobs = 0;
    for (auto& c : combos)  if (c.group == group) ++nCombos;
    for (auto& t : toggles) if (t.group == group) ++nToggles;
    for (auto& k : knobs)   if (k.group == group) ++nKnobs;
    if (nCombos + nToggles > 0)
    {
        const bool hasKey = (group == G_ARP);
        // A lone selector (e.g. the wavetable) stretches to the knob row so its name fits.
        const int comboW = (nCombos == 1 && nToggles == 0)
                         ? juce::jmax(kBoxComboW, nKnobs * (LF::kKnobSize2W + LF::kVoiceGap) - LF::kVoiceGap)
                         : kBoxComboW;
        auto top = inner.removeFromTop(s(LF::kDropdownH));
        if (hasKey)
        {
            // The key + scale selector leads the row, its engraved "Key" caption to its left.
            keyCaptionR = top.removeFromLeft(s(LF::kDropdownCaptionW));
            top.removeFromLeft(s(LF::kSpaceXS));
            keyScale.setBounds(top.removeFromLeft(s(mu_ui::KeyScaleSelector::closedWidth())));
            top.removeFromLeft(s(kBoxGap + LF::kSpaceL));
        }
        for (auto& c : combos)
            if (c.group == group)
            {
                if (c.caption.isNotEmpty()) c.captionR = top.removeFromLeft(s(LF::kDropdownCaptionW));
                c.comp->setBounds(top.removeFromLeft(s(comboW)).reduced(1));
                top.removeFromLeft(s(kBoxGap + (c.caption.isNotEmpty() ? LF::kSpaceL : 0)));   // wider gap after a captioned pair so each caption reads with its own dropdown
            }
        for (auto& t : toggles)
            if (t.group == group) { t.comp->setBounds(top.removeFromLeft(s(kBoxToggleW)).reduced(1)); top.removeFromLeft(s(kBoxGap)); }
        inner.removeFromTop(s(4));
    }

    const int kW = s(LF::kKnobSize2W), kH = s(LF::kKnobSize2H), gap = s(LF::kVoiceGap);
    int x = inner.getX(), y = inner.getY();
    for (auto& k : knobs)
        if (k.group == group)
        {
            if (x + kW > inner.getRight()) { x = inner.getX(); y += kH + gap; }
            k.comp->setBounds(x, y, kW, kH);
            x += kW + gap;
        }

    // The Appergater's accent pattern takes the rest of its knob row.
    if (group == G_ARP)
        accentSteps.setBounds(x + gap, y, juce::jmax(0, inner.getRight() - x - gap),
                              juce::jmax(kH - s(kLabelGap), inner.getBottom() - y));   // uses the flex height
}

void ArpContent::addCombo(int group, const char* suffix, const juce::StringArray& items, const char* caption)
{
    ComboDef d;
    d.comp = std::make_unique<DropdownSelect>();
    d.suffix = suffix; d.group = group; d.caption = caption;
    // The status bar names the selector (a pick reports to the editor, see StatusSink.h): its caption, else the row's own name.
    static const std::pair<const char*, const char*> names[] = {
        { "o1_wt", "Osc 1 Wavetable" }, { "o2_wt", "Osc 2 Wavetable" }, { "xmod_phaseMode", "X-Mod Phase Mode" },
        { "xmod_ampMode", "X-Mod Amp Mode" }, { "ntype", "Noise Type" }, { "ptgt", "Pitch Env Target" }, { "ft", "Filter Type" } };
    d.comp->setStatusName(caption != nullptr && caption[0] != '\0' ? juce::String(caption) : juce::String(suffix));
    for (const auto& n : names)
        if (juce::String(suffix) == n.first) d.comp->setStatusName(n.second);
    for (int i = 0; i < items.size(); ++i) d.comp->addItem(items[i], i + 1);
    addAndMakeVisible(*d.comp);
    combos.push_back(std::move(d));
}

void ArpContent::addToggle(int group, const char* suffix, const juce::String& label)
{
    ToggleDef d;
    d.comp = std::make_unique<juce::ToggleButton>(label);
    d.suffix = suffix; d.group = group;
    addAndMakeVisible(*d.comp);
    toggles.push_back(std::move(d));
}

void ArpContent::timerCallback()
{
    refreshAccentSteps();
}

} // namespace mu_toni
