#include "Audio/SpinLock.h"   // mu-core: spin lock helpers
#include "ModMatrixPanel.h"
#include <thread>

// spin-lock helpers around any ModulationMatrix mutation. Mirrors the pattern
// used by ModulatorEditor::lockMod/unlockMod — without this, addAssignment /
// removeAssignment / setDepth race with the audio thread iterating the
// assignments vector inside ModulationMatrix::process().
namespace
{
    // Returns true if the lock was acquired. Capped at 1000 iterations to avoid
    // stalling the message thread for a full audio block on contention — matches
    // the GatingDesigner::withLock and GatePattern::copyDataFrom patterns.
    // Callers MUST check the return value: only call unlockMods on true return.
    [[nodiscard]] inline bool lockMods(Layer& s)
    {
        if (mu_core::spinLockFor(s.modLock, 1000))
            return true;
        jassertfalse; // could not acquire — caller must skip mutation
        return false;
    }
    inline void unlockMods(Layer& s) noexcept
    {
        mu_core::spinUnlock(s.modLock);
    }
}

//==============================================================================
ModMatrixPanel::MatrixRow::MatrixRow(const ModulationAssignment& a, int csIndex,
                                      int driveChar, const ModDestProvider* provider, bool steppedMode)
    : assignId(a.id)
{
    sourceLabel.setText("Mod " + juce::String::charToString('A' + csIndex), juce::dontSendNotification);
    sourceLabel.setColour(juce::Label::textColourId,
                          MuLookAndFeel::colour(MuLookAndFeel::mutedText));
    sourceLabel.setFont(MuLookAndFeel::uiFont(10.0f));

    if (provider && provider->populate)
        provider->populate(destCombo, driveChar, steppedMode);
    if (provider && provider->findDropdownId)
    {
        const int ddId = provider->findDropdownId(a.destinationId);
        if (ddId > 0) destCombo.setSelectedId(ddId);
    }

    // shared BipolarSliderRow replaces inline depth + curve juce::Slider setup.
    bipolarPair.setDepth(a.depth, juce::dontSendNotification);
    bipolarPair.setCurve(a.curve, juce::dontSendNotification);
    bipolarPair.onDepthChange = [this](float v) { if (onDepthChange) onDepthChange(v); };
    bipolarPair.onCurveChange = [this](float v) { if (onCurveChange) onCurveChange(v); };

    destCombo.onChange = [this, provider](int id_)
    {
        if (!provider || !provider->resolveId || !onDestChange) return;
        const std::string dest = provider->resolveId(id_);
        if (!dest.empty()) onDestChange(dest);
    };
    removeBtn.onClick = [this] { if (onRemove) onRemove(); };

    addAndMakeVisible(sourceLabel);
    addAndMakeVisible(destCombo);
    addAndMakeVisible(bipolarPair);
    addAndMakeVisible(removeBtn);
}

void ModMatrixPanel::MatrixRow::resized()
{
    using mu_ui::s;
    const int w = getWidth(), h = getHeight();
    const int removeW = s(22), srcW = s(46);
    // The destination selector stops growing at a readable width; the amount slider and curve knob take the rest.
    const int minPairW = s(BipolarSliderRow::kDepthWidth) + s(2) + s(BipolarSliderRow::kCurveWidth);
    const int destW = juce::jmax(0, juce::jmin(s(MuLookAndFeel::kModDestMaxW), w - srcW - minPairW - removeW - s(8)));
    const int pairW = w - srcW - destW - removeW - s(8);
    sourceLabel.setBounds(0,                                          0, srcW,  h);
    destCombo  .setBounds(srcW + s(2),                                   0, destW, h);
    bipolarPair.setBounds(srcW + s(2) + destW + s(2),                       0, pairW, h);
    removeBtn  .setBounds(w - removeW, (h - s(18)) / 2, removeW, s(18));
}

//==============================================================================
ModMatrixPanel::ModMatrixPanel()
{
    addAndMakeVisible(addBtn);
    addAndMakeVisible(matPrevBtn);
    addAndMakeVisible(matNextBtn);
    matPageLabel.setJustificationType(juce::Justification::centred);
    matPageLabel.setFont(MuLookAndFeel::uiFont(10.0f));
    matPageLabel.setColour(juce::Label::textColourId,
                           MuLookAndFeel::colour(MuLookAndFeel::mutedText));
    addAndMakeVisible(matPageLabel);
    matPrevBtn.onClick = [this] { matPage = juce::jmax(0, matPage - 1); updateMatPager(); resized(); repaint(); };
    matNextBtn.onClick = [this] { matPage++; updateMatPager(); resized(); repaint(); };

    addBtn.onClick = [this]
    {
        if (!layer) return;
        juce::PopupMenu menu;
        for (int i = 0; i < Layer::MaxControlSequences; ++i)
            menu.addItem(i + 1, "Mod " + juce::String::charToString('A' + i));
        // SafePointer: the panel can be closed or its layer swapped while the menu is open.
        juce::Component::SafePointer<ModMatrixPanel> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options{}, [safe](int result)
        {
            auto* self = safe.getComponent();
            if (result < 1 || self == nullptr || self->layer == nullptr) return;
            auto& lyr = *self->layer;
            const int csIndex = result - 1;
            ModulationAssignment a;
            a.id            = "cs" + std::to_string(csIndex) + "_assign_" +
                              juce::Uuid().toString().toStdString();
            a.sourceId      = "cs" + std::to_string(csIndex) + "_output";
            a.destinationId = (self->destProvider && self->destProvider->resolveId)
                                  ? self->destProvider->resolveId(1)
                                  : std::string{};
            a.depth         = 0.0f;
            // A refused add (cap reached) just leaves the list unchanged; the rebuild below shows the true state.
            if (lockMods(lyr))
            {
                lyr.modulationMatrix.addAssignment(a);
                unlockMods(lyr);
            }
            self->rebuildRows();
            self->resized();
            self->repaint();
            if (self->onChange) self->onChange();
        });
    };
}

void ModMatrixPanel::setLayer(Layer* slot)
{
    layer = slot;
    rebuildRows();
    resized();
    repaint();
}

void ModMatrixPanel::setInsertAlgorithm(int driveChar)
{
    currentDriveChar = driveChar;
    rebuildRows();
    resized();
    repaint();
}

void ModMatrixPanel::setDestProvider(const ModDestProvider* p)
{
    destProvider = p;
    rebuildRows();
    resized();
    repaint();
}

void ModMatrixPanel::refresh()
{
    rebuildRows();
    resized();
    repaint();
}

static int csIndexFromSourceId(const std::string& sourceId)
{
    if (sourceId.size() >= 3 && sourceId[0] == 'c' && sourceId[1] == 's')
        return juce::jlimit(0, 7, (int)(sourceId[2] - '0'));
    return 0;
}

juce::Rectangle<int> ModMatrixPanel::contentArea() const
{
    using mu_ui::s;
    return metal ? getLocalBounds().reduced(s(kMetalMargin + kMetalPad)) : getLocalBounds();
}

int ModMatrixPanel::rowsPerPage() const
{
    const int avail = juce::jmax(0, contentArea().getHeight() - kHeaderH - kPagerH - kAddBtnH - 8);
    return juce::jmax(1, avail / (kRowH + 2));
}

void ModMatrixPanel::updateMatPager()
{
    const int total = (int)matrixRows.size();
    const int rpp   = rowsPerPage();
    const int pages = juce::jmax(1, (total + rpp - 1) / rpp);
    matPage = juce::jlimit(0, pages - 1, matPage);

    const bool multi = total > rpp;
    matPrevBtn .setVisible(multi);
    matNextBtn .setVisible(multi);
    matPageLabel.setVisible(total > 0);

    if (total == 0) return;

    if (multi)
    {
        matPrevBtn.setEnabled(matPage > 0);
        matNextBtn.setEnabled(matPage < pages - 1);
        matPageLabel.setText(juce::String(matPage + 1) + " / " + juce::String(pages),
                             juce::dontSendNotification);
    }
    else
    {
        matPageLabel.setText(juce::String(total) + (total == 1 ? " assignment" : " assignments"),
                             juce::dontSendNotification);
    }
}

void ModMatrixPanel::rebuildRows(bool keepPage)
{
    for (auto& row : matrixRows) removeChildComponent(row.get());
    matrixRows.clear();
    // A rebuild after an edit (a row removed or retargeted) stays on the page being worked on; updateMatPager clamps it.
    if (! keepPage) matPage = 0;
    if (!layer) return;

    // Snapshot under the layer's modulation lock: a state restore may rebuild the assignment list off this thread.
    // A busy lock (jassert in lockMods) leaves the rows empty until the next rebuild rather than iterating live data.
    std::vector<ModulationAssignment> snapshot;
    if (lockMods(*layer))
    {
        snapshot = layer->modulationMatrix.getAssignments();
        unlockMods(*layer);
    }

    for (const auto& a : snapshot)
    {
        const int csIndex = csIndexFromSourceId(a.sourceId);
        // A row's source modulator may be Stepped or Smooth; Smooth omits stepped-only dests.
        const auto& seqs = layer->controlSequences;
        const bool steppedMode = (csIndex >= 0 && csIndex < (int) seqs.size())
                                 ? (seqs[(size_t) csIndex].mode == ControlSequence::Mode::Stepped)
                                 : true;
        auto row = std::make_unique<MatrixRow>(a, csIndex, currentDriveChar, destProvider, steppedMode);
        addAndMakeVisible(*row);

        const std::string rowId    = a.id;

        row->onRemove = [this, rowId]
        {
            if (lockMods(*layer))
            {
                layer->modulationMatrix.removeAssignment(rowId);
                unlockMods(*layer);
            }
            if (onChange) onChange();
            juce::Component::SafePointer<ModMatrixPanel> safe(this);
            juce::MessageManager::callAsync([safe]
            {
                if (auto* p = safe.getComponent())
                    { p->rebuildRows(true); p->resized(); p->repaint(); }
            });
        };
        row->onDestChange = [this, rowId](const std::string& dest)
        {
            // On a refused retarget (cycle) the old routing stays, and the rebuild below resets the combo to it.
            if (lockMods(*layer))
            {
                layer->modulationMatrix.retargetAssignment(rowId, dest);
                unlockMods(*layer);
            }
            if (onChange) onChange();
            juce::Component::SafePointer<ModMatrixPanel> safe(this);
            juce::MessageManager::callAsync([safe]
            {
                if (auto* p = safe.getComponent())
                    { p->rebuildRows(true); p->resized(); p->repaint(); }
            });
        };
        row->onDepthChange = [this, rowId](float d)
        {
            // Skip onChange when the lock was not obtained, so nothing downstream sees a value the engine never got.
            if (lockMods(*layer))
            {
                layer->modulationMatrix.setDepth(rowId, d);
                unlockMods(*layer);
                if (onChange) onChange();
            }
        };
        row->onCurveChange = [this, rowId](float c)
        {
            if (lockMods(*layer))
            {
                layer->modulationMatrix.setCurve(rowId, c);
                unlockMods(*layer);
                if (onChange) onChange();
            }
        };

        row->destCombo.setLcdStyle(metal);
        matrixRows.push_back(std::move(row));
    }
    updateMatPager();
}

void ModMatrixPanel::resized()
{
    using mu_ui::s;
    const auto area = contentArea();
    const int ox  = area.getX(), oy = area.getY();
    const int w   = area.getWidth();
    const int h   = area.getHeight();
    const int rpp = rowsPerPage();
    const int headerH = s(kHeaderH);
    const int pagerH  = s(kPagerH);
    const int rowH    = s(kRowH);
    const int addBtnH = s(kAddBtnH);

    // Pager row sits just below the header
    const int pagerY = oy + headerH;
    const int btnW   = s(20);
    const int labelW = s(120);
    matPrevBtn .setBounds(ox + w - btnW * 2 - s(4), pagerY, btnW, pagerH);
    matNextBtn .setBounds(ox + w - btnW,            pagerY, btnW, pagerH);
    matPageLabel.setBounds(ox + w - labelW,         pagerY, labelW - btnW * 2 - s(6), pagerH);

    // Rows: show only current page
    const int rowsStart = oy + headerH + pagerH + s(2);
    const int startIndex  = matPage * rpp;
    int y = rowsStart;
    for (int i = 0; i < (int)matrixRows.size(); ++i)
    {
        const bool vis = (i >= startIndex && i < startIndex + rpp);
        matrixRows[i]->setVisible(vis);
        if (vis) { matrixRows[i]->setBounds(ox, y, w, rowH); y += rowH + s(2); }
    }

    // Empty-state hint text lands at rowsStart + 8, add button at bottom
    // Metal: a normal-width button, centred; flat: the full-width dashed strip.
    const int addW = metal ? juce::jmin(w, s(MuLookAndFeel::kAddButtonW)) : w;
    addBtn.setBounds(ox + (w - addW) / 2, oy + h - addBtnH, addW, addBtnH);
}

void ModMatrixPanel::paint(juce::Graphics& g)
{
    using mu_ui::s;
    using mu_ui::sf;
    if (metal)
    {
        const auto box = getLocalBounds().toFloat().reduced(sf((float) kMetalMargin));
        MuLookAndFeel::drawRaisedSubPanelShadow(g, box);
        MuLookAndFeel::drawRaisedSubPanel(g, box, MuLookAndFeel::appAccent(*this));
        if (MuLookAndFeel::hasScrews(*this))
            MuLookAndFeel::drawSubPanelScrews(g, box);
    }
    else
    {
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::panelBackground));
        g.fillAll();
    }

    const auto area   = contentArea();
    const int ox = area.getX(), oy = area.getY(), w = area.getWidth();
    const int headerH = s(kHeaderH);
    const int pagerH  = s(kPagerH);

    g.setColour(MuLookAndFeel::colour(MuLookAndFeel::mutedText));
    g.setFont(MuLookAndFeel::uiFont(sf(10.0f)));
    g.drawText("SOURCE",      ox,         oy, s(46),  headerH, juce::Justification::centredLeft, false);
    g.drawText("DESTINATION", ox + s(48), oy, s(200), headerH, juce::Justification::centredLeft, false);
    g.drawText("DEPTH",       ox + w - s(22) - s(120) - s(4), oy, s(120),
               headerH, juce::Justification::centredLeft, false);

    if (matrixRows.empty())
    {
        g.setFont(MuLookAndFeel::uiFont(sf(11.0f)));
        // rowsStart = headerH + pagerH + 2; draw hint below that with enough clearance
        g.drawText(juce::String::fromUTF8("No assignments \xe2\x80\x94 use the Mod tabs or Add Assignment below"),
                   ox, oy + headerH + pagerH + s(8), w, s(20),
                   juce::Justification::centred, false);
    }
}
