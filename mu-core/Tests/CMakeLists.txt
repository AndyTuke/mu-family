# mu-core-tests — console UnitTests for shared mu-core behaviour that needs no product
# (ProcessorCore host transport + layer access). Built as part of ALL_BUILD like the
# per-product test targets. Tests of shared mu-core code live here, not in a product.
#
# mu-core-tests-16 is the same executable built with MU_TEST_LAYERS=16 (the 16-layer host's capacity): one
# source list, one function, so the two can never drift apart (docs/mu-tronic/design.md 3.4).
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/ProcessorTestSources.cmake")

set(MU_CORE_TEST_SOURCES
    TestMain.cpp
    OnsetDetectorTests.cpp   # onset detection on synthetic loops (Analysis/OnsetDetector)
    LoopTempoTests.cpp   # the tempo guess from a loop's length (Analysis/LoopTempo.h)
    LoopLoaderTests.cpp   # loop decode, byte cap, errors and resampling (Audio/LoopLoader)
    VoiceDspTests.cpp   # equal-power pan, the per-voice state-variable filter and the age envelope (Audio/*.h)
    SpringReverbTests.cpp   # the spring-reverb engine (Audio/FX/Engines/SpringReverb.h)
    TapeSpringEchoTests.cpp   # the tape echo with the spring (Audio/FX/Engines/TapeSpringEcho.h)
    ActivationAndProgramChangeTests.cpp
    SamplePreviewTests.cpp
    EmbeddedSampleTests.cpp   # preset samples: FLAC round trip is sample-identical
    BypassSwapTests.cpp
    HostTransportPublishTests.cpp
    LayerRenderTests.cpp            # the layer render contract: driver, epoch, LayerBlock, time model
    RetireBinTests.cpp              # the shared retire bin and the retire isolation twin test
    LayerTypeSwapTests.cpp          # the layer type registry and setLayerType on a Published host
    LayerSwapPublishedTests.cpp     # swapLayers on a Published host: quiesce, strips, tails, rows, references
    LayerPagingTests.cpp            # the sidebar and the mixer page a host of more than one page of layers
    ../UI/LayerSidebar.cpp
    ../UI/SceneGrid.cpp
    ../UI/SidebarItem.cpp
    ../UI/MixerOverlay.cpp
    ../UI/FXRow.cpp
    ../UI/DelayRow.cpp
    LayerEquivalenceTests.cpp       # the useLayerRender equivalence harness on the fake host
    LayerContractFixtures.h
    LayerEquivalence.h
    LayerAccessTests.cpp
    ClipBankTests.cpp
    ProcessorLimitsTests.cpp        # runtime-count types: FlatArray, ProcessorLimits, ProcessorBase::getLimits
    SharedJuceNameTests.cpp         # the shared JUCE build: the accessibility name follows the product
    HeldNoteStackTests.cpp          # the shared held-key stack and its two overflow policies
    ClipLaunchTests.cpp
    ClipAutoSaveTests.cpp           # clip auto-save: settle, flush, skips, trackers
    LayerOwnershipTests.cpp
    RhythmAdoptDefaultsTests.cpp
    EuclideanGeneratorTests.cpp     # the textbook Bjorklund phase, pinned against Toussaint and the previous generator
    ../Sequencer/Rhythm.cpp
    ../Sequencer/HitGenerator.cpp
    ../Sequencer/EuclideanGenerator.cpp
    ScopedStorageRootTests.cpp
    ChannelStateResetTests.cpp
    BusRoutingTests.cpp             # group buses: assignment, sums, mute / solo, direct out (skipped without buses)
    BusSidechainTests.cpp           # group buses: legal sources, no loop, ducking, renumbering
    BusInsertTests.cpp              # group buses: the insert chain equals the layer insert, order, GR, no allocation
    BusStateResetTests.cpp          # group buses: copy / reset / swap and the parameter sync
    BusTestRig.h
    MixerStereoPeakTests.cpp
    AuditMinorsTests.cpp            # Layer reset locks, FX hand-off and sizing, NaN containment, activation worker
    MixerBlockValueTests.cpp
    NewInsertTests.cpp              # chorus, flanger, phaser, pitch delay, tremolo inserts
    FxMergeTests.cpp                # the shared Chorus / Flanger / Phaser: role flags, adapter vs core, hidden insert values, reset
    ThreeInsertsTests.cpp           # auto pan, gate, waveshaper inserts
    KeyScaleSelectorTests.cpp       # the shared key + scale selector and its APVTS attachment
    FiveInsertsTests.cpp            # comb, freq shift, formant, stutter, lo-fi inserts
    TapeSatTests.cpp                # the Tape Sat insert: even harmonics, highs compress first, head bump, aliasing, level, stability
    StatusRouteTests.cpp            # the status bar hard rule: a layer's content always reports to it
    SupportPromptPolicyTests.cpp
    UpdateCheckPolicyTests.cpp
    SettingsOverlayFitTests.cpp
    SettingsOverlayBackendTests.cpp
    AlgorithmNameTableTests.cpp
    BarPositionTests.cpp
    RhythmPlayStateTests.cpp
    StepFractionTests.cpp
    StepBoundaryWalkTests.cpp   # the in-block 1/16 boundary walk and its re-walk guard (Sequencer/StepBoundaryWalk.h)
    RhythmCircleStepTests.cpp
    HotSwapTests.cpp
    DeferredWorkTests.cpp
    FilterDSPSmokeTests.cpp
    FilterResponseTests.cpp         # measured filter responses: LP24 peak at cutoff, passbands, RBJ match, glide, type crossfade, NaN recovery
    InsertDSPSmokeTests.cpp
    PerSampleCostTests.cpp          # perf probe (mu-core-perf, run by name): compressor, phaser and tape-spring per-sample costs
    PerfProbe.h
    AliasMeasureTests.cpp           # logged alias measures: voice filter drive (plain vs ADAA), wavetable oscillator plain and under FM
    SpectralBehaviourTests.cpp      # Fold / SoftClip / HardClip level, Notch12 / Bp12 response, Vocoder, SSB image, Karplus pitch
    StereoParityTests.cpp           # identical L / R in gives identical L / R out while a parameter ramps
    VoiceClickTests.cpp             # VoiceEngine: retriggers, gains and sample swaps do not click
    EnvelopeReleaseTests.cpp        # mu_env::applyParameters and the VoiceEngine release tail
    FxAlgoSwitchTests.cpp           # eff_algo / rev_algo by automation pushes the knob values
    ReverbDecayTests.cpp            # reverb Decay presets, tail length, Size independence
    LegacyReverbDecayTests.cpp      # a state saved before the Decay knob loads its algorithm's old Decay
    LegacyInsertAlgoTests.cpp       # a legacy normalised insert-algorithm row keeps its algorithm after the list grew
    SmoothCurveTests.cpp            # the Smooth modulator curve passes through its anchors and never overshoots
    ParamRefreshQueueTests.cpp      # the allocation-free listener hand-off
    MidiRawTests.cpp                # raw-byte note tests and the allocation-free MIDI clock scan
    MidiClockSyncTests.cpp
    MidiControlTests.cpp
    ModulationMatrixTests.cpp
    Mp3FormatTests.cpp
    SendFXSmokeTests.cpp
    DelaySlotTests.cpp              # send Delay / Echo feedback Tone and Ping-Pong: open Tone unchanged, darkening, alternation, switch glide
    SidechainRemapTests.cpp
    TransportResolverTests.cpp
    UIScalingConsistencyTests.cpp
    MidiFullPresetMapTests.cpp
    PerformanceFileTests.cpp
    LiveStateTests.cpp
    ControlAttachmentTests.cpp
    ControllerShellTests.cpp
    SwapTimingTests.cpp
    LegacyPrefixTests.cpp
    SegmentControlTests.cpp
    FaderThumbGeometryTests.cpp
    BipolarSliderRowTests.cpp
    FaderThumbRenderTests.cpp
    ../UI/Components/BipolarSliderRow.cpp
    TransportBarTests.cpp
    MidiMapOverlayTests.cpp
    ShellChromeTests.cpp            # includes the resizable window: scale steps, UI-size floor, plug-in stretch, saved size
    RowLayoutTests.cpp              # shareRowWidth / centreBlock (UI/Components/RowLayout.h)
    PerformanceModeShellTests.cpp
    ClipStripTests.cpp
    SceneGridTests.cpp
    LayerHeaderNotesInTests.cpp
    StatusBarCpuTests.cpp
    StepEditorTests.cpp
    ../UI/ClipStrip.cpp
    ../UI/RhythmCircle.cpp
    ../UI/LayerHeaderBar.cpp
    PerformanceChooserTests.cpp
    VoiceEngineParamsTests.cpp
    TestShellBackend.h
    ClientStripFitTests.cpp
    MasterColumnFitTests.cpp
    MasterInsertBindingTests.cpp
    ../UI/MixerChannel_Bindings.cpp
    ../UI/MasterInsertBinding.cpp
    # Sources behind ProcessorBase + the settings page (shared list, see ProcessorTestSources.cmake).
    ${MU_CORE_PROCESSOR_TEST_SOURCES}
)

# The processor-free UI sources (UIChromeSources.cmake, defined by the parent). The settings-page
# set above already compiles some of them, so only the remainder is added here.
set(_chrome_extra "")
set(_have "")
foreach(_f ${MU_CORE_PROCESSOR_TEST_SOURCES})
    get_filename_component(_n "${_f}" REALPATH)
    list(APPEND _have "${_n}")
endforeach()
foreach(_f ${MU_CORE_CHROME_SOURCES})
    get_filename_component(_n "${_f}" REALPATH)
    if(NOT _n IN_LIST _have)
        list(APPEND _chrome_extra "${_n}")
    endif()
endforeach()

# One mu-core test executable; `max_layers` is the MU_TEST_LAYERS it is built with, `max_buses` the MU_TEST_BUSES
# and `bus_inserts` the MU_TEST_BUS_INSERTS (each empty = the default; see TestLimits.h). They are the counts the tests give the
# processors they build; mu-core itself reads no such setting.
function(mu_core_add_test_target name max_layers max_buses bus_inserts)
    juce_add_console_app(${name} PRODUCT_NAME "${name}")
    target_sources(${name} PRIVATE ${MU_CORE_TEST_SOURCES} ${_chrome_extra})
    # The analysis and loop-decode sources under test (the mu-core library is sources compiled into each consumer).
    target_sources(${name} PRIVATE "${CMAKE_SOURCE_DIR}/mu-core/Analysis/OnsetDetector.cpp" "${CMAKE_SOURCE_DIR}/mu-core/Audio/LoopLoader.cpp"
                                 "${CMAKE_SOURCE_DIR}/mu-core/Audio/Wavetable/WavetableBank.cpp")   # the wavetable alias measure
    # The MIDI mapping editor (a shell overlay, so not in the processor-free chrome list).
    target_sources(${name} PRIVATE "${CMAKE_SOURCE_DIR}/mu-core/UI/MidiMapOverlay.cpp")
    target_compile_features(${name} PRIVATE cxx_std_17)
    target_include_directories(${name} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/.."
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-basics/include"   # ReverbSlot
        "${CMAKE_SOURCE_DIR}/ThirdParty/signalsmith-dsp/include"
    )
    target_link_libraries(${name} PRIVATE mu-core-assets
        juce::juce_core
        juce::juce_audio_basics
        juce::juce_audio_processors
        juce::juce_audio_formats
        juce::juce_data_structures
        juce::juce_events
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_dsp
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags
    )
    target_compile_definitions(${name} PRIVATE JUCE_USE_MP3AUDIOFORMAT=1 JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0
        JUCE_MODAL_LOOPS_PERMITTED=1   # the teardown tests pump the message loop to let timers run
        MU_VOICE_ENGINE_TEST_SEAM=1)   # exposes VoiceEngine::setParamsHoldHook to VoiceEngineParamsTests only
    if(NOT "${max_layers}" STREQUAL "")
        target_compile_definitions(${name} PRIVATE MU_TEST_LAYERS=${max_layers})
    endif()
    if(NOT "${max_buses}" STREQUAL "")
        target_compile_definitions(${name} PRIVATE MU_TEST_BUSES=${max_buses})
    endif()
    if(NOT "${bus_inserts}" STREQUAL "")
        target_compile_definitions(${name} PRIVATE MU_TEST_BUS_INSERTS=${bus_inserts})
    endif()
endfunction()

mu_core_add_test_target(mu-core-tests "" "" "")                # the default: no group buses
mu_core_add_test_target(mu-core-tests-16 16 3 2)               # the 16-layer build of the same sources, as mu-Tronic: 3 buses, 2 inserts each
mu_core_add_test_target(mu-core-tests-bus1 "" 3 1)             # 3 buses with 1 insert each (MU_TEST_BUS_INSERTS is real), 8 layers

# The JUCE modules come from the one shared mu-juce library.
mu_use_shared_juce()
