#pragma once

// Shared standalone-app shell for the μ-family. Every product's standalone is the same:
// a StandaloneFilterWindow whose close button raises the shared "Close <product>?" prompt,
// plus a JUCEApplication that owns the window + the standalone-only mu-link bridge. Only the
// display name + mu-link client name differ, so this lifts the whole thing into one place.
//
// STANDALONE-ONLY: like mu-core/Link/MuLinkStandalone.h, this header is #included only by
// each product's StandaloneApp.cpp (the JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP target). It is
// NOT part of mu-core's INTERFACE sources, so VST3/CLAP never compile it. Plugin-agnostic —
// it talks only to ProcessorBase + the shared bridge + mu_ui::confirmQuitAsync, never a
// product symbol. JucePlugin_Name / JucePlugin_VersionString resolve in the product TU.

#include "Plugin/ProcessorBase.h"        // mu-core: onSaveAndQuit hook
#include "Plugin/ProductRender.h"        // mu-core: the shared headless --render mode
#include "Link/MuLinkStandalone.h"        // mu-core: makeStandaloneBridge (header-only)
#include "UI/ConfirmDialog.h"             // mu-core: mu_ui::confirmQuitAsync (themed dialog)
#include "Plugin/QuitFlow.h"            // mu-core: the quit answers, in a testable order
#include "Control/ControlHost.h"          // mu-core: owns the controller attachment and its give-back order
#include "UI/SurfaceLookFromTheme.h"      // mu-core: the pad colours, read from the screen's tokens

#include <juce_audio_utils/juce_audio_utils.h>   // AudioDeviceSelectorComponent — StandaloneFilterWindow needs it in scope
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

#include <memory>

namespace mu_standalone {

// The standalone window: intercepts the OS close and shows the shared themed quit prompt
// (Cancel / Save / Close) instead of closing immediately.
class CloseConfirmWindow : public juce::StandaloneFilterWindow
{
public:
    CloseConfirmWindow (const juce::String& title,
                        juce::Colour background,
                        std::unique_ptr<juce::StandalonePluginHolder> holder,
                        juce::String productDisplayName)
        : juce::StandaloneFilterWindow (title, background, std::move (holder)),
          displayName (std::move (productDisplayName))
    {
        // A resizable editor gets the standard maximise button beside minimise and close.
        if (auto* processor = getAudioProcessor())
            if (auto* editor = processor->getActiveEditor())
                if (editor->isResizable())
                    setTitleBarButtonsRequired (juce::DocumentWindow::allButtons, false);
    }

    // Runs first on the Close and Save answers, before the quit or the save: the standalone gives a control
    // surface back here so a slow save never leaves it in its host mode. Not run on Cancel.
    std::function<void()> onQuitConfirmed;

    void closeButtonPressed() override
    {
        if (dialogOpen) return;
        dialogOpen = true;

        juce::Component::SafePointer<CloseConfirmWindow> self (this);
        mu_ui::confirmQuitAsync (this, displayName,
            [self]   // Close — quit without an explicit save
            {
                if (self == nullptr) { juce::JUCEApplication::getInstance()->quit(); return; }
                self->dialogOpen = false;
                self->makeQuitFlow().close();
            },
            [self]   // Save — defer to the processor's save+quit, else save state then quit
            {
                if (self == nullptr) return;
                self->dialogOpen = false;
                self->makeQuitFlow().save();
            },
            [self]   // Cancel — let the window be closeable again
            {
                if (self != nullptr) self->dialogOpen = false;
            });
    }

private:
    QuitFlow makeQuitFlow()
    {
        QuitFlow flow;
        flow.giveBackDevices = onQuitConfirmed;
        flow.quit = [] { juce::JUCEApplication::getInstance()->quit(); };
        auto* proc = pluginHolder ? dynamic_cast<ProcessorBase*> (pluginHolder->processor.get()) : nullptr;
        if (proc != nullptr && proc->onSaveAndQuit) flow.saveAndQuit = proc->onSaveAndQuit;
        flow.saveState = [this] { if (pluginHolder != nullptr) pluginHolder->savePluginState(); };
        return flow;
    }

    juce::String displayName;
    bool dialogOpen = false;
};

// The standalone application. Products construct it with their display name + mu-link client
// name; everything else (settings file, window, bridge wiring, headless --render, shutdown
// order) is shared.
class App : public juce::JUCEApplication
{
public:
    // muLinkName empty → no mu-link bridge (the product isn't wired to mu-link yet, e.g.
    // mu-on / mu-toni); non-empty → attach the standalone bridge under that client name.
    struct Config { juce::String displayName; juce::String muLinkName; };

    explicit App (Config c) : config (std::move (c))
    {
        juce::PropertiesFile::Options options;
        options.applicationName     = JucePlugin_Name;
        options.filenameSuffix      = ".settings";
        options.osxLibrarySubFolder = "Application Support";
       #if JUCE_LINUX || JUCE_BSD
        options.folderName          = "~/.config";
       #else
        options.folderName          = "";
       #endif
        appProperties.setStorageParameters (options);
    }

    const juce::String getApplicationName()    override { return config.displayName; }

    // Title-bar text: the app name, marked " - Debug" in Debug builds so one can't be
    // mistaken for a Release build.
    juce::String windowTitle() const
    {
       #if JUCE_DEBUG
        return config.displayName + " - Debug";
       #else
        return config.displayName;
       #endif
    }
    const juce::String getApplicationVersion() override { return JucePlugin_VersionString; }
    bool moreThanOneInstanceAllowed()          override { return true; }
    void anotherInstanceStarted (const juce::String&) override {}

protected:
    // Render hooks: adjust the freshly built processor before a render (default nothing), and
    // whether the internal transport starts when neither --play nor --no-play is given.
    virtual void prepareRender (ProcessorBase&, const mu_core::render_mode::ProductArgs&) {}
    virtual bool renderPlaysByDefault (const mu_core::render_mode::ProductArgs&) const { return true; }

public:
    void initialise (const juce::String& commandLine) override
    {
        // A crash leaves its call stack in Documents/TDP/mu-crash.txt (the OS event log keeps only the faulting address).
        juce::SystemStats::setApplicationCrashHandler ([] (void*)
        {
            const auto file = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("TDP").getChildFile ("mu-crash.txt");
            file.getParentDirectory().createDirectory();
            file.replaceWithText (juce::Time::getCurrentTime().toString (true, true) + "\n" + juce::SystemStats::getStackBacktrace());
        });

        // Headless render (listening tests / CI smoke): `--render --out <wav> [...]` renders
        // offline with no window or audio device, then quits.
        const auto renderArgs = mu_core::render_mode::parseProduct (commandLine, renderName().toRawUTF8());
        if (renderArgs.valid)
        {
            setApplicationReturnValue (runRender (renderArgs));
            quit();
            return;
        }

        auto holder = std::make_unique<juce::StandalonePluginHolder> (
            appProperties.getUserSettings(),
            false, juce::String{}, nullptr,
            juce::Array<juce::StandalonePluginHolder::PluginInOuts>{},
            false);

        // Bounce to WAV: the Settings page offers it once the processor can render itself offline.
        if (auto* pb = dynamic_cast<ProcessorBase*> (holder->processor.get()))
            pb->bounceToWav = [this, pb] (const ProcessorBase::BounceSettings& s) { return runBounce (*pb, s); };

        mainWindow = std::make_unique<CloseConfirmWindow> (
            windowTitle(),
            juce::LookAndFeel::getDefaultLookAndFeel().findColour (
                juce::ResizableWindow::backgroundColourId),
            std::move (holder),
            config.displayName);

        mainWindow->setVisible (true);

        // Windowed runs only (the --render branch above returned): a control surface, when mu-control is linked
        // into this executable. Built after the editor, so the pad colours see the app's accent.
        if (auto* holderPtr = mainWindow->pluginHolder.get())
            if (auto* pb = dynamic_cast<ProcessorBase*> (holderPtr->processor.get()))
                controlHost.start (*pb, mu_ui::makeSurfaceLook(),
                                   appProperties.getUserSettings()->getFile().getParentDirectory(),
                                   [pb] (mu_core::ControlAttachment* a) { pb->setControlAttachment (a); });
        mainWindow->onQuitConfirmed = [this] { controlHost.closeNow(); };

        // Standalone-only mu-link bridge: route audio to mu-link's bus + slave the transport
        // when it's running; absent → the product runs normally on its own device. Skipped
        // when the product hasn't opted into mu-link (empty muLinkName).
        if (config.muLinkName.isNotEmpty())
            if (auto* holderPtr = mainWindow->pluginHolder.get())
                if (holderPtr->processor != nullptr)
                {
                    muLinkBridge = mu_link::makeStandaloneBridge (
                        *mainWindow, *holderPtr->processor, holderPtr->player, holderPtr->deviceManager,
                        config.muLinkName);

                    // Let the product publish its current preset name to mu-link for display.
                    if (auto* pb = dynamic_cast<ProcessorBase*> (holderPtr->processor.get()))
                        pb->onPresetNameChanged = [b = muLinkBridge.get()] (const juce::String& n)
                        { if (b != nullptr) b->setPresetName (n); };
                }
    }

    void shutdown() override
    {
        // First: the control surface goes back to its own mode before anything else can be slow or fail, then the
        // processor forgets it and it is destroyed (it holds references into the processor).
        controlHost.shutdown();

        // Drop the preset-name hook before the bridge so a late preset load can't call a
        // dangling bridge pointer during teardown.
        if (mainWindow != nullptr && mainWindow->pluginHolder != nullptr)
            if (auto* pb = dynamic_cast<ProcessorBase*> (mainWindow->pluginHolder->processor.get()))
                pb->onPresetNameChanged = nullptr;
        muLinkBridge = nullptr;   // references the holder's processor + player — tear down first
        if (mainWindow != nullptr && mainWindow->pluginHolder != nullptr)
            mainWindow->pluginHolder->saveAudioDeviceState();
        mainWindow = nullptr;
        appProperties.saveIfNeeded();
    }

    void systemRequestedQuit() override
    {
        if (mainWindow != nullptr)
            mainWindow->closeButtonPressed();
        else
            quit();
    }

private:
    // Lower-case product name for render log lines ("mu-clid render: ...").
    juce::String renderName() const
    {
        return (config.muLinkName.isNotEmpty() ? config.muLinkName : juce::String ("mu")).toLowerCase();
    }

    // Build a fresh processor (skipping the user's saved default preset) and render it.
    int runRender (const mu_core::render_mode::ProductArgs& args)
    {
        const auto name = renderName();
        // Renders start from the factory state, and a --state session restores as a host would —
        // so the saved _default stays out for the whole (one-shot) render process.
        ProcessorBase::skipAutoLoadDefault = true;
        // Built as a Standalone (like the real window) so wrapperType-dependent transport code
        // takes the standalone path, not the "in a host with no playhead" one.
        auto processor = juce::createPluginFilterOfType (juce::AudioProcessor::wrapperType_Standalone);

        auto* proc = dynamic_cast<ProcessorBase*> (processor.get());
        if (proc == nullptr)
        {
            mu_core::render_mode::reportError (name.toRawUTF8(), "the plugin is not a mu-family processor");
            return 4;
        }
        prepareRender (*proc, args);
        return mu_core::render_mode::runProduct (*proc, args, name.toRawUTF8(), renderPlaysByDefault (args));
    }

    // Bounce to WAV: renders `live`'s current state offline (a fresh processor seeded from its session, the way a host restores
    // one), with the transport stopped after `seconds` so FX tails ring into the tail. Runs on the calling (message) thread.
    // Returns an empty string on success, else the error.
    juce::String runBounce (ProcessorBase& live, const ProcessorBase::BounceSettings& s)
    {
        juce::MemoryBlock session;
        live.getStateInformation (session);

        const bool wasPlaying = live.isInternalPlaying();
        if (wasPlaying) live.toggleInternalPlay();   // the live transport pauses for the render
        auto resume = [&] { if (wasPlaying && ! live.isInternalPlaying()) live.toggleInternalPlay(); };

        const bool prevSkip = ProcessorBase::skipAutoLoadDefault;
        ProcessorBase::skipAutoLoadDefault = true;   // the render starts from the session below, not the saved default preset
        auto processor = juce::createPluginFilterOfType (juce::AudioProcessor::wrapperType_Standalone);
        ProcessorBase::skipAutoLoadDefault = prevSkip;

        auto* proc = dynamic_cast<ProcessorBase*> (processor.get());
        if (proc == nullptr) { resume(); return "The sound engine could not be created for the render."; }

        mu_core::render_mode::ProductArgs args;
        args.valid         = true;
        args.outputWav     = s.file;
        args.seconds       = juce::jlimit (0.05, 600.0, s.seconds + s.tailSeconds);
        args.sampleRate    = juce::jlimit (8000.0, 192000.0, s.sampleRate);
        args.blockSize     = 512;
        args.play          = 1;
        args.stopAtSeconds = juce::jlimit (0.0, args.seconds, s.seconds);
        args.stateData     = std::move (session);
        prepareRender (*proc, args);

        const int code = mu_core::render_mode::runProduct (*proc, args, renderName().toRawUTF8(), true);
        processor.reset();
        resume();
        return code == 0 ? juce::String() : "The WAV could not be written to " + s.file.getFullPathName();
    }

    Config config;
    juce::ApplicationProperties             appProperties;
    mu_core::ControlHost                    controlHost;
    std::unique_ptr<CloseConfirmWindow>     mainWindow;
    std::unique_ptr<mu_link::MuLinkBridge>  muLinkBridge;
};

} // namespace mu_standalone
