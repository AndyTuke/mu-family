#pragma once

#include "Plugin/ShellBackend.h"
#include "Control/LiveState.h"
#include "Control/ControlAttachment.h"

#include <atomic>

// A ShellBackend with no processor behind it: plain fields the tests set and read, so the shared
// chrome (TransportBar, the settings page) is exercised over the interface alone, the way an app
// without an AudioProcessor drives it.
struct TestShellBackend : mu_core::ShellBackend
{
    explicit TestShellBackend(bool standalone = true) : standalone(standalone) {}

    bool   standalone;
    bool   playing = false;
    double bpm = 120.0, beat = 0.0;
    int    sigNum = 4, sigDen = 4;
    int    nudge = 0;
    int    nudgeSets = 0;               // how many times setNudgeDirection was called
    bool   syncEnabled = false;
    int    syncMessages = 2;
    double clockBpm = 0.0;
    bool   clockPlaying = false;
    MidiClockSync::ClockState clockState = MidiClockSync::ClockState::Off;
    int    syncOffset = 0;
    float  uiScale = kUiScaleMedium;
    int    uiScaleSets = 0;
    juce::File   presetsDir;
    juce::String presetExt { "muTest" };
    bool   pendingFull = false;

    // A host, for the plugin case.
    bool   hostPlay = false;
    double hostPpq = 0.0;
    bool   hostHasPpq = false;

    // How many times the audio-visible readers (transport, host and sync getters) were called, so a
    // test can see whether something is still polling the backend.
    mutable std::atomic<int> reads { 0 };

    bool   isStandaloneApp() const noexcept override { return standalone; }
    bool   isInternalPlaying() const noexcept override { ++reads; return playing; }
    void   toggleInternalPlay() override { playing = ! playing; if (! playing) beat = 0.0; }
    double getInternalBpm() const noexcept override { return bpm; }
    void   setInternalBpm(double b) override { bpm = b; }
    double getInternalBeatPos() const noexcept override { ++reads; return beat; }
    void   getTimeSignature(int& n, int& d) const noexcept override { n = sigNum; d = sigDen; }
    void   setTimeSignature(int n, int d) override { sigNum = n; sigDen = d; }
    void   setNudgeDirection(int dir) override { nudge = dir; ++nudgeSets; }

    bool   getMidiSyncEnabled() const noexcept override { return syncEnabled; }
    int    getMidiSyncMessages() const noexcept override { return syncMessages; }
    double getMidiClockBpm() const noexcept override { return clockBpm; }
    bool   isMidiClockPlaying() const noexcept override { return clockPlaying; }
    MidiClockSync::ClockState getMidiClockState() const noexcept override { return clockState; }
    void   setMidiSyncEnabled(bool on) override { syncEnabled = on; }
    void   setMidiSyncMessages(int mode) override { syncMessages = mode; }
    int    getSyncOffsetMs() const noexcept override { ++reads; return syncOffset; }
    void   setSyncOffsetMs(int ms) override { syncOffset = ms; }

    // Host reads: overridden only so a test can play a host; the defaults are "no host".
    bool   isHostPlaying() const noexcept override { ++reads; return hostPlay; }
    bool   getHostPpqPosition(double& ppq) const noexcept override { ++reads; if (! hostHasPpq) return false; ppq = hostPpq; return true; }

    // Performance mode: a test points these at a live state and a sink and turns support on.
    const mu_core::LiveView* live = nullptr;
    mu_core::ControlSink*    sink = nullptr;
    bool                     performanceSupported = false;
    const mu_core::LiveView* getLiveView() const override { return live; }
    mu_core::ControlSink*    getControlSink() override { return sink; }
    bool                     supportsPerformanceMode() const override { return performanceSupported; }
    mu_core::ControlAttachment* controller = nullptr;   // the shell's controller handle, when a test attaches one
    mu_core::ControlAttachment* getControlAttachment() const override { return controller; }
    juce::String             productId { "MuTantState" };
    mu_core::LiveState*      loadTarget = nullptr;   // where loadPerformance sends the list
    juce::String             getProductStateId() const override { return productId; }
    bool loadPerformance(mu_pp::PerformanceFile f, const juce::File& where) override
    { return loadTarget != nullptr && loadTarget->loadPerformance(std::move(f), where); }

    float  getUiScale() const override { return uiScale; }
    void   setUiScale(float s) override { uiScale = s; ++uiScaleSets; if (onUiScaleChanged) onUiScaleChanged(s); }

    // The saved size of a resizable window ({0, 0} = none, as the base default).
    juce::Point<int> windowSize;
    int              windowSizeSets = 0;
    juce::Point<int> getWindowSize() const override { return windowSize; }
    void             setWindowSize(juce::Point<int> size) override { windowSize = size; ++windowSizeSets; }

    juce::File   getPresetsDir() const override { return presetsDir; }
    juce::File   fullPresetDir;            // unset: same folder as the presets, as for most products
    juce::File   getFullPresetDir() const override { return fullPresetDir != juce::File() ? fullPresetDir : presetsDir; }
    juce::String getFullPresetExtension() const override { return presetExt; }
    bool         hasPendingFullPreset() const override { return pendingFull; }

    // Presets: every operation is recorded so a test can check the order and the arguments.
    juce::StringArray categories;
    juce::File        defaultPreset, contentDir;
    juce::StringArray log;                 // "load:<file name>", "save:<name>", "ensure:<category>"
    juce::File        lastLoaded;
    void              loadPreset(const juce::File& f) override { lastLoaded = f; log.add("load:" + f.getFileName()); }
    void              savePreset(const juce::String& name, const juce::String&, const juce::String&, bool) override
    {
        log.add("save:" + name);
        presetsDir.getChildFile(name + "." + presetExt).replaceWithText("<Preset/>");
    }
    juce::StringArray loadCategoryList() const override { return categories; }
    void              ensureCategoryInList(const juce::String& c) override { log.add("ensure:" + c); }
    juce::File        getDefaultPresetFile() const override { return defaultPreset; }
    juce::File        getContentDir() const override { return contentDir; }
};

// A bare backend that overrides none of the defaulted members, to prove their "no host" defaults.
struct MinimalShellBackend : TestShellBackend
{
    using TestShellBackend::TestShellBackend;
    bool isHostPlaying() const noexcept override { return mu_core::ShellBackend::isHostPlaying(); }
    bool getHostPpqPosition(double& ppq) const noexcept override { return mu_core::ShellBackend::getHostPpqPosition(ppq); }
};
