# mu-on — μ-family groove sequencer.
#
# A 909-style step sequencer with four fixed instrument channels: Kick (synth),
# Bass (deep synth), Hat (sample), Snare (sample). Built on the shared platform
# (ProcessorBase + MixerEngine + FXChain + the shared editor shell / sidebar /
# mixer); the bass↔kick side-chain ducking is the shared MixerEngine's
# channel-to-channel sidechain, so it's wiring + defaults, not new DSP.

# ── mu-on-layer — the Track layer types as a library (docs/mu-tronic/design.md 2.5) ──
# The product's own Source/ folders, no move: Audio/ Sequencer/ Modulation/ Persistence/ and UI/ (without the
# app's SettingsOverlay). INTERFACE, like mu-core, so its sources compile in each consumer's target. The engine
# side is the target's sources; the layer's UI content is MU_ON_LAYER_UI_SOURCES, which a GUI consumer adds
# (a console test target has none of the mu-core UI it needs). A host of the five Track types (this app,
# mu-Tronic) links it beside mu-core; tests/scripts/check-layer-boundary.ps1 keeps it free of Plugin/ and License/.
add_library(mu-on-layer INTERFACE)
target_sources(mu-on-layer INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/Persistence/TrackParams.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/Sequencer/Track.cpp"
)
target_include_directories(mu-on-layer INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/Source")
set(MU_ON_LAYER_UI_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/UI/StepPager.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/UI/StepRows.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/UI/TrackStepRow.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/UI/TrackContent.cpp")
# Also visible to the sibling directories added after this one (mu-Tronic hosts the layer types).
set(MU_ON_LAYER_UI_SOURCES "${MU_ON_LAYER_UI_SOURCES}" PARENT_SCOPE)

# ── mu-On — Standalone + VST3 + CLAP (+ AU on macOS) ────────────────────────
juce_add_plugin(mu-on
    COMPANY_NAME "Transwarp Development Project"
    BUNDLE_ID "com.transwarp.mu-on"
    PLUGIN_MANUFACTURER_CODE TDP1
    PLUGIN_CODE MuOn
    FORMATS VST3 Standalone ${MUFAMILY_AU_FORMAT}   # AU on macOS only (family rule)
    PRODUCT_NAME "mu-On"
    PLUGIN_NAME  "μ-On"
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    VERSION         "${MUFAMILY_PRE_PLUGIN_VERSION}"   # pre-release 0.1 line
    COMPANY_COPYRIGHT "${MUFAMILY_COPYRIGHT}"
    ICON_BIG   "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon.png"
    ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon.png"
)

target_sources(mu-on
    PRIVATE
        Source/Plugin/PluginProcessor.cpp
        Source/Plugin/PluginProcessor_Preset.cpp
        Source/Plugin/PluginEditor.cpp
        ${MU_ON_LAYER_UI_SOURCES}   # the layer's UI content (mu-on-layer)
        # Offline-license verifier + online activation live in mu-core (shared); compiled here + monocypher.c.
        "${CMAKE_SOURCE_DIR}/mu-core/License/LicenseManager.cpp"
        "${CMAKE_SOURCE_DIR}/mu-core/License/LemonSqueezyClient.cpp"
        "${CMAKE_SOURCE_DIR}/mu-core/License/OnlineActivation.cpp"
        "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher/monocypher.c"
)

# monocypher is vendored third-party crypto; silence its benign MSVC C4244 at the build level.
if(MSVC)
    set_source_files_properties(
        "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher/monocypher.c"
        PROPERTIES COMPILE_OPTIONS "/wd4244")
endif()

target_include_directories(mu-on
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/Source"
    SYSTEM PRIVATE
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher"   # LicenseManager
)

target_compile_definitions(mu-on
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
)

# The one compiled mu-core library (mu-core/CMakeLists.txt); this product's counts are its kLimits constant.
target_link_libraries(mu-on
    PRIVATE
        mu-on-layer
        mu-core-lib
        juce::juce_audio_utils
        juce::juce_dsp
        juce::juce_gui_basics
        juce::juce_gui_extra
        juce::juce_audio_formats
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

# Custom standalone app — shared "Close μ-On?" confirmation on quit (mirrors
# mu-clid / mu-tant / mu-toni). Compiled only into the Standalone target.
target_compile_definitions(mu-on_Standalone PRIVATE JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1)
target_sources(mu-on_Standalone PRIVATE
    Source/Plugin/StandaloneApp.cpp)

# Hardware controller support (mu-control) in this Standalone only; a no-op unless MUFAMILY_WITH_CONTROL is ON.
mu_control_attach(mu-on_Standalone)
mu_asio_attach(mu-on_Standalone)   # ASIO devices when -DMUFAMILY_WITH_ASIO=ON

# CLAP format via clap-juce-extensions (mirrors the family). Creates mu-on_CLAP.
clap_juce_extensions_plugin(TARGET mu-on
    CLAP_ID "com.transwarp.mu-on"
    CLAP_FEATURES instrument drum-machine sequencer)

# Family build-counter (shared increment target defined in mu-clid/CMakeLists.txt).
add_dependencies(mu-on increment_build_number)

# Custom Windows VERSIONINFO with the full four-part family version (JUCE's generated .rc
# can't take x.y.0.N and falls back to 1.0.0). Configured now, then regenerated by the
# increment target each build so file properties match the About panel.
if(WIN32)
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/versioninfo.rc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/versioninfo.rc"
        @ONLY
        NEWLINE_STYLE CRLF   # RC compiler expects CRLF on Windows
    )
    target_compile_definitions(mu-on        PRIVATE "JUCE_USER_DEFINED_RC_FILE=\"${CMAKE_CURRENT_BINARY_DIR}/versioninfo.rc\"")
    target_compile_definitions(mu-on_rc_lib PRIVATE "JUCE_USER_DEFINED_RC_FILE=\"${CMAKE_CURRENT_BINARY_DIR}/versioninfo.rc\"")
    add_dependencies(mu-on_rc_lib increment_build_number)
endif()

# ── Deploy Release artifacts to the tester drop folder ──────────────────────
# Mirrors mu-tant's deploy pattern. Guarded by MUFAMILY_DEPLOY_TESTERS (OFF by default).
if(MUFAMILY_DEPLOY_TESTERS)
add_custom_command(TARGET mu-on_Standalone POST_BUILD
    COMMAND "${CMAKE_COMMAND}"
            "-DCONFIG=$<CONFIG>"
            "-DSTANDALONE=$<TARGET_FILE:mu-on_Standalone>"
            "-DVST3_BUNDLE=${CMAKE_BINARY_DIR}/mu-on/mu-on_artefacts/$<CONFIG>/VST3/mu-On.vst3"
            "-DCLAP_FILE=${CMAKE_BINARY_DIR}/mu-on/mu-on_artefacts/$<CONFIG>/CLAP/mu-On.clap"
            "-DDIST_WIN=${MUFAMILY_WIN_DIST}"
            "-DPRODUCT_FILENAME=mu-On"
            -P "${CMAKE_SOURCE_DIR}/cmake/DeployRelease.cmake"
    COMMENT "Deploying mu-On Release artifacts to OneDrive (Debug skipped)"
    VERBATIM
)
endif()

# ── mu-on-tests — console UnitTests ─────────────────────────────────────────
# Built as part of ALL_BUILD (mirrors mu-tant-tests / mu-toni-tests: small + local).
include("${CMAKE_SOURCE_DIR}/mu-core/cmake/ProcessorTestSources.cmake")
juce_add_console_app(mu-on-tests PRODUCT_NAME "mu-on-tests")

target_sources(mu-on-tests PRIVATE
    Source/Tests/TestMain.cpp
    Source/Tests/ApvtsLayoutTests.cpp
    Source/Tests/SequencerTests.cpp
    Source/Tests/GrooveSequencer.cpp   # the whole-grid clock the sequencer tests drive (test support)
    Source/Tests/EngineTests.cpp
    Source/Tests/FmPercEngineTests.cpp   # FM Perc voice: silence, tails, extremes, latching, tuning, listening WAVs, CPU
    Source/Tests/ModulationTests.cpp
    Source/Tests/PresetTests.cpp
    Source/Tests/SlotStateTests.cpp
    Source/Tests/ProcessorSeamTests.cpp  # the real PluginProcessor, headless (layer ownership)
    Source/Tests/SoakTests.cpp   # random parameters, notes and state restores against a rendering audio thread (Tests/ParamSoak.h)
    Source/Tests/FrozenBaselineTests.cpp   # frozen parameter manifest + compat corpus on the real processor
    Source/Tests/LegacyReverbDecayTests.cpp   # files saved before the reverb Decay knob keep their old Decay
    Source/Tests/PrefixMigrationTests.cpp   # data saved before the k/b/h/s/r -> t{N} id-prefix rename still loads
    Source/Tests/TrackTypesTests.cpp   # the five layer types over the one Track class
    Source/Tests/TrackRenderTests.cpp   # Track::render: every engine, the Rumble's peer source, the engine swap, the Rumble's tail
    Source/Tests/TrackSlotHostTests.cpp   # the Track types in a typed-slot host: lock, completeSetup, Fade tails, the typed preset folder
    Source/Tests/EngineMigrationTests.cpp   # five-lane states and track presets load as engine-qualified layers
    Source/Tests/ClipLaunchTests.cpp   # clip store / launch on the real processor
    Source/Tests/ModArcTests.cpp   # every mod target publishes its live value for the knob arcs
    Source/Tests/ExtractionPinTests.cpp   # pins: per-engine sound, swing/accent, Rumble source, sidechain, stop edge, edits, oversize
    Source/Tests/TrackLayerRecordTests.cpp   # the Track streams through the real processor (Tests/TrackLayerFixture.h)
    Source/Tests/BassTieTests.cpp   # Bass gate, release, tied steps and the step row tie flag
    Source/Tests/ClickTests.cpp   # wave, drive, retrigger, envelope, Stop, engine and insert changes do not click
    Source/Tests/ChordTests.cpp   # Chord voicing, the Chord engine and a step's chord data
    Source/Tests/StepPagingTests.cpp   # step row paging, Length and the page-edge tie the paged Steps grid rests on
    Source/Tests/StepLoopBarsTests.cpp   # a step's loop: Length in bars and the Bars it plays in
    Source/Tests/StepCopyTests.cpp   # copy / move a whole step (grid drag)
    Source/Tests/StepConditionTests.cpp   # a step's condition: Always, Fill, Pre, NotPre
    Source/Tests/StepLockTests.cpp   # step parameter locks: the set, the row and its saved form, a Track applying and holding a lock
    Source/Tests/LayerClockTests.cpp
    Source/Tests/LayerClockTrackTests.cpp   # the layer clock and p-locks through a real Track   # the layer clock: speed, length, play mode, reset
    Source/Tests/StepRepeatTests.cpp   # a step's repeats, Level and Fade
    # The real PluginProcessor, built headless (createEditor lives in PluginEditor.cpp, not linked).
    Source/Plugin/PluginProcessor.cpp
    Source/Plugin/PluginProcessor_Preset.cpp
    "${CMAKE_SOURCE_DIR}/mu-core/License/LicenseManager.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/License/LemonSqueezyClient.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/License/OnlineActivation.cpp"
    "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher/monocypher.c"
    # The mu-core .cpps behind ProcessorBase (the console target can't link mu-core directly).
    ${MU_CORE_PROCESSOR_TEST_SOURCES}
)

target_compile_features(mu-on-tests PRIVATE cxx_std_17)

target_include_directories(mu-on-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Source"
    "${CMAKE_SOURCE_DIR}/mu-core"
    SYSTEM
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"   # ReverbSlot
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher"   # LicenseManager
)

target_link_libraries(mu-on-tests PRIVATE mu-core-assets
    mu-on-layer
    juce::juce_core
    juce::juce_audio_basics
    juce::juce_audio_processors
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_dsp
    juce::juce_audio_formats   # SamplePlayer
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(mu-on-tests PRIVATE JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0
    MU_ON_FACTORY_TRACKS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/factory/Tracks")   # the FM Perc factory presets the preset test reads

add_dependencies(mu-on mu-on-tests)

# ── mu-on-layer-tests — the layer with no processor (extraction-plan 4.1) ──
# Compiled from mu-on-layer, mu-core's layer-side sources and the test alone: no Plugin/ source, so a
# layer that secretly needed the processor fails to link. It renders two Tracks (a Bass and a Rumble on it)
# from hand-built RenderContexts and compares with the streams mu-on-tests records through the real
# processor (Tests/TrackLayerFixture.h).
juce_add_console_app(mu-on-layer-tests PRODUCT_NAME "mu-on-layer-tests")

target_sources(mu-on-layer-tests PRIVATE
    Source/Tests/TestMain.cpp
    Source/Tests/LayerLibraryTests.cpp
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/MultiModeFilter.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/SamplePlayer.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/FX/Slots/ReverbSlot.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/InsertProcessor.cpp"   # the Track's insert effect
    "${CMAKE_SOURCE_DIR}/mu-core/Modulation/ModulationMatrix.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Sequencer/ControlSequence.cpp"
)

target_compile_features(mu-on-layer-tests PRIVATE cxx_std_17)

target_include_directories(mu-on-layer-tests PRIVATE
    "${CMAKE_SOURCE_DIR}/mu-core"
    SYSTEM
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"   # ReverbSlot
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
)

target_link_libraries(mu-on-layer-tests PRIVATE
    mu-on-layer
    juce::juce_core
    juce::juce_audio_basics
    juce::juce_audio_processors
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_dsp
    juce::juce_audio_formats
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(mu-on-layer-tests PRIVATE JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)

add_dependencies(mu-on mu-on-layer-tests)

# The JUCE modules come from the one shared mu-juce library.
mu_use_shared_juce()
