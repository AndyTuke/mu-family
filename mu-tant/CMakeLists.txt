# mu-tant — wavetable drone synth.
#
# Builds Standalone + VST3 + CLAP (Debug and Release). Release deploy to the
# OneDrive tester share is guarded by MUFAMILY_DEPLOY_TESTERS (OFF by default).
# Plugin-specific sources live under Source/; shared audio/UI/ProcessorBase come
# from mu-core via the link.

# Binary resources (logo PNG — mirrors mu-clid's pattern).
juce_add_binary_data(mu-tant-resources
    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/mu-tant.png"
)

# ── mu-tant-layer — the Pattern layer type as a library (docs/mu-tronic/design.md 2.5) ──
# The product's own Source/ folders, no move: Audio/ Sequencer/ Modulation/ Persistence/ and UI/ (without the
# app's SettingsOverlay). INTERFACE, like mu-core, so its sources compile in each consumer's target. The engine
# side is the target's sources; the layer's UI content is MU_TANT_LAYER_UI_SOURCES, which a GUI consumer adds
# (a console test target has none of the mu-core UI it needs). A host of the Pattern type (this app, mu-Tronic)
# links it beside mu-core; tests/scripts/check-layer-boundary.ps1 keeps it free of Plugin/ and License/.
add_library(mu-tant-layer INTERFACE)
target_sources(mu-tant-layer INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/Persistence/PatternParams.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/Sequencer/Pattern.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/Sequencer/GatePattern.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/Audio/SynthVoice.cpp"
)
target_include_directories(mu-tant-layer INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/Source")
set(MU_TANT_LAYER_UI_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/UI/PatternContent.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/UI/GatingDesigner.cpp")
# Also visible to the sibling directories added after this one (mu-Tronic hosts the layer types).
set(MU_TANT_LAYER_UI_SOURCES "${MU_TANT_LAYER_UI_SOURCES}" PARENT_SCOPE)

# ── mu-Tant — Standalone + VST3 + CLAP ──────────────────────────────────────
juce_add_plugin(mu-tant
    COMPANY_NAME "Transwarp Development Project"
    BUNDLE_ID "com.transwarp.mu-tant"
    PLUGIN_MANUFACTURER_CODE TDP1
    PLUGIN_CODE MTnt
    FORMATS VST3 Standalone ${MUFAMILY_AU_FORMAT}   # AU on macOS only (family rule)
    PRODUCT_NAME "mu-Tant"
    PLUGIN_NAME  "μ-Tant"
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    VERSION         "${MUFAMILY_PLUGIN_VERSION}"
    COMPANY_COPYRIGHT "${MUFAMILY_COPYRIGHT}"
    ICON_BIG   "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon.png"
    ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon.png"
)

# Generate a custom Windows VERSIONINFO RC that uses μ-Tant (Greek mu) in the file
# description. Windows-only — the .rc + JUCE's `<target>_rc_lib` resource target only exist
# on Windows. configure_file runs at configure time; the embedded version number is the
# configure-time build number (accurate after a fresh cmake -B build).
if(WIN32)
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/versioninfo.rc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/versioninfo.rc"
        @ONLY
        NEWLINE_STYLE CRLF   # RC compiler expects CRLF on Windows
    )
    target_compile_definitions(mu-tant        PRIVATE "JUCE_USER_DEFINED_RC_FILE=\"${CMAKE_CURRENT_BINARY_DIR}/versioninfo.rc\"")
    target_compile_definitions(mu-tant_rc_lib PRIVATE "JUCE_USER_DEFINED_RC_FILE=\"${CMAKE_CURRENT_BINARY_DIR}/versioninfo.rc\"")
endif()

target_sources(mu-tant
    PRIVATE
        Source/Plugin/PluginProcessor.cpp
        Source/Plugin/PluginProcessor_APVTS.cpp
        Source/Plugin/PluginProcessor_Preset.cpp
        Source/Plugin/PluginEditor.cpp
        Source/UI/SettingsOverlay.cpp
        ${MU_TANT_LAYER_UI_SOURCES}   # the layer's UI content (mu-tant-layer)
        # Offline-license verifier lives in mu-core (shared); compiled here + monocypher.c.
        "${CMAKE_SOURCE_DIR}/mu-core/License/LicenseManager.cpp"
        "${CMAKE_SOURCE_DIR}/mu-core/License/LemonSqueezyClient.cpp"
        "${CMAKE_SOURCE_DIR}/mu-core/License/OnlineActivation.cpp"
        "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher/monocypher.c"
)

# Silence MSVC C4244 in vendored monocypher (benign u64→u32 narrowing in its Argon2
# block-index math) at the build level — keeps our /W4 build warning-clean without
# patching the vendor file. Mirrors mu-clid's handling; directory-scoped to mu-tant.
if(MSVC)
    set_source_files_properties(
        "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher/monocypher.c"
        PROPERTIES COMPILE_OPTIONS "/wd4244")
endif()

target_include_directories(mu-tant
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/Source"
    SYSTEM PRIVATE
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
)

target_compile_definitions(mu-tant
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
)

# The one compiled mu-core library (mu-core/CMakeLists.txt); this product's counts are its kLimits constant.
target_link_libraries(mu-tant
    PRIVATE
        mu-tant-layer
        mu-core-lib
        mu-tant-resources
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

# Custom standalone app — shows the shared "Close μ-Tant?" confirmation on quit
# (mirrors mu-clid). Compiled only into the Standalone target.
target_compile_definitions(mu-tant_Standalone PRIVATE JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1)
target_sources(mu-tant_Standalone PRIVATE
    Source/Plugin/StandaloneApp.cpp)

# Hardware controller support (mu-control) in this Standalone only; a no-op unless MUFAMILY_WITH_CONTROL is ON.
mu_control_attach(mu-tant_Standalone)
mu_asio_attach(mu-tant_Standalone)   # ASIO devices when -DMUFAMILY_WITH_ASIO=ON

# CLAP format via clap-juce-extensions (mirrors mu-clid). Creates mu-tant_CLAP.
clap_juce_extensions_plugin(TARGET mu-tant
    CLAP_ID "com.transwarp.mu-tant"
    CLAP_FEATURES instrument synthesizer)

# Family build-counter: depend on the shared increment target (defined in
# mu-clid/CMakeLists.txt) so mu-tant builds also tick the session counter.
# Without this, building only mu-tant would reuse a stale BuildNumber.h.
add_dependencies(mu-tant increment_build_number)
# Compile the freshly regenerated versioninfo.rc (post-increment number) so the Windows
# file-properties version matches the About panel / BuildNumber.h. The increment target
# (mu-clid/CMakeLists.txt) regenerates mu-tant's .rc; this orders the rc compile after it.
if(WIN32)
    add_dependencies(mu-tant_rc_lib increment_build_number)
endif()

# ── Deploy Release artifacts to the tester drop folder ──────────────────────
# Mirrors mu-clid's deploy pattern. Guarded by MUFAMILY_DEPLOY_TESTERS (OFF by
# default). See root CMakeLists.txt.
if(MUFAMILY_DEPLOY_TESTERS)
add_custom_command(TARGET mu-tant_Standalone POST_BUILD
    COMMAND "${CMAKE_COMMAND}"
            "-DCONFIG=$<CONFIG>"
            "-DSTANDALONE=$<TARGET_FILE:mu-tant_Standalone>"
            "-DVST3_BUNDLE=${CMAKE_BINARY_DIR}/mu-tant/mu-tant_artefacts/$<CONFIG>/VST3/mu-Tant.vst3"
            "-DCLAP_FILE=${CMAKE_BINARY_DIR}/mu-tant/mu-tant_artefacts/$<CONFIG>/CLAP/mu-Tant.clap"
            "-DDIST_WIN=${MUFAMILY_WIN_DIST}"
            "-DPRODUCT_FILENAME=mu-Tant"
            -P "${CMAKE_SOURCE_DIR}/cmake/DeployRelease.cmake"
    COMMENT "Deploying mu-Tant Release artifacts to OneDrive (Debug skipped)"
    VERBATIM
)
endif()

# Keep deployed formats version-matched — Standalone waits for VST3 + CLAP.
add_dependencies(mu-tant_Standalone mu-tant_VST3 mu-tant_CLAP)

# Package mu-Tant Release zip in build/dist/ (Release only; script skips Debug silently).
add_custom_command(TARGET mu-tant_Standalone POST_BUILD
    COMMAND "${CMAKE_COMMAND}"
            "-DCONFIG=$<CONFIG>"
            "-DPRODUCT=mu-Tant"
            "-DVST3_BUNDLE=${CMAKE_BINARY_DIR}/mu-tant/mu-tant_artefacts/$<CONFIG>/VST3/mu-Tant.vst3"
            "-DCLAP_FILE=${CMAKE_BINARY_DIR}/mu-tant/mu-tant_artefacts/$<CONFIG>/CLAP/mu-Tant.clap"
            "-DSTANDALONE=$<TARGET_FILE:mu-tant_Standalone>"
            "-DDIST_DIR=${CMAKE_BINARY_DIR}/dist"
            "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
            -P "${CMAKE_SOURCE_DIR}/cmake/PackageRelease.cmake"
    COMMENT "Packaging mu-Tant Release zip"
    VERBATIM
)

# ── mu-tant-tests — console UnitTests over the new synth DSP ─────────────────
# Tests only mu-tant's self-contained DSP (Scales + WavetableOscillator +
# WavetableBank) — no mu-core deps needed. EXCLUDE_FROM_ALL like mu-clid-tests.
include("${CMAKE_SOURCE_DIR}/mu-core/cmake/ProcessorTestSources.cmake")
juce_add_console_app(mu-tant-tests PRODUCT_NAME "mu-tant-tests")

target_sources(mu-tant-tests PRIVATE
    Source/Tests/TestMain.cpp
    Source/Tests/SynthDSPTests.cpp
    Source/Tests/ModulatorTests.cpp
    Source/Tests/GatingDesignerTests.cpp
    Source/Tests/GatePatternTests.cpp
    Source/Tests/PatternTests.cpp
    Source/Tests/GateStageTests.cpp
    Source/Tests/InsertStageTests.cpp
    Source/Tests/ScalesTests.cpp
    Source/Tests/ControlSequenceTests.cpp
    Source/Tests/SwitchClickTests.cpp   # levels, tables, cross-mod switches and Note mode do not click
    Source/Tests/SynthVoiceTests.cpp
    Source/Tests/PerSampleCostTests.cpp   # perf probe (mu-tant-perf, run by name): gate and idle-noise per-sample costs
    Source/Tests/MuTantPersistTests.cpp
    Source/Tests/PresetRoundTripTests.cpp  # gate serialise round-trip + tool ops
    Source/Tests/ApvtsLayoutTests.cpp      # real createParameterLayout coverage
    Source/Tests/SendFXSmokeTests.cpp      # FX-slot DSP smoke, ported from mu-clid
    Source/Tests/PluginTransportTests.cpp  # host-playhead→gate contract (gate follows host transport)
    Source/Tests/HotSwapBoundaryTests.cpp  # hot-swap boundary predicates + stager handshake
    Source/Tests/NoDemoCapsTests.cpp      # unlicensed is fully functional: 8 voices, long gates, saves
    Source/Tests/ProcessorSeamTests.cpp    # the real PluginProcessor, headless (ScopedStorageRoot, worker-thread processBlock)
    Source/Tests/SoakTests.cpp   # random parameters, notes and state restores against a rendering audio thread (Tests/ParamSoak.h)
    Source/Tests/FrozenBaselineTests.cpp   # frozen parameter manifest + compat corpus on the real processor
    Source/Tests/LegacyReverbDecayTests.cpp   # files saved before the reverb Decay knob keep their old Decay
    Source/Tests/NudgeInputTests.cpp       # shared mu-core NudgeInput: whole numbers and the BPM decimals mode
    Source/Tests/ClipLaunchTests.cpp   # clip store / launch on the real processor
    Source/Tests/SysExScanTests.cpp
    Source/Tests/ExtractionPinTests.cpp   # pins: Note mode, retire fade and its stale tail, structural edit, oversize
    Source/Tests/PatternLayerRecordTests.cpp   # the Pattern stream through the real processor (Tests/PatternLayerFixture.h)
    Source/Tests/ModHoldTests.cpp   # C12: a matrix-lock miss holds the last modulated values
    Source/Tests/RetireIsolationTests.cpp   # C3: a retiring Pattern reads only its snapshot (the twin test)
    Source/Tests/PatternToneModTests.cpp   # a smooth Semi modulator moves in scale degrees (the Pattern path)
    Source/UI/GatingDesigner.cpp
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/Wavetable/WavetableBank.cpp"
    # Editor-free APVTS layout factory — lets the ApvtsLayout test exercise the
    # real createParameterLayout() without pulling in PluginEditor/UI.
    Source/Plugin/PluginProcessor_APVTS.cpp
    # The real PluginProcessor, built headless (createEditor lives in PluginEditor.cpp, not linked) and
    # its licence glue, so tests construct the product class itself (see ProcessorTestSources.cmake).
    Source/Plugin/PluginProcessor.cpp
    Source/Plugin/PluginProcessor_Preset.cpp
    "${CMAKE_SOURCE_DIR}/mu-core/License/LicenseManager.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/License/LemonSqueezyClient.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/License/OnlineActivation.cpp"
    "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher/monocypher.c"
    # The mu-core .cpps behind ProcessorBase (the console target can't link mu-core directly).
    ${MU_CORE_PROCESSOR_TEST_SOURCES}
)

target_compile_features(mu-tant-tests PRIVATE cxx_std_17)

target_include_directories(mu-tant-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Source"
    "${CMAKE_SOURCE_DIR}/mu-core"
    SYSTEM
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/monocypher"   # LicenseManager
)

target_link_libraries(mu-tant-tests PRIVATE mu-core-assets
    mu-tant-layer
    juce::juce_core
    juce::juce_audio_basics
    juce::juce_audio_processors    # APVTS + AudioProcessor for the layout coverage test
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_dsp                 # MultiModeFilter + WavetableBank mip FFT
    juce::juce_audio_formats       # WavetableBank WAV loader + WAV-loader test
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(mu-tant-tests PRIVATE JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)

# Built as part of ALL_BUILD from day 1 — mu-tant's DSP changes get caught
# every build, matching mu-clid's full-coverage discipline.
add_dependencies(mu-tant mu-tant-tests)

# ── mu-tant-layer-tests — the layer with no processor (extraction-plan 4.1) ──
# Compiled from mu-tant-layer, mu-core's layer-side sources and the test alone: no Plugin/ source, so a
# layer that secretly needed the processor fails to link. It renders a Pattern from hand-built RenderContexts
# and compares with the stream mu-tant-tests records through the real processor (Tests/PatternLayerFixture.h).
juce_add_console_app(mu-tant-layer-tests PRODUCT_NAME "mu-tant-layer-tests")

target_sources(mu-tant-layer-tests PRIVATE
    Source/Tests/TestMain.cpp
    Source/Tests/LayerLibraryTests.cpp
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/Wavetable/WavetableBank.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/InsertProcessor.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Audio/MultiModeFilter.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Modulation/ModulationMatrix.cpp"
    "${CMAKE_SOURCE_DIR}/mu-core/Sequencer/ControlSequence.cpp"
)

target_compile_features(mu-tant-layer-tests PRIVATE cxx_std_17)

target_include_directories(mu-tant-layer-tests PRIVATE
    "${CMAKE_SOURCE_DIR}/mu-core"
    SYSTEM
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
)

target_link_libraries(mu-tant-layer-tests PRIVATE
    mu-tant-layer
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

target_compile_definitions(mu-tant-layer-tests PRIVATE JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)

add_dependencies(mu-tant mu-tant-layer-tests)

# ── mu-tant-wavetable-gen — offline tool that writes the factory wavetable .wav set ──
# Self-contained (no mu-core/plugin deps). EXCLUDE_FROM_ALL — built + run on demand:
#   cmake --build build --config Release --target mu-tant-wavetable-gen
#   <exe> "D:/OneDrive/Documents/TDP/muTant/Wavetables"
juce_add_console_app(mu-tant-wavetable-gen PRODUCT_NAME "mu-tant-wavetable-gen")
target_sources(mu-tant-wavetable-gen PRIVATE
    "${CMAKE_SOURCE_DIR}/tools/wavetable-gen/WavetableGen.cpp")
target_compile_features(mu-tant-wavetable-gen PRIVATE cxx_std_17)
target_link_libraries(mu-tant-wavetable-gen PRIVATE
    juce::juce_core
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
target_compile_definitions(mu-tant-wavetable-gen PRIVATE JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)
set_target_properties(mu-tant-wavetable-gen PROPERTIES EXCLUDE_FROM_ALL TRUE)

# The JUCE modules come from the one shared mu-juce library.
mu_use_shared_juce()
