#include "MixerOverlay.h"
#include "Components/RowLayout.h"
#include "Audio/FX/Slots/FXAlgorithmDef.h"
#include "Audio/FX/Slots/EffectSlot.h"

// Precomputed param IDs for the 5 effect-slot params. Avoids the per-iteration
// `kEffParamIds[i]` String allocation in the snapshot/restore loops
// that fire whenever the effect algorithm is switched.
static const juce::String kEffParamIds[5] = {
    "eff_p0", "eff_p1", "eff_p2", "eff_p3", "eff_p4"
};

// The sync denominators the Delay / Echo `*_syncDenom` choice indexes: 0..3 → 1/32 .. 1/4.
static constexpr int kSyncDenoms[] = { 32, 16, 8, 4 };

// Reverb row knob id → its APVTS parameter (matching ranges, so values pass straight through).
static const std::pair<const char*, const char*> kRevParamMap[] = {
    { "size",      "rev_size" },
    { "decay",     "rev_decay" },
    { "predelay",  "rev_pre"  },
    { "diffusion", "rev_diff" },
    { "damp",      "rev_damp" },
    { "mod",       "rev_mod"  },
    { "dirt",      "rev_dirt" },
};


// only subscribe to APVTS IDs that actually affect the mixer view.
// Previously this class registered as a listener for *every* parameter in the
// tree (hundreds across all rhythms / voices / mods) and set apvtsDirty on any
// change — each loadFromApvts then rebuilt every channel strip. Risk: feedback
// storm via the universal listener every time a rhythm knob moved.
static bool isMixerRelevantParam(const juce::String& id) noexcept
{
    // Rhythm channel strips: ch0_*, ch1_*, … ch7_*
    if (id.startsWith("ch") && id.length() > 2 && juce::CharacterFunctions::isDigit(id[2]))
        return true;
    // Return channels: ret_eff_*, ret_dly_*, ret_rev_*
    if (id.startsWith("ret_eff_") || id.startsWith("ret_dly_") || id.startsWith("ret_rev_"))
        return true;
    // Group buses: bus{B}_* (strips and inserts).
    if (id.startsWith("bus"))
        return true;
    // Master strip + inserts: mstr_*, mst_ins*
    if (id.startsWith("mstr_") || id.startsWith("mst_ins"))
        return true;
    // FX algorithm + per-algo params (effectRow, delayRow, reverbRow) + Echo mode.
    // Also intra-FX routing params (eff2dly, eff2rev, dly2rev) — these live outside
    // the ret_*_ prefix scheme but affect the return strip send knob display.
    if (id.startsWith("eff_") || id.startsWith("eff2")
     || id.startsWith("dly_") || id.startsWith("dly2")
     || id.startsWith("rev_") || id.startsWith("echo_"))
        return true;
    return false;
}

MixerOverlay::MixerOverlay(ProcessorBase& p, MixerEngine& m)
    : proc(p), mixer(m),
      effectReturn(MixerChannel::Type::EffectReturn, "Effect", MuLookAndFeel::colour(MuLookAndFeel::indicatorReturnWarm), m.limits()),
      delayReturn(MixerChannel::Type::DelayReturn, "Delay", MuLookAndFeel::colour(MuLookAndFeel::indicatorReturnWarm), m.limits()),
      reverbReturn(MixerChannel::Type::ReverbReturn, "Reverb", MuLookAndFeel::colour(MuLookAndFeel::indicatorReturnCool), m.limits()),
      masterChannel(MixerChannel::Type::Master, "Master", juce::Colours::white, m.limits()),
      effectRow("Effect", FXAlgorithmRegistry::effectAlgorithms(), MuLookAndFeel::knobFxSend),
      reverbRow("Reverb", FXAlgorithmRegistry::reverbAlgorithms(), MuLookAndFeel::knobReverb)
{
    jassert(m.numBuses <= MuLookAndFeel::kMixerMaxBuses);   // the Buses page lays out at most this many (a fourth needs a layout ruling)
    buildChannels();
    buildBuses();
    wireReturns();
    wireFXRows();

    addAndMakeVisible(effectReturn);
    addAndMakeVisible(delayReturn);
    addAndMakeVisible(reverbReturn);
    addAndMakeVisible(masterChannel);
    addAndMakeVisible(masterInsertPanel);
    addAndMakeVisible(effectRow);
    addChildComponent(echoRow);   // hidden by default; shown when effect algo == Echo
    addAndMakeVisible(delayRow);
    addAndMakeVisible(reverbRow);

    addAndMakeVisible(meterModeCtrl);
    meterModeCtrl.onChange = [this](int idx)
    {
        propagateMeterMode(static_cast<VUMeter::MeterMode>(idx));
    };

    addChildComponent(pageCtrl);
    pageCtrl.onChange = [this](int page) { showPage(page); };
    syncPageCtrl();

    // subscribe only to mixer-relevant IDs (see isMixerRelevantParam above).
    // Rhythm/euclid/voice/mod params no longer trigger spurious mixer reloads.
    for (auto* param : proc.getParameters())
        if (auto* pid = dynamic_cast<juce::AudioProcessorParameterWithID*>(param))
            if (isMixerRelevantParam(pid->getParameterID()))
                proc.apvts.addParameterListener(pid->getParameterID(), this);

    startTimerHz(mu_ui::kUiRefreshHz);
}

MixerOverlay::~MixerOverlay()
{
    stopTimer();
    busInsertBindings.clear();   // before the panels they drive
    for (auto* param : proc.getParameters())
        if (auto* pid = dynamic_cast<juce::AudioProcessorParameterWithID*>(param))
            if (isMixerRelevantParam(pid->getParameterID()))
                proc.apvts.removeParameterListener(pid->getParameterID(), this);
}

void MixerOverlay::parameterChanged(const juce::String& /*parameterID*/, float /*newValue*/)
{
    apvtsDirty.store(true, std::memory_order_release);
}

int MixerOverlay::getNumChannelPages() const noexcept
{
    return juce::jmax(1, (proc.getNumLayers() + mu_limits::kLayersPerPage - 1) / mu_limits::kLayersPerPage);
}

int MixerOverlay::getNumPages() const noexcept
{
    return getNumChannelPages() + (mixer.numBuses > 0 ? 1 : 0);
}

// "1-8" and "9-16" at two channel pages (four at most read as ranges, beyond that plain numbers), then "Buses".
void MixerOverlay::syncPageCtrl()
{
    const int pages = getNumPages();
    if (pages <= 1) { pageCtrl.setVisible(false); return; }
    std::vector<juce::String> labels;
    const int n = proc.getNumLayers();
    const int channelPages = getNumChannelPages();
    for (int p = 0; p < channelPages; ++p)
    {
        const int first = p * mu_limits::kLayersPerPage + 1;
        const int last  = juce::jmin(n, (p + 1) * mu_limits::kLayersPerPage);
        labels.push_back(channelPages <= 4 ? juce::String(first) + "-" + juce::String(last) : juce::String(p + 1));
    }
    if (mixer.numBuses > 0)
        labels.push_back("Buses");
    pageCtrl.setLabels(labels);
    shownPage = juce::jlimit(0, pages - 1, shownPage);
    pageCtrl.setSelectedIndex(shownPage);
    pageCtrl.setVisible(true);
}

void MixerOverlay::showPage(int page)
{
    page = juce::jlimit(0, getNumPages() - 1, page);
    if (page == shownPage) { syncPageCtrl(); return; }
    shownPage = page;
    syncPageCtrl();
    resized();
    repaint();
}

bool MixerOverlay::showAdjacentPage(int delta)
{
    if (isBusPage(shownPage)) return false;   // Page Up / Down move among the channel pages; Buses is reached by click
    const int page = shownPage + (delta < 0 ? -1 : 1);
    if (page < 0 || page >= getNumChannelPages()) return false;
    showPage(page);
    return true;
}

bool MixerOverlay::channelIsEmpty(int r) const
{
    if (! proc.layersAreSlots()) return false;
    const auto* layer = proc.getLayer(r);
    return layer != nullptr && layer->typeId() == 0;
}

void MixerOverlay::visibilityChanged()
{
    if (isVisible() && pageOnOpen && getNumPages() > 1)
        showPage(juce::jmin(pageOnOpen(), getNumChannelPages() - 1));

    // exchange so a parameterChanged firing between the read and the clear
    // is preserved for the next tick instead of being silently dropped.
    if (isVisible() && apvtsDirty.exchange(false, std::memory_order_acq_rel))
        loadFromApvts();
}

void MixerOverlay::timerCallback()
{
    if (isVisible() && apvtsDirty.exchange(false, std::memory_order_acq_rel))
        loadFromApvts();
}

void MixerOverlay::buildChannels()
{
    for (auto& ch : rhythmChannels)
        removeChildComponent(ch.get());
    rhythmChannels.clear();

    const auto& palette = MuLookAndFeel::layerPalette;
    const int numActive = proc.getNumLayers();
    for (int r = 0; r < mixer.numChannels; ++r)
    {
        bool hasRhythm = r < numActive;
        juce::Colour col = hasRhythm ? palette[proc.getLayerColourIndex(r) % MuLookAndFeel::kLayerPaletteSize]
                                     : MuLookAndFeel::colour(MuLookAndFeel::mixerInactiveNameBg);
        juce::String name = hasRhythm ? juce::String(proc.getLayerName(r)) : "-";
        auto ch = std::make_unique<MixerChannel>(MixerChannel::Type::Channel, name, col, mixer.limits());
        const juce::String prefix = "ch" + juce::String(r) + "_";
        ch->bindChannel(mixer.channels[r], mixer.channelPeaks[r], &proc, prefix,
                       &mixer.sidechainGR[r]);
        ch->bindClientMeter(mixer.channelHold[r]);   // stereo bars, every peak since the last frame
        if (!hasRhythm || channelIsEmpty(r) || (isChannelSilent && isChannelSilent(r))) ch->setActive(false);
        // forward status updates to the global StatusBar via PluginEditor.
        ch->onStatusUpdate = [this](const juce::String& n, const juce::String& v, juce::Colour c) {
            if (onStatusUpdate) onStatusUpdate(n, v, c);
        };
        addAndMakeVisible(*ch);
        rhythmChannels.push_back(std::move(ch));
    }
    refreshSidechainSources();
}

void MixerOverlay::refreshSidechainSources()
{
    juce::StringArray names, busNames;
    const int numActive = proc.getNumLayers();
    for (int r = 0; r < mixer.numChannels; ++r)
        names.add((r < numActive && ! channelIsEmpty(r)) ? juce::String(proc.getLayerName(r)) : juce::String());
    for (int b = 0; b < mixer.numBuses; ++b)
        busNames.add(MixerChannel::busName(b));
    // Each strip lists only the sources its type may legally take (MixerChannel::setSidechainSources).
    for (int r = 0; r < (int)rhythmChannels.size(); ++r)
        rhythmChannels[r]->setSidechainSources(r, names, busNames);
    for (int b = 0; b < (int)busStrips.size(); ++b)
        busStrips[(size_t) b]->setSidechainSources(b, names, busNames);
    // Return channels can sidechain from any rhythm channel or bus (no self-exclusion, pass -1).
    effectReturn .setSidechainSources(-1, names, busNames);
    delayReturn  .setSidechainSources(-1, names, busNames);
    reverbReturn .setSidechainSources(-1, names, busNames);
}

// The Buses page: for each bus a strip bound to buses[b] and an insert column bound to its insert chain.
void MixerOverlay::buildBuses()
{
    for (int b = 0; b < mixer.numBuses; ++b)
    {
        auto strip = std::make_unique<MixerChannel>(MixerChannel::Type::Bus, MixerChannel::busName(b),
                                                    MuLookAndFeel::colour(MuLookAndFeel::globalAccent), mixer.limits());
        strip->bindChannel(mixer.buses[(size_t) b], mixer.busPeaks[(size_t) b], &proc, "bus" + juce::String(b) + "_",
                           &mixer.busSidechainGR[(size_t) b]);
        strip->bindClientMeter(mixer.busHold[(size_t) b]);   // stereo bars, every peak since the last frame
        strip->onStatusUpdate = [this](const juce::String& n, const juce::String& v, juce::Colour c) {
            if (onStatusUpdate) onStatusUpdate(n, v, c);
        };
        addChildComponent(*strip);

        auto panel = std::make_unique<mu_ui::MasterInsertPanel>();
        busInsertBindings.push_back(std::make_unique<mu_ui::BusInsertBinding>(proc, *panel, b));
        addChildComponent(*panel);

        busStrips.push_back(std::move(strip));
        busInsertPanels.push_back(std::move(panel));
    }
    refreshSidechainSources();
}

MixerChannel* MixerOverlay::referenceStrip() const
{
    if (isBusPage(shownPage)) return busStrips.empty() ? nullptr : busStrips[0].get();
    return rhythmChannels.empty() ? nullptr : rhythmChannels[0].get();
}

void MixerOverlay::wireReturns()
{
    effectReturn.bindReturn(mixer.returns[0], mixer.returnPeaks[0], &proc, "ret_eff_",
                            &mixer.returnSidechainGR[0]);
    effectReturn.bindClientMeter(mixer.returnHold[0]);
    effectReturn.bindReturnSends(proc.apvts, "eff2dly", "eff2rev");

    delayReturn .bindReturn(mixer.returns[1], mixer.returnPeaks[1], &proc, "ret_dly_",
                            &mixer.returnSidechainGR[1]);
    delayReturn .bindClientMeter(mixer.returnHold[1]);
    delayReturn .bindReturnSends(proc.apvts, "", "dly2rev");

    reverbReturn.bindReturn(mixer.returns[2], mixer.returnPeaks[2], &proc, "ret_rev_",
                            &mixer.returnSidechainGR[2]);
    reverbReturn.bindClientMeter(mixer.returnHold[2]);
    masterChannel.bindMaster(mixer, &proc);

    // forward status updates from return channels to the StatusBar via PluginEditor.
    auto forwardStatus = [this](const juce::String& n, const juce::String& v, juce::Colour c) {
        if (onStatusUpdate) onStatusUpdate(n, v, c);
    };
    effectReturn .onStatusUpdate = forwardStatus;
    delayReturn  .onStatusUpdate = forwardStatus;
    reverbReturn .onStatusUpdate = forwardStatus;
    masterChannel.onStatusUpdate = forwardStatus;
}

void MixerOverlay::wireFXRows()
{
    auto& eff = proc.fxChain.effectSlot();
    auto& dly = proc.fxChain.delaySlot();
    auto& rev = proc.fxChain.reverbSlot();

    // ── Effect row ───────────────────────────────────────────────────────────
    // Effect is a send/return path — the dry signal already lives in the
    // main bus, so the algorithm's wet/dry mix knob would double the dry component.
    // Hide the mix knob; EffectSlot forces the algorithm into sendMode (wet-only).
    effectRow.hideParameter("mix");
    effectRow.setEnabled(eff.isEnabled());
    effectRow.setSelectedAlgorithm(eff.getAlgorithmIndex());

    effectRow.onEnabledChanged = [this](bool e) {
        if (auto* p = proc.apvts.getParameter("eff_en"))
            p->setValueNotifyingHost(e ? 1.0f : 0.0f);
        // When Echo is the active algo, the effectRow On button is the sole visible
        // enable control — keep echo_en in sync so the echo path follows it.
        if (proc.fxChain.effectSlot().getAlgorithmIndex() == EffectSlot::kEchoAlgoIndex)
            if (auto* p = proc.apvts.getParameter("echo_en"))
                p->setValueNotifyingHost(e ? 1.0f : 0.0f);
    };
    effectRow.onAlgorithmChanged = [this](int idx) {
        const auto& algos = FXAlgorithmRegistry::effectAlgorithms();

        // Snapshot current algo params before switching so we can restore them if
        // the user cycles back.
        const int oldIndex = proc.fxChain.effectSlot().getAlgorithmIndex();
        if (oldIndex >= 0 && oldIndex < (int)algos.size())
        {
            const auto& oldParams = algos[oldIndex].params;
            auto& snap = effSnaps[oldIndex];
            float* pv[5] = { &snap.p0, &snap.p1, &snap.p2, &snap.p3, &snap.p4 };
            for (int i = 0; i < (int)oldParams.size() && i < 5; ++i)
            {
                float norm = *proc.apvts.getRawParameterValue(kEffParamIds[i]);
                *pv[i] = oldParams[i].actualFromNorm(norm);
            }
            effSnapValid[oldIndex] = true;
        }

        // force-sync the engine BEFORE writing APVTS. If APVTS already
        // holds the same value (e.g. state restore left it at idx while the
        // engine sat at default 0), setValueNotifyingHost skips the listener,
        // so syncFXParam never fires and the engine stays stale.
        proc.fxChain.effectSlot().setAlgorithm(idx);
        if (auto* p = proc.apvts.getParameter("eff_algo"))
            p->setValueNotifyingHost(p->convertTo0to1((float)idx));

        // Apply saved snapshot for this algo, or first-visit defaults.
        if (idx >= 0 && idx < (int)algos.size())
        {
            const auto& newParams = algos[idx].params;
            const EffectAlgoDefaults& src = (idx < 4 && effSnapValid[idx])
                ? effSnaps[idx]
                : mu_ui::kEffectAlgoDefaults[idx < 4 ? idx : 0];
            const float vals[5] = { src.p0, src.p1, src.p2, src.p3, src.p4 };
            for (int i = 0; i < (int)newParams.size() && i < 5; ++i)
            {
                const auto& pd = newParams[i];
                const float norm = pd.normFromActual(vals[i]);
                if (auto* p = proc.apvts.getParameter(kEffParamIds[i]))
                    p->setValueNotifyingHost(norm);
                effectRow.setParamValue(pd.id, vals[i]);
            }
        }

        updateEffectSendLabels();
        const bool isEcho = (idx == EffectSlot::kEchoAlgoIndex);
        // Keep effectRow visible so the algo dropdown is always accessible.
        // When Echo is active, hide its knobs (irrelevant) and show echoRow in the
        // knobs area. When switching TO echo, sync echo_en to eff_en so the single
        // visible On button (effectRow's) controls the echo path.
        effectRow.setKnobsVisible(!isEcho);
        if (isEcho)
        {
            float effEn = *proc.apvts.getRawParameterValue("eff_en");
            if (auto* p = proc.apvts.getParameter("echo_en"))
                p->setValueNotifyingHost(effEn);
        }
        echoRow.setVisible(isEcho);
        resized();
    };
    effectRow.onParamChanged = [this, &eff](const juce::String& id, float v) {
        const auto& algos = FXAlgorithmRegistry::effectAlgorithms();
        int ai = eff.getAlgorithmIndex();
        if (ai >= (int)algos.size()) return;
        const auto& params = algos[ai].params;
        for (int i = 0; i < (int)params.size() && i < 5; ++i)
        {
            if (params[i].id == id)
            {
                const auto& pd = params[i];
                const float norm = pd.normFromActual(v);
                if (auto* p = proc.apvts.getParameter(kEffParamIds[i]))
                    p->setValueNotifyingHost(norm);
                return;
            }
        }
    };

    // Load current algo param values into FX row knobs. Skip when the product
    // doesn't define eff_pN — the row renders with its defaults.
    if (proc.apvts.getParameter(kEffParamIds[0]) != nullptr)
        loadEffectParams();

    // ── Delay row ────────────────────────────────────────────────────────────
    delayRow.setEnabled(dly.isEnabled());
    delayRow.setSyncMode(dly.getTimeMode() == DelaySlot::TimeMode::Sync);

    wireDelayRow(delayRow, "dly_");

    // ── Reverb row ───────────────────────────────────────────────────────────
    reverbRow.setEnabled(rev.isEnabled());
    reverbRow.setSelectedAlgorithm(rev.getAlgorithmIndex());

    reverbRow.onEnabledChanged = [this](bool e) {
        if (auto* p = proc.apvts.getParameter("rev_en"))
            p->setValueNotifyingHost(e ? 1.0f : 0.0f);
    };
    reverbRow.onAlgorithmChanged = [this](int idx) {
        if (auto* p = proc.apvts.getParameter("rev_algo"))
            p->setValueNotifyingHost(p->convertTo0to1((float)idx));

        // setAlgorithm runs via the APVTS listener above and overwrites the
        // slot's internal size / predelay / diffusion / damp / mod with the
        // new algorithm's defaults (see ReverbSlot::applyAlgorithmPreset).
        // Push those defaults back into APVTS so the visible knobs match the
        // slot's new state — otherwise the user sees stale knob positions
        // while Hall (or whichever algo) plays at its internal defaults
        // until they touch each knob. Also updates the row's own knob
        // displays via the rev_size etc. listeners that fire from these
        // setValueNotifyingHost calls.
        auto& rev = proc.fxChain.reverbSlot();
        auto pushP = [this](const char* aid, float v)
        {
            if (auto* pp = proc.apvts.getParameter(aid))
                pp->setValueNotifyingHost(pp->convertTo0to1(v));
        };
        pushP("rev_size", rev.getSize());
        pushP("rev_decay", rev.getDecay());
        pushP("rev_pre",  rev.getPreDelay());
        pushP("rev_diff", rev.getDiffusion());
        pushP("rev_damp", rev.getDamp());
        pushP("rev_mod",  rev.getMod());
    };

    reverbRow.onParamChanged = [this](const juce::String& id, float v) {
        for (auto& [pid, apid] : kRevParamMap)
        {
            if (id == pid)
            {
                if (auto* p = proc.apvts.getParameter(apid))
                    p->setValueNotifyingHost(p->convertTo0to1(v));
                return;
            }
        }
    };

    // ── Echo row (shown when Effect algo == Echo) ─────────────────────────────
    auto& echo = proc.fxChain.effectSlot().getEchoDelay();

    echoRow.setEnabled(echo.isEnabled());
    echoRow.setSyncMode(echo.getTimeMode() == DelaySlot::TimeMode::Sync);

    wireDelayRow(echoRow, "echo_");

    // Set initial row visibility based on current algorithm.
    {
        const bool isEcho = (eff.getAlgorithmIndex() == EffectSlot::kEchoAlgoIndex);
        effectRow.setKnobsVisible(!isEcho);
        echoRow  .setVisible(isEcho);
        echoRow  .setShowHeader(false);  // echoRow has no header; effectRow's header is always visible
    }

    // Set initial send labels on rhythm channels to match the current algorithm.
    updateEffectSendLabels();

    loadReverbParams();
}

void MixerOverlay::wireDelayRow(DelayRow& row, const juce::String& prefix)
{
    // Every control writes its `<prefix>*` parameter (Delay = "dly_", Echo = "echo_").
    auto set = [this, prefix](const char* id, float norm)
    {
        if (auto* p = proc.apvts.getParameter(prefix + id))
            p->setValueNotifyingHost(norm);
    };
    auto setActual = [this, prefix](const char* id, float v)
    {
        if (auto* p = proc.apvts.getParameter(prefix + id))
            p->setValueNotifyingHost(p->convertTo0to1(v));
    };
    row.onEnabledChanged   = [set](bool e)    { set("en",   e    ? 1.0f : 0.0f); };
    row.onSyncChanged      = [set](bool sync) { set("mode", sync ? 1.0f : 0.0f); };
    row.onSyncParamChanged = [set, setActual](int denom, bool dotted, bool triplet, int count)
    {
        int idx = 3;
        for (int i = 0; i < 4; ++i)
            if (kSyncDenoms[i] == denom) { idx = i; break; }
        setActual("syncDenom", (float) idx);
        set("syncDot",  dotted  ? 1.0f : 0.0f);
        set("syncTrip", triplet ? 1.0f : 0.0f);
        setActual("count", (float) count);
    };
    row.onFreeMsChanged   = [setActual](float ms) { setActual("ms",     ms); };
    row.onFeedbackChanged = [setActual](float v)  { setActual("fb",     v); };
    row.onSpreadChanged   = [setActual](float v)  { setActual("spread", v); };
    row.onDirtChanged     = [setActual](float v)  { setActual("dirt",   v); };
    row.onToneChanged     = [setActual](float v)  { setActual("tone",   v); };
    row.onPingPongChanged = [setActual](bool on)  { setActual("pingpong", on ? 1.0f : 0.0f); };
}

void MixerOverlay::loadDelayRow(DelayRow& row, const juce::String& prefix)
{
    auto& apvts = proc.apvts;
    auto get = [&](const char* id) { return apvts.getRawParameterValue(prefix + id)->load(); };
    row.setEnabled(get("en") > 0.5f, juce::dontSendNotification);
    const bool syncMode = get("mode") > 0.5f;
    row.setSyncMode(syncMode);
    if (syncMode)
        row.setSyncParams(kSyncDenoms[juce::jlimit(0, 3, (int) get("syncDenom"))],
                          get("syncDot") > 0.5f, get("syncTrip") > 0.5f, (int) get("count"));
    else
        row.setFreeMs(get("ms"));
    row.setFeedback(get("fb"));
    row.setSpread  (get("spread"));
    row.setDirt    (get("dirt"));
    row.setTone    (get("tone"));
    row.setPingPong(get("pingpong") > 0.5f);
}

void MixerOverlay::loadEffectParams()
{
    // eff_pN hold 0..1; the row shows the active algorithm's own range.
    const auto& algos = FXAlgorithmRegistry::effectAlgorithms();
    const int ai = proc.fxChain.effectSlot().getAlgorithmIndex();
    if (ai < 0 || ai >= (int) algos.size()) return;
    const auto& params = algos[(size_t) ai].params;
    for (int i = 0; i < (int) params.size() && i < 5; ++i)
        if (auto* raw = proc.apvts.getRawParameterValue(kEffParamIds[i]))
            effectRow.setParamValue(params[(size_t) i].id,
                params[(size_t) i].actualFromNorm(raw->load()));
}

void MixerOverlay::loadReverbParams()
{
    for (auto& [pid, apid] : kRevParamMap)
        if (auto* raw = proc.apvts.getRawParameterValue(apid))
            reverbRow.setParamValue(pid, *raw);
}

void MixerOverlay::loadFromApvts()
{
    auto& apvts = proc.apvts;

    // Reload rhythm channel UI (only active channels have APVTS params).
    const int numActive = proc.getNumLayers();

    // Keep each strip's active/name/colour in sync with the live channel count.
    // buildChannels() (which sets these) only runs on refresh(), gated on mixer
    // visibility — so a preset / host-state load that changes the channel count
    // while the mixer is hidden would leave stale dim overlays + names when it's
    // next shown. loadFromApvts runs on visibilityChanged + preset reload, so
    // refreshing here makes the colouring track the count regardless of when it changed.
    const auto& palette = MuLookAndFeel::layerPalette;
    for (int r = 0; r < (int)rhythmChannels.size(); ++r)
    {
        const bool hasRhythm = r < numActive;
        rhythmChannels[r]->setActive(hasRhythm && ! channelIsEmpty(r) && ! (isChannelSilent && isChannelSilent(r)));
        rhythmChannels[r]->setChannelName(hasRhythm ? juce::String(proc.getLayerName(r)) : "-");
        rhythmChannels[r]->setChannelColour(
            hasRhythm ? palette[proc.getLayerColourIndex(r) % MuLookAndFeel::kLayerPaletteSize]
                      : MuLookAndFeel::colour(MuLookAndFeel::mixerInactiveNameBg));
    }

    for (int r = 0; r < numActive && r < (int)rhythmChannels.size(); ++r)
    {
        const juce::String prefix = "ch" + juce::String(r) + "_";
        rhythmChannels[r]->loadFromApvts(apvts, prefix);
    }
    for (int b = 0; b < (int) busStrips.size(); ++b)
    {
        busStrips[(size_t) b]->loadFromApvts(apvts, "bus" + juce::String(b) + "_");
        busInsertBindings[(size_t) b]->refresh();
    }
    effectReturn .loadFromApvts(apvts, "ret_eff_");
    delayReturn  .loadFromApvts(apvts, "ret_dly_");
    reverbReturn .loadFromApvts(apvts, "ret_rev_");
    masterChannel.loadFromApvts(apvts, "mstr_");
    masterInsertBinding.refresh();

    // Intra-FX routing sends (eff2dly, eff2rev, dly2rev) are stored outside the
    // ret_*_ prefix scheme so loadFromApvts can't find them via the prefix. Refresh
    // the return strip send knobs explicitly so they track preset loads and automation.
    if (auto* p = apvts.getRawParameterValue("eff2dly")) effectReturn.setDelaySendValue(*p);
    if (auto* p = apvts.getRawParameterValue("eff2rev")) effectReturn.setRevSendValue(*p);
    if (auto* p = apvts.getRawParameterValue("dly2rev")) delayReturn .setRevSendValue(*p);

    refreshSidechainSources();

    // FX rows: reload enable states, algo selection, and param values.
    // Products without the FX rack (e.g. mu-tant first-stab) don't define
    // the eff_/dly_/rev_/echo_ APVTS schema; skip the entire FX reload so the
    // raw-value dereferences below don't null-crash. The FX UI rows still
    // render — they're inert until the product wires the rack.
    const bool hasFXRack = apvts.getParameter("eff_en") != nullptr;
    if (!hasFXRack)
    {
        updateEffectSendLabels();
        return;
    }

    auto& eff = proc.fxChain.effectSlot();
    auto& rev = proc.fxChain.reverbSlot();

    // Effect row
    effectRow.setEnabled(*apvts.getRawParameterValue("eff_en") > 0.5f,
                         juce::dontSendNotification);
    // read algo from APVTS, not engine — APVTS is the source of truth.
    // If the engine somehow lags (e.g. state-restore listener skip), we still
    // show the user the value the host actually has stored.
    const int effAlgoFromApvts = juce::jlimit(0,
        (int)FXAlgorithmRegistry::effectAlgorithms().size() - 1,
        (int)*apvts.getRawParameterValue("eff_algo"));
    if (eff.getAlgorithmIndex() != effAlgoFromApvts)
        eff.setAlgorithm(effAlgoFromApvts);   // defensive resync
    effectRow.setSelectedAlgorithm(effAlgoFromApvts, juce::dontSendNotification);
    loadEffectParams();

    // Echo row: shown instead of the effect's knobs when the effect is Echo. Re-lay out only
    // when that visibility actually changes, not on every parameter tick.
    {
        const bool isEcho  = (eff.getAlgorithmIndex() == EffectSlot::kEchoAlgoIndex);
        const bool changed = isEcho != echoRow.isVisible();
        effectRow.setKnobsVisible(!isEcho);
        echoRow  .setVisible(isEcho);
        if (isEcho)
            loadDelayRow(echoRow, "echo_");
        if (changed)
            resized();
    }

    loadDelayRow(delayRow, "dly_");

    // Reverb row
    reverbRow.setEnabled(*apvts.getRawParameterValue("rev_en") > 0.5f,
                         juce::dontSendNotification);
    reverbRow.setSelectedAlgorithm(rev.getAlgorithmIndex(), juce::dontSendNotification);
    loadReverbParams();

    updateEffectSendLabels();
}

void MixerOverlay::refresh()
{
    buildChannels();
    updateEffectSendLabels();
    resized();
    repaint();
}

void MixerOverlay::updateEffectSendLabels()
{
    const auto& algos = FXAlgorithmRegistry::effectAlgorithms();
    int ai = proc.fxChain.effectSlot().getAlgorithmIndex();
    juce::String name = (ai < (int)algos.size()) ? algos[ai].name : "Effect";
    for (auto& ch : rhythmChannels)
        ch->setEffectSendLabel(name);
    for (auto& bus : busStrips)
        bus->setEffectSendLabel(name);
    effectReturn.setChannelName(name);

    // Voice-section Amp "Effect" send label tracks the same name. PluginEditor
    // wires this to RhythmPanel → VoiceSection → AmpSubsection.
    if (onEffectAlgorithmNameChanged)
        onEffectAlgorithmNameChanged(name);
}

void MixerOverlay::resized()
{
    // Medium baseline + s() wrap. The container width (getWidth()) is the
    // already-scaled allocation from PluginEditor; everything else here
    // multiplies through s() so toggling scale propagates uniformly.
    using mu_ui::s;
    const int w        = getWidth();
    const int fxAreaH  = s(MuLookAndFeel::kMixerFXAreaH);
    const int fxRowH   = s(MuLookAndFeel::kMixerFXRowH);
    // Strip height takes whatever the overlay has left under the header and FX rows: a taller window gives the
    // faders the extra height, and banners that shorten the overlay never push the Reverb row off the bottom.
    const int hdrH0    = s(kHeaderH);
    const int stripH   = juce::jmax(s(MuLookAndFeel::kMixerStripH) / 2, getHeight() - hdrH0 - fxAreaH);
    int       chanW    = s(MuLookAndFeel::kMixerChanW);
    const int hdrH     = s(kHeaderH);
    const int fxPad    = s(kFXPad);
    const int fxGap    = s(kFXGap);
    const int divW     = s(kDivW);
    const int chanGap  = s(kChanGap);
    const int labelPanelW = s(kLabelPanelW);

    lastFXAreaH = fxAreaH;
    lastFXRowH  = fxRowH;
    lastStripH  = stripH;
    lastChanW   = chanW;
    dividerXs.clear();

    // Meter mode selector — right-aligned in the header strip
    const int modeW = s(176);
    const int modeBtnH = s(18);
    meterModeCtrl.setBounds(w - modeW - s(4), (hdrH - modeBtnH) / 2, modeW, modeBtnH);
    if (pageCtrl.isVisible())
    {
        // The page selector to the left of the meter mode, one cell per page.
        const int pageW = s(46) * getNumPages();
        pageCtrl.setBounds(w - modeW - s(4) - s(8) - pageW, (hdrH - modeBtnH) / 2, pageW, modeBtnH);
    }

    // The strips of the shown page, left to right; the others are hidden. One page shows every strip, as before.
    // The Buses page shows the bus units instead of the channels and returns.
    const bool busPage = isBusPage(shownPage);
    const int perPage = mu_limits::kLayersPerPage;
    int shownCount = 0;
    for (int i = 0; i < (int)rhythmChannels.size(); ++i)
    {
        const bool onShown = ! busPage && (i / perPage) == shownPage;
        rhythmChannels[i]->setVisible(onShown);
        shownCount += onShown ? 1 : 0;
    }
    for (auto* ret : { &effectReturn, &delayReturn, &reverbReturn })
        ret->setVisible(! busPage);
    for (size_t b = 0; b < busStrips.size(); ++b)
    {
        busStrips[b]->setVisible(busPage);
        busInsertPanels[b]->setVisible(busPage);
    }

    // Width sharing (design-ui-family §5, mixer ruling): every shown strip (channels and returns, or the bus strips,
    // and the Master last) gets its natural width plus an equal share of the spare, the remainder to the Master.
    // The label panel, gaps, dividers and insert columns keep their natural widths.
    const int insertW  = s(MuLookAndFeel::kMixerInsertPanelW);
    const int masterW  = s(MuLookAndFeel::kMixerMasterW);
    const int numBuses = (int) busStrips.size();
    std::vector<int> natural;
    int fixedW = labelPanelW + insertW;
    if (busPage)
    {
        // Each bus strip's natural width is the standard-window form of MuLookAndFeel::kMixerBusStripW.
        const int busW = juce::jmax(chanW, s(MuLookAndFeel::kMixerBusStripW));
        natural.assign((size_t) numBuses, busW);
        fixedW += numBuses * (insertW + divW);
    }
    else
    {
        natural.assign((size_t) (shownCount + 3), chanW);
        fixedW += juce::jmax(0, shownCount - 1) * chanGap + 2 * divW;
    }
    natural.push_back(masterW);
    const auto shared = mu_ui::shareRowWidth({ 0, 0, juce::jmax(0, w - fixedW), 1 }, natural, 0);
    auto widthOf = [&shared](size_t i) { return shared[i].getWidth(); };

    int x = labelPanelW;
    if (busPage)
    {
        // One unit per bus: the strip and its insert column, a divider after each (the last one before the Master).
        for (int b = 0; b < numBuses; ++b)
        {
            const int busW = widthOf((size_t) b);
            busStrips[(size_t) b]->setBounds(x, hdrH, busW, stripH);          x += busW;
            busInsertPanels[(size_t) b]->setBounds(x, hdrH, insertW, stripH); x += insertW;
            dividerXs.push_back(x);
            x += divW;
        }
    }
    else
    {
        // The channels of the shown page, then a divider, the three returns and another divider.
        chanW     = widthOf(0);
        lastChanW = chanW;
        int placed = 0;
        for (int i = 0; i < (int)rhythmChannels.size(); ++i)
        {
            if ((i / perPage) != shownPage) continue;
            rhythmChannels[i]->setBounds(x, hdrH, chanW, stripH);
            ++placed;
            x += chanW + (placed < shownCount ? chanGap : 0);
        }

        dividerXs.push_back(x);
        x += divW;
        effectReturn .setBounds(x, hdrH, chanW, stripH);  x += chanW;
        delayReturn  .setBounds(x, hdrH, chanW, stripH);  x += chanW;
        reverbReturn .setBounds(x, hdrH, chanW, stripH);  x += chanW;

        dividerXs.push_back(x);
        x += divW;
    }
    // The Master takes its share (and the remainder, so it meets the right edge); its insert column is pinned right.
    const int masterStripW = juce::jmax(widthOf(shared.size() - 1), w - x - insertW);
    masterChannel.setBounds(x, hdrH, masterStripW, stripH);
    masterInsertPanel.setBounds(x + masterStripW, hdrH, insertW, stripH);

    // FX rows below the channel strips. Metal style: each row in a raised box inset clear of
    // the rack panel's corner screws, the row's own content moved in clear of the box's screws.
    stripsPanelR = { 0, hdrH, w, stripH };
    fxPanelR     = { 0, hdrH + stripH, w, fxAreaH };
    const bool metal  = MuLookAndFeel::isMetal(*this);
    const int  rowX   = metal ? s(MuLookAndFeel::kScrewedPanelInset) : fxPad;
    const int  rowW   = w - 2 * rowX;
    const int  inX    = metal ? juce::jmax(0, s(MuLookAndFeel::kSubPanelScrewClear) - s(FXRow::kPadding)) : 0;
    const int  inY    = metal ? s(2) : 0;
    int fy = hdrH + stripH + fxPad;
    for (auto& box : fxRowBoxR)
    {
        box = { rowX, fy, rowW, fxRowH };
        fy += fxRowH + fxGap;
    }
    // The boxes span the window; each row's content keeps its standard width, centred in its box (offset 0 at
    // the standard window).
    const int fxHeaderW  = s(FXRow::kHeaderWidth);
    const int stdContentW = s(MuLookAndFeel::kMixerOverlayW) - 2 * rowX - 2 * inX;
    auto content = [&](juce::Rectangle<int> box)
    {
        return mu_ui::centreBlock(box.reduced(inX, inY), juce::jmin(stdContentW, box.getWidth() - 2 * inX));
    };
    effectRow.setBounds(content(fxRowBoxR[0]));
    echoRow  .setBounds(content(fxRowBoxR[0]).withTrimmedLeft(fxHeaderW));
    delayRow .setBounds(content(fxRowBoxR[1]));
    reverbRow.setBounds(content(fxRowBoxR[2]));
}

void MixerOverlay::propagateMeterMode(VUMeter::MeterMode m)
{
    for (auto& ch : rhythmChannels) ch->setMeterMode(m);
    for (auto& bus : busStrips) bus->setMeterMode(m);
    effectReturn .setMeterMode(m);
    delayReturn  .setMeterMode(m);
    reverbReturn .setMeterMode(m);
    masterChannel.setMeterMode(m);
}

void MixerOverlay::paintMetal(juce::Graphics& g)
{
    using mu_ui::s;
    g.setColour(MuLookAndFeel::colour(MuLookAndFeel::panelBackground));
    g.fillAll();

    // The strips and the FX rack each on a metal panel in the app colour.
    const auto accent = MuLookAndFeel::appAccent(*this);
    for (auto r : { stripsPanelR, fxPanelR })
        MuLookAndFeel::drawAccentPanel(g, r.reduced(2).toFloat(), accent);

    // Strip sections: labels engraved on the label panel, a groove across the strips above each.
    if (auto* refCh = referenceStrip())
    {
        const int chY = stripsPanelR.getY();
        const int lw  = s(kLabelPanelW);
        const int x2  = stripsPanelR.getRight() - s(2);
        g.setFont(MuLookAndFeel::uiFont(11.0f));
        auto section = [&](const juce::String& text, juce::Rectangle<int> b)
        {
            if (b.isEmpty()) return;
            MuLookAndFeel::drawGroove(g, { lw, chY + b.getY() }, x2 - lw, false);
            if (b.getHeight() < 14) return;
            // Label rotated 90° CCW, centred in its band.
            const juce::Rectangle<int> r { 0, chY + b.getY(), lw, b.getHeight() };
            g.saveState();
            g.addTransform(juce::AffineTransform::rotation(-juce::MathConstants<float>::halfPi,
                                                           (float) r.getCentreX(), (float) r.getCentreY()));
            MuLookAndFeel::drawEngravedText(g, text,
                juce::Rectangle<int>(r.getCentreX() - r.getHeight() / 2, r.getCentreY() - r.getWidth() / 2,
                                     r.getHeight(), r.getWidth()),
                juce::Justification::centred, MuLookAndFeel::colour(MuLookAndFeel::labelText), false);
            g.restoreState();
        };
        section("Side Chain", refCh->getSidechainPaneBounds());
        section("Sends",      refCh->getSendsPaneBounds());
        section("Levels",     refCh->getFaderPaneBounds());
        if (! refCh->getOutBusBounds().isEmpty())
            section("Output", refCh->getOutBusBounds());
    }

    // Grooves between the channels, the returns and the master.
    const int y1 = stripsPanelR.getY() + s(4), y2 = stripsPanelR.getBottom() - s(4);
    for (const int dx : dividerXs)
        MuLookAndFeel::drawGroove(g, { dx + s(kDivW) / 2, y1 }, y2 - y1, true);

    // FX rows: raised boxes (shadows first, then faces), with corner screws.
    for (const auto& b : fxRowBoxR)
        MuLookAndFeel::drawRaisedSubPanelShadow(g, b.toFloat());
    for (const auto& b : fxRowBoxR)
    {
        MuLookAndFeel::drawRaisedSubPanel(g, b.toFloat(), accent);
        if (MuLookAndFeel::hasScrews(*this))
            MuLookAndFeel::drawSubPanelScrews(g, b.toFloat());
    }
}

void MixerOverlay::paintOverChildren(juce::Graphics& g)
{
    if (! MuLookAndFeel::isMetal(*this) || ! MuLookAndFeel::hasScrews(*this)) return;
    for (auto r : { stripsPanelR, fxPanelR })
        MuLookAndFeel::drawPanelScrews(g, r.reduced(2).toFloat());
}

void MixerOverlay::paint(juce::Graphics& g)
{
    using mu_ui::sf;
    if (MuLookAndFeel::isMetal(*this)) { paintMetal(g); return; }

    g.setColour(MuLookAndFeel::colour(MuLookAndFeel::panelBackground));
    g.fillAll();

    // Header separator line
    g.setColour(MuLookAndFeel::colour(MuLookAndFeel::segmentInactiveBorder));
    g.fillRect(0, kHeaderH - 1, getWidth(), 1);

    // ── Row label panel (left of channel strips, labels aligned with strip sections) ─
    if (auto* refCh = referenceStrip())
    {
        const int lx  = 0;
        const int lw  = kLabelPanelW;
        const int chY = kHeaderH;  // channels start at kHeaderH in MixerOverlay space

        // Slightly darker background for the label panel
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::panelBackground).darker(0.25f));
        g.fillRect(lx, chY, lw, lastStripH);

        // Right-edge separator
        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::segmentInactiveBorder));
        g.fillRect(lw - 1, chY, 1, lastStripH);

        g.setColour(MuLookAndFeel::colour(MuLookAndFeel::mutedText));
        g.setFont(MuLookAndFeel::uiFont(11.0f));

        // Draw a label rotated 90° CCW, centred in 'bounds' (component-space rect).
        auto drawVLabel = [&](const juce::String& text, juce::Rectangle<int> bounds)
        {
            if (bounds.isEmpty() || bounds.getHeight() < 14) return;
            const juce::Rectangle<int> r { lx, chY + bounds.getY(), lw, bounds.getHeight() };
            const float cx = (float)r.getCentreX();
            const float cy = (float)r.getCentreY();
            g.saveState();
            g.addTransform(juce::AffineTransform::rotation(
                -juce::MathConstants<float>::halfPi, cx, cy));
            g.drawFittedText(text,
                (int)(cx - r.getHeight() * 0.5f), (int)(cy - r.getWidth() * 0.5f),
                r.getHeight(), r.getWidth(),
                juce::Justification::centred, 1, 0.75f);
            g.restoreState();
        };

        drawVLabel("Side Chain", refCh->getSidechainPaneBounds());
        drawVLabel("Sends",      refCh->getSendsPaneBounds());
        drawVLabel("Levels",     refCh->getFaderPaneBounds());
        if (!refCh->getOutBusBounds().isEmpty())
            drawVLabel("Output", refCh->getOutBusBounds());

        // Horizontal section-separator lines spanning the full channel area.
        const juce::Colour sepCol = MuLookAndFeel::colour(
            MuLookAndFeel::segmentInactiveBorder).withAlpha(0.35f);
        g.setColour(sepCol);
        const int lineX1 = lw;
        const int lineX2 = getWidth();
        auto drawHLine = [&](juce::Rectangle<int> bounds)
        {
            if (bounds.isEmpty()) return;
            const int lineY = chY + bounds.getY();
            g.drawLine((float)lineX1, (float)lineY, (float)lineX2, (float)lineY, 1.0f);
        };
        drawHLine(refCh->getSidechainPaneBounds());
        drawHLine(refCh->getSendsPaneBounds());
        drawHLine(refCh->getFaderPaneBounds());
        if (!refCh->getOutBusBounds().isEmpty())
            drawHLine(refCh->getOutBusBounds());
    }

    // Dividers between rhythm channels and returns, and before master
    g.setColour(MuLookAndFeel::colour(MuLookAndFeel::segmentInactiveBorder));
    for (const int dx : dividerXs)
        g.fillRect(dx, kHeaderH, kDivW, lastStripH);

    // Mixer is a global view (not tied to a specific rhythm) so panel borders
    // use globalAccent (purple) — the rhythm palette's purple was retired so
    // this can't collide with any rhythm border. Each border is inset by
    // kBorderInset on all sides so the visible purple line has clean breathing
    // room — matches the .reduced(2) pattern in RhythmPanel::paint.
    using mu_ui::s;
    const int borderInset = s(2);
    const juce::Colour globalCol = MuLookAndFeel::colour(MuLookAndFeel::globalAccent);
    const juce::Colour outerFill = MuLookAndFeel::colour(MuLookAndFeel::panelBackground)
                                       .darker(0.15f);
    const juce::Colour rowFill   = MuLookAndFeel::colour(MuLookAndFeel::panelBackground)
                                       .brighter(0.06f);

    // ── Channel strips outline ─────────────────────────────────────────────
    // One rounded rect framing the whole strips area (label panel → master),
    // inset so the border doesn't sit on the overlay edge or against the FX
    // container below it.
    {
        const juce::Rectangle<int> stripsArea {
            0, kHeaderH, getWidth(), lastStripH };
        g.setColour(globalCol);
        g.drawRoundedRectangle(stripsArea.reduced(borderInset).toFloat(),
                               sf(6.0f), sf(2.0f));
    }

    // ── FX section: outer container + three inner row sub-panels ──────────
    // Outer container has its own .reduced(borderInset) so the gap between
    // the strips outline and the FX outer matches the gap between the FX
    // outer and the overlay edge.
    {
        const juce::Rectangle<int> outerArea {
            0, kHeaderH + lastStripH, getWidth(), lastFXAreaH };
        const auto outerF = outerArea.reduced(borderInset).toFloat();
        g.setColour(outerFill);
        g.fillRoundedRectangle(outerF, sf(6.0f));
        g.setColour(globalCol);
        g.drawRoundedRectangle(outerF, sf(6.0f), sf(2.0f));
    }

    // Inner FX rows — inset from the outer container's interior by kFXPad,
    // and each row sub-panel reduced by 1 so its border doesn't touch its
    // neighbour above/below.
    int fy = kHeaderH + lastStripH + kFXPad;
    for (int i = 0; i < 3; ++i)
    {
        const juce::Rectangle<int> rowArea {
            kFXPad, fy, getWidth() - kFXPad * 2, lastFXRowH };
        const auto rowF = rowArea.reduced(1).toFloat();
        g.setColour(rowFill);
        g.fillRoundedRectangle(rowF, sf(4.0f));
        g.setColour(globalCol);
        g.drawRoundedRectangle(rowF, sf(4.0f), sf(1.5f));
        fy += lastFXRowH + kFXGap;
    }
}
