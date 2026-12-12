#include "VoiceBand.h"
#include "UI/Components/RowLayout.h"

void VoiceBand::setSections(juce::Component& pitch, juce::Component& filter, juce::Component& amp,
                            juce::Component& effects, std::array<juce::Component*, kSendCols> sends)
{
    pitchSec = &pitch; filterSec = &filter; ampSec = &amp; effectsSec = &effects;
    sendKnobs = sends;
    for (auto* c : { pitchSec, filterSec, ampSec, effectsSec })
        addAndMakeVisible(c);
    // The sends sit in the Effects box's top row, added after it so they're on top of it;
    // the insert dropdown takes the space to their left.
    bool anySend = false;
    for (auto* k : sendKnobs)
        if (k != nullptr) { addAndMakeVisible(k); anySend = true; }
    if (auto* insert = dynamic_cast<InsertSubsection*>(effectsSec))
    {
        if (anySend) insert->setAlgoWidth(kSendsX);
        else         insert->setAlgoColumns(4);   // no sends: the dropdown spans the four knob columns
    }
    resized();
}

void VoiceBand::resized()
{
    if (pitchSec == nullptr) return;
    using mu_ui::s;
    constexpr int labelH = LF::kVoiceLabelH;
    constexpr int subH   = LF::kVoiceSubH;

    // The four boxes share any width beyond their natural sizes (a stretched window); at the
    // standard width the spare is zero and they sit at kPitchX / kFilterX / kAmpX / kEffectsX.
    const juce::Rectangle<int> row { s(kLeftGap), s(labelH),
                                     juce::jmax(0, getWidth() - s(kLeftGap) - s(kRightGap)), s(subH) };
    const auto shared = mu_ui::shareRowWidth(row, { s(kPitchW), s(kFilterW), s(kAmpW), s(kEffectsW) }, s(LF::kVoiceDivW));
    std::copy(shared.begin(), shared.end(), boxes.begin());

    // Each section keeps its natural width, centred in its box.
    pitchSec  ->setBounds(mu_ui::centreBlock(boxes[0], s(kPitchW)));
    filterSec ->setBounds(mu_ui::centreBlock(boxes[1], s(kFilterW)));
    ampSec    ->setBounds(mu_ui::centreBlock(boxes[2], s(kAmpW)));
    effectsSec->setBounds(mu_ui::centreBlock(boxes[3], s(kEffectsW)));

    // FX sends: right-aligned in the Effects section's top row, moving with it.
    const int effectsX = effectsSec->getX();
    int col = 0;
    for (auto* k : sendKnobs)
    {
        if (k != nullptr)
            k->setBounds(effectsX + s(kSendsX + col * kSendColW), s(labelH), s(kSendColW), s(LF::kKnobSize2H));
        ++col;
    }
}

void VoiceBand::paint(juce::Graphics& g)
{
    using mu_ui::s;
    constexpr int labelH = LF::kVoiceLabelH;
    const int h = getHeight();

    if (LF::isMetal(*this))
    {
        // Metal: each section in its own raised box, its name plate just above it.
        if (pitchSec != nullptr)
            LF::drawSections(g, *this, { { boxes[0], titlePrefix + "PITCH" }, { boxes[1], titlePrefix + "FILTER" },
                                         { boxes[2], titlePrefix + "AMP" },   { boxes[3], titlePrefix + "EFFECTS" } },
                             LF::appAccent(*this));
        return;
    }

    // Flat: thin dividers between the sections, a name plate centred over each.
    g.setColour(LF::colour(LF::segmentInactiveBorder));
    const float inset = mu_ui::sf(7.0f);
    for (int i = 1; i < 4; ++i)
    {
        const float dx = (float) (boxes[(size_t) i].getX() - s(LF::kVoiceDivW) / 2);
        g.drawLine(dx, inset, dx, (float) h - inset, 0.5f);
    }
    const juce::String names[] { "PITCH", "FILTER", "AMP", "EFFECTS" };
    for (int i = 0; i < 4; ++i)
    {
        const auto& b = boxes[(size_t) i];
        LF::drawCentredNamePlate(g, { (float) b.getX(), 0.0f, (float) b.getWidth(), (float) s(labelH) }, titlePrefix + names[i]);
    }
}

void VoiceBandSection::place(juce::Component& c, int row, int col, int span, bool dropdown)
{
    cells.push_back({ &c, row, col, span, dropdown });
    addAndMakeVisible(c);
    resized();
}

void VoiceBandSection::resized()
{
    using mu_ui::s;
    constexpr int rowH = MuLookAndFeel::kKnobSize2H;
    constexpr int row2 = rowH + MuLookAndFeel::kVoiceGap;
    constexpr int dg   = MuLookAndFeel::kDropdownEdgeGap;

    // Place each control in its cell: knobs fill the cell, dropdowns sit centred at half height.
    for (const auto& c : cells)
    {
        const int x = c.col * colWidth, y = c.row == 0 ? 0 : row2, w = c.span * colWidth;
        if (c.dropdown)
            c.comp->setBounds(s(x + dg), s(y + rowH / 4), s(w - 2 * dg), s(rowH / 2));
        else
            c.comp->setBounds(s(x), s(y), s(w), s(rowH));
    }
}
