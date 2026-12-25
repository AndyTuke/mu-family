# mu-toni — μ-family generative arpeggiator mono-synth (freeware).
#
# The target combines the product's arp + voice engine with the shared platform
# (ProcessorBase + MixerEngine + FXChain + the shared editor shell / sidebar /
# mixer). Shared audio/UI/ProcessorBase come from mu-core via the link.

# ── mu-toni-layer — the Arp layer type as a library (docs/mu-tronic/design.md 2.5) ──
# The product's own Source/ folders, no move: Audio/ Sequencer/ Modulation/ Persistence/ and UI/ (without the
# app's SettingsOverlay). INTERFACE, like mu-core, so its sources compile in each consumer's target. The engine
# side is the target's sources; the layer's UI content is MU_TONI_LAYER_UI_SOURCES, which a GUI consumer adds
# (a console test target has none of the mu-core UI it needs). A host of the Arp type (this app, mu-Tronic)
# links it beside mu-core; tests/scripts/check-layer-boundary.ps1 keeps it free of Plugin/ and License/.
add_library(mu-toni-layer INTERFACE)
target_sources(mu-toni-layer INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/Persistence/ArpParams.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/Sequencer/Arp.cpp"
)
target_include_directories(mu-toni-layer INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/Source")
set(MU_TONI_LAYER_UI_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/Source/UI/ArpContent.cpp")
# Also visible to the sibling directories added after this one (mu-Tronic hosts the Arp type).
set(MU_TONI_LAYER_UI_SOURCES "${MU_TONI_LAYER_UI_SOURCES}" PARENT_SCOPE)

# ── mu-Toni — Standalone + VST3 + CLAP ──────────────────────────────────────
juce_add_plugin(mu-toni
    COMPANY_NAME "Transwarp Development Project"
    BUNDLE_ID "com.transwarp.mu-toni"
    PLUGIN_MANUFACTURER_CODE TDP1
    PLUGIN_CODE MTni
    FORMATS VST3 Standalone ${MUFAMILY_AU_FORMAT}   # AU on macOS only (family rule)
    PRODUCT_NAME "mu-Toni"
    PLUGIN_NAME  "μ-Toni"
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

target_sources(mu-toni
    PRIVATE
        Source/Plugin/PluginProcessor.cpp
        Source/Plugin/PluginProcessor_Preset.cpp
        Source/Plugin/PluginEditor.cpp
        Source/UI/SettingsOverlay.cpp
        ${MU_TONI_LAYER_UI_SOURCES}   # the layer's UI content (mu-toni-layer)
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

target_include_directories(mu-toni
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/Source"
    SYSTEM PRIVATE
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher"   # LicenseManager
)

target_compile_definitions(mu-toni
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
)

# The one compiled mu-core library (mu-core/CMakeLists.txt); this product's counts are its kLimits constant.
target_link_libraries(mu-toni
    PRIVATE
        mu-toni-layer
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

# Custom standalone app — shared "Close μ-Toni?" confirmation on quit (mirrors
# mu-clid / mu-tant). Compiled only into the Standalone target.
target_compile_definitions(mu-toni_Standalone PRIVATE JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1)
target_sources(mu-toni_Standalone PRIVATE
    Source/Plugin/StandaloneApp.cpp)

# Hardware controller support (mu-control) in this Standalone only; a no-op unless MUFAMILY_WITH_CONTROL is ON.
mu_control_attach(mu-toni_Standalone)
mu_asio_attach(mu-toni_Standalone)   # ASIO devices when -DMUFAMILY_WITH_ASIO=ON

# CLAP format via clap-juce-extensions (mirrors mu-clid / mu-tant). Creates mu-toni_CLAP.
clap_juce_extensions_plugin(TARGET mu-toni
    CLAP_ID "com.transwarp.mu-toni"
    CLAP_FEATURES instrument synthesizer)

# Family build-counter (shared increment target defined in mu-clid/CMakeLists.txt).
add_dependencies(mu-toni increment_build_number)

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
    target_compile_definitions(mu-toni        PRIVATE "JUCE_USER_DEFINED_RC_FILE=\"${CMAKE_CURRENT_BINARY_DIR}/versioninfo.rc\"")
    target_compile_definitions(mu-toni_rc_lib PRIVATE "JUCE_USER_DEFINED_RC_FILE=\"${CMAKE_CURRENT_BINARY_DIR}/versioninfo.rc\"")
    add_dependencies(mu-toni_rc_lib increment_build_number)
endif()

# ── Deploy Release artifacts to the tester drop folder ──────────────────────
# Mirrors mu-tant's deploy pattern. Guarded by MUFAMILY_DEPLOY_TESTERS (OFF by default).
if(MUFAMILY_DEPLOY_TESTERS)
add_custom_command(TARGET mu-toni_Standalone POST_BUILD
    COMMAND "${CMAKE_COMMAND}"
            "-DCONFIG=$<CONFIG>"
            "-DSTANDALONE=$<TARGET_FILE:mu-toni_Standalone>"
            "-DVST3_BUNDLE=${CMAKE_BINARY_DIR}/mu-toni/mu-toni_artefacts/$<CONFIG>/VST3/mu-Toni.vst3"
            "-DCLAP_FILE=${CMAKE_BINARY_DIR}/mu-toni/mu-toni_artefacts/$<CONFIG>/CLAP/mu-Toni.clap"
            "-DDIST_WIN=${MUFAMILY_WIN_DIST}"
            "-DPRODUCT_FILENAME=mu-Toni"
            -P "${CMAKE_SOURCE_DIR}/cmake/DeployRelease.cmake"
    COMMENT "Deploying mu-Toni Release artifacts to OneDrive (Debug skipped)"
    VERBATIM
)
endif()

# ── mu-toni-tests — console UnitTests ───────────────────────────────────────
# Built as part of ALL_BUILD (mirrors mu-tant-tests: small + local, not a tester
# deploy, so building every build is cheap — the speed concession that keeps
# mu-clid-tests EXCLUDE_FROM_ALL doesn't apply here).
include("${CMAKE_SOURCE_DIR}/mu-core/cmake/ProcessorTestSources.cmake")
juce_add_console_app(mu-toni-tests PRODUCT_NAME "mu-toni-tests")

target_sources(mu-toni-tests PRIVATE
    Source/Tests/TestMain.cpp
    Source/Tests/ApvtsLayoutTests.cpp
    Source/Tests/ArpSequencerTests.cpp   # T1 — arp engine (Sequencer/ArpSequencer.h)
    Source/Tests/SwitchClickTests.cpp   # levels and cross-mod switches do not click
    Source/Tests/ToniVoiceTests.cpp     # T2 — wavetable voice + X-Mod render
    Source/Tests/ArpRunnerTests.cpp     # T3 — arp step timing (beat grid / MIDI trigger)
    Source/Tests/ProcessorSeamTests.cpp  # the real PluginProcessor, headless (layer ownership)
    Source/Tests/SoakTests.cpp   # random parameters, notes and state restores against a rendering audio thread (Tests/ParamSoak.h)
    Source/Tests/FrozenBaselineTests.cpp   # frozen parameter manifest + compat corpus on the real processor
    Source/Tests/LegacyReverbDecayTests.cpp   # files saved before the reverb Decay knob keep their old Decay
    Source/Tests/LayerCountPersistTests.cpp   # layer count default / persistence / add-remove-swap carry
    Source/Tests/PrefixMigrationTests.cpp   # data saved before the v -> a id-prefix rename still loads
    Source/Tests/ClipLaunchTests.cpp   # clip store / launch on the real processor
    Source/Tests/FxTailTests.cpp   # a full-preset commit keeps the FX tail
    Source/Tests/ModArcTests.cpp   # every mod target publishes its live value for the knob arcs
    Source/Tests/StepPatternTests.cpp   # step pattern: rests, Legato tie end, defaults
    Source/Tests/LayerPinTests.cpp
    Source/Tests/HeldKeyTests.cpp   # held keys across edits, unrendered blocks and count changes
    Source/Tests/ArpLayerRecordTests.cpp   # the Arp stream through the real processor (Tests/ArpLayerFixture.h)
    # The real PluginProcessor, built headless (createEditor lives in PluginEditor.cpp, not linked).
    Source/Plugin/PluginProcessor.cpp
    Source/Plugin/PluginProcessor_Preset.cpp
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/Wavetable/WavetableBank.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/License/LicenseManager.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/License/LemonSqueezyClient.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/License/OnlineActivation.cpp"
    "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher/monocypher.c"
    # The mu-core .cpps behind ProcessorBase (the console target can't link mu-core directly).
    ${MU_CORE_PROCESSOR_TEST_SOURCES}
)

target_compile_features(mu-toni-tests PRIVATE cxx_std_17)

target_include_directories(mu-toni-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Source"
    "${CMAKE_SOURCE_DIR}/mu-core"
    SYSTEM
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"   # ReverbSlot
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher"   # LicenseManager
)

target_link_libraries(mu-toni-tests PRIVATE mu-core-assets
    mu-toni-layer
    juce::juce_core
    juce::juce_audio_basics
    juce::juce_audio_processors
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_dsp
    juce::juce_audio_formats   # WavetableBank WAV loader
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(mu-toni-tests PRIVATE JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)

add_dependencies(mu-toni mu-toni-tests)

# ── mu-toni-layer-tests — the layer with no processor (extraction-plan 4.1) ──
# Compiled from mu-toni-layer, mu-core's layer-side sources and the test alone: no Plugin/ source, so a
# layer that secretly needed the processor fails to link. It renders an Arp from hand-built RenderContexts
# and compares with the stream mu-toni-tests records through the real processor (Tests/ArpLayerFixture.h).
juce_add_console_app(mu-toni-layer-tests PRODUCT_NAME "mu-toni-layer-tests")

target_sources(mu-toni-layer-tests PRIVATE
    Source/Tests/TestMain.cpp
    Source/Tests/LayerLibraryTests.cpp
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/Wavetable/WavetableBank.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/InsertProcessor.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/MultiModeFilter.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Modulation/ModulationMatrix.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Sequencer/ControlSequence.cpp"
)

target_compile_features(mu-toni-layer-tests PRIVATE cxx_std_17)

target_include_directories(mu-toni-layer-tests PRIVATE
    "${CMAKE_SOURCE_DIR}/mu-core"
    SYSTEM
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
)

target_link_libraries(mu-toni-layer-tests PRIVATE
    mu-toni-layer
    juce::juce_core
    juce::juce_audio_basics
    juce::juce_audio_processors
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_dsp
    juce::juce_audio_formats   # WavetableBank WAV loader
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(mu-toni-layer-tests PRIVATE JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)

add_dependencies(mu-toni mu-toni-layer-tests)

# The JUCE modules come from the one shared mu-juce library.
mu_use_shared_juce()
