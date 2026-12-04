cmake_minimum_required (VERSION 3.20)

project (Loom VERSION 1.0.0 LANGUAGES CXX C)

# ON also serves Vite dev server scripts. A release security risk.
option (LOOM_DEV_SERVER "Allow the Vite dev server origin to reach the resource provider" OFF)
set (LOOM_DEV_SERVER_ORIGIN "http://localhost:5173" CACHE STRING "Origin allowed when LOOM_DEV_SERVER is ON")

# Distribution build: only the embedded UI, no local paths.
# scripts/package.ps1 turns it on and checks the exe.
option (LOOM_SHIP "Distribution build: embedded UI only, no local paths baked in" OFF)
if (LOOM_SHIP AND LOOM_DEV_SERVER)
    message (FATAL_ERROR "LOOM_SHIP and LOOM_DEV_SERVER cannot both be ON.")
endif ()

# Static MSVC runtime, so PCs need no VC++ redistributable.
# Must precede the first target. package.ps1 checks it.
set (CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# --- JUCE ---
# JUCE changes live as patches in ThirdParty/patches, not a fork.
# Applied at configure time, skipped if already applied.
# .gitmodules sets ignore = dirty to hide them.
#   webview2 zoom: adds WebBrowserComponent::setZoomFactor.
#   midi device cache: closed devices were never shared again.
#   Reopening them failed with MMSYSERR_ALLOCATED.
#   midi output async open: slow WinMM open off the message thread.
find_package (Git REQUIRED)
foreach (loom_juce_patch IN ITEMS juce-webview2-zoom.patch juce-midi-device-cache.patch juce-midi-output-async-open.patch)
    set (loom_patch_file "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/patches/${loom_juce_patch}")
    execute_process (COMMAND "${GIT_EXECUTABLE}" apply --ignore-whitespace --reverse --check "${loom_patch_file}"
                     WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/JUCE"
                     RESULT_VARIABLE loom_patch_applied OUTPUT_QUIET ERROR_QUIET)
    if (NOT loom_patch_applied EQUAL 0)
        execute_process (COMMAND "${GIT_EXECUTABLE}" apply --ignore-whitespace "${loom_patch_file}"
                         WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/JUCE"
                         RESULT_VARIABLE loom_patch_result ERROR_VARIABLE loom_patch_error)
        if (NOT loom_patch_result EQUAL 0)
            message (FATAL_ERROR "Could not apply ${loom_juce_patch} to ThirdParty/JUCE: ${loom_patch_error}")
        endif()
        message (STATUS "Applied ${loom_juce_patch} to ThirdParty/JUCE")
    endif()
endforeach()
add_subdirectory (ThirdParty/JUCE)

# Tiny VST3 for plugin hosting tests. Always built:
# tests ship inside Loom.exe, with no separate test build.
add_subdirectory (TestFixtures/LoomTestPlugin)

# A VST3 that crashes on construction, testing scan isolation.
add_subdirectory (TestFixtures/LoomCrashTestPlugin)

# CLAP fixtures built on the plain C SDK, without JUCE.
# juce_add_plugin cannot author CLAP.
add_subdirectory (TestFixtures/LoomClapTestPlugin)
add_subdirectory (TestFixtures/LoomClapCrashTestPlugin)

# A CLAP instrument. Proves synths get MIDI and buses.
add_subdirectory (TestFixtures/LoomClapSynthTestPlugin)

# --- Application target ---
# NEEDS_WEBVIEW2 links the static loader from the NuGet folder.
# Override its location with -DJUCE_WEBVIEW2_PACKAGE_LOCATION=<dir>.
set (LOOM_COPYRIGHT "Copyright (C) 2026 Samuel Rosso")

# Help > About link. AGPL: a fork must point at its source.
set (LOOM_SOURCE_URL "https://github.com/samrosso/loom-daw" CACHE STRING "Source repository shown in Help > About")

juce_add_gui_app (Loom
    COMPANY_NAME      "Samuel Rosso"
    COMPANY_COPYRIGHT "${LOOM_COPYRIGHT}"
    PRODUCT_NAME      "Loom"
    VERSION           ${PROJECT_VERSION}
    NEEDS_WEBVIEW2 TRUE
    ICON_BIG     "${CMAKE_CURRENT_SOURCE_DIR}/logo.png"
    ICON_SMALL   "${CMAKE_CURRENT_SOURCE_DIR}/logo.png"
)

# JUCE writes icon.ico only at configure: reconfigure on logo change.
set_property (DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/logo.png")

# JUCE regenerates Loom_resources.rc only on icon changes.
# Depend on Info.txt too, or version bumps are missed.
get_target_property (loom_juce_code_dir Loom JUCE_GENERATED_SOURCES_DIRECTORY)
get_target_property (loom_juce_info_file Loom JUCE_INFO_FILE)
add_custom_command (OUTPUT "${loom_juce_code_dir}/Loom_resources.rc" APPEND
    DEPENDS "${loom_juce_info_file}")

target_sources (Loom PRIVATE
    Source/App/Main.cpp
    Source/App/DebugLogging.h
    Source/App/DebugLogging.cpp
    Source/App/MainComponent.cpp
    Source/App/Bridge/BridgeModule.h
    Source/App/Bridge/BridgeModule.cpp
    Source/App/Bridge/BridgeArgs.h
    Source/App/Bridge/BridgeArgs.cpp
    Source/App/Bridge/GraphBridge.h
    Source/App/Bridge/GraphBridge.cpp
    Source/App/Bridge/NodeEditBridge.h
    Source/App/Bridge/NodeEditBridge.cpp
    Source/App/Bridge/RecordingBridge.h
    Source/App/Bridge/RecordingBridge.cpp
    Source/App/Bridge/TransportBridge.h
    Source/App/Bridge/TransportBridge.cpp
    Source/App/Bridge/PluginBridge.h
    Source/App/Bridge/PluginBridge.cpp
    Source/App/Bridge/FilesBridge.h
    Source/App/Bridge/FilesBridge.cpp
    Source/App/Bridge/SettingsBridge.h
    Source/App/Bridge/SettingsBridge.cpp
    Source/App/Bridge/SyncBridge.h
    Source/App/Bridge/SyncBridge.cpp
    Source/App/Bridge/MidiBridge.h
    Source/App/Bridge/MidiBridge.cpp
    Source/App/Bridge/ProjectBridge.h
    Source/App/Bridge/ProjectBridge.cpp
    Source/App/Bridge/WindowBridge.h
    Source/App/Bridge/WindowBridge.cpp
    Source/App/Bridge/LiveStateBridge.h
    Source/App/Bridge/LiveStateBridge.cpp
    Source/App/WebAssetProvider.cpp
    Source/App/LoomSplash.h
    Source/App/LoomSplash.cpp
    Source/App/WoffDecoder.h
    Source/App/WoffDecoder.cpp
    Source/App/WoffDecoderTests.cpp
    Source/App/WebView2Runtime.h
    Source/App/WebView2Runtime.cpp
    Source/App/AppSettings.h
    Source/App/AppSettings.cpp
    Source/App/AppSettingsTests.cpp
    Source/App/FileAssociation.h
    Source/App/FileAssociation.cpp
    Source/App/FileAssociationTests.cpp
    Source/App/FileBrowserListing.h
    Source/App/FileBrowserListing.cpp
    Source/App/FileBrowserListingTests.cpp
    Source/App/ProjectFileContents.h
    Source/App/ProjectFileContents.cpp
    Source/App/ProjectFileContentsTests.cpp
    Source/App/PresetListing.h
    Source/App/PresetListing.cpp
    Source/App/PresetListingTests.cpp
    Source/App/FactoryPresets.h
    Source/App/FactoryPresets.cpp
    Source/App/FactoryPresetsTests.cpp
    Source/App/SamplePreviewPlayer.h
    Source/App/SamplePreviewPlayer.cpp
    Source/App/SamplePreviewPlayerTests.cpp
    Source/App/MidiFileIO.h
    Source/App/MidiFileIO.cpp
    Source/App/MidiFileIOTests.cpp
    Source/App/ProjectController.h
    Source/App/ProjectControllerTypes.h
    Source/App/ProjectTreeListeners.h
    Source/App/ProjectController.cpp
    Source/App/ProjectControllerArrangement.cpp
    Source/App/ProjectControllerDrumKit.cpp
    Source/App/ProjectControllerDuplicate.cpp
    Source/App/ProjectControllerFreeze.cpp
    Source/App/ProjectControllerGroups.cpp
    Source/App/ProjectControllerMidiDevices.cpp
    Source/App/ProjectControllerNodeEdits.cpp
    Source/App/ProjectControllerParams.cpp
    Source/App/ProjectControllerPlugins.cpp
    Source/App/ProjectControllerPresets.cpp
    Source/App/ProjectControllerRecording.cpp
    Source/App/ProjectControllerResampler.cpp
    Source/App/ProjectControllerSamples.cpp
    Source/App/ProjectControllerUndo.cpp
    Source/App/DrumKitControllerTests.cpp
    Source/App/ProjectControllerTests.cpp
    Source/App/ProjectPersistenceTests.cpp
    Source/App/GraphStateSerialization.h
    Source/App/GraphStateSerialization.cpp
    Source/App/GraphStateSerializationTests.cpp
    Source/App/PushEventBatch.h
    Source/App/PushEventBatch.cpp
    Source/App/PushEventBatchTests.cpp
    Source/App/LoomAudioEngine.h
    Source/App/SongExporter.h
    Source/App/SongExporter.cpp
    Source/App/OfflineRender.h
    Source/App/FreezeRenderer.h
    Source/App/FreezeRenderer.cpp
    Source/App/FreezeTests.cpp
    Source/App/SongExporterTests.cpp
    Source/App/ExamplesTests.cpp
    Source/App/RealtimeThreadPriority.h
    Source/App/RealtimeThreadPriority.cpp
    Source/App/PowerScheme.h
    Source/App/PowerScheme.cpp
    Source/App/LoomAudioEngineTests.cpp
    Source/App/PhasedRenderTests.cpp
    Source/App/AudioDeviceFallback.h
    Source/App/AudioDeviceFallback.cpp
    Source/App/AudioDeviceFallbackTests.cpp
    Source/App/Metronome.h
    Source/App/MetronomeTests.cpp
    Source/Graph/GraphTypes.h
    Source/Graph/GraphModel.h
    Source/Graph/GraphModel.cpp
    Source/Graph/GraphModelInternal.h
    Source/Graph/GraphModelTypes.h
    Source/Graph/GraphModelDynamicPorts.cpp
    Source/Graph/GraphModelFreeze.cpp
    Source/Graph/GraphModelLive.cpp
    Source/Graph/GraphModelNodeEdits.cpp
    Source/Graph/GraphModelParams.cpp
    Source/Graph/GraphModelSwitches.cpp
    Source/Graph/GraphModelTunnels.cpp
    Source/Graph/GraphModelTests.cpp
    Source/Graph/TunnelTests.cpp
    Source/Graph/ModulationRouter.h
    Source/Graph/ModulationRouter.cpp
    Source/Graph/TripleBuffer.h
    Source/Graph/TripleBufferTests.cpp
    Source/Graph/TransportState.h
    Source/Graph/HardwareInputBus.h
    Source/Graph/DeviceOutputLatency.h
    Source/Graph/TransportStateTests.cpp
    Source/Graph/TempoMap.h
    Source/Graph/TempoMapTests.cpp
    Source/Graph/Render/RenderOrderingGroup.h
    Source/Graph/Render/LatencyAlignedSink.h
    Source/Graph/Render/RenderPlan.h
    Source/Graph/Render/RenderPlanBuilder.h
    Source/Graph/Render/RenderPlanBuilder.cpp
    Source/Graph/Render/AudioWorkerPool.h
    Source/Graph/Render/AudioWorkerPool.cpp
    Source/Graph/Render/ParallelGraphRenderer.h
    Source/Graph/Render/ParallelGraphRenderer.cpp
    Source/Graph/Render/LoomProcessorGraph.h
    Source/Graph/Render/ParallelGraphRendererTests.cpp
    Source/Arrangement/ArrangementTypes.h
    Source/Arrangement/ArrangementFlatten.h
    Source/Arrangement/ArrangementFlatten.cpp
    Source/Arrangement/ArrangementJson.h
    Source/Arrangement/ArrangementJson.cpp
    Source/Arrangement/ArrangementRecording.h
    Source/Arrangement/ArrangementRecording.cpp
    Source/Arrangement/ArrangementRecordingTests.cpp
    Source/Arrangement/AutomationRecordTests.cpp
    Source/Arrangement/ArrangementTests.cpp
    Source/Arrangement/ArrangementTempoTests.cpp
    Source/Graph/PerformanceTests.cpp
    Source/Persistence/ProjectState.h
    Source/Persistence/ProjectStateIds.h
    Source/Persistence/ProjectState.cpp
    Source/Persistence/ProjectStateTests.cpp
    Source/Nodes/ParameterizedNode.h
    Source/Nodes/NodeKindTraits.h
    Source/Nodes/NodeKindRegistry.cpp
    Source/Nodes/NodeTraitsSupport.h
    Source/Nodes/NodeTraitsSupport.cpp
    Source/Nodes/NodeStateSnapshot.h
    Source/Nodes/NonFiniteGuard.h
    Source/Nodes/ArpeggiatorTraits.cpp
    Source/Nodes/AudioIoTraits.cpp
    Source/Nodes/AudioLoopTraits.cpp
    Source/Nodes/AudioSwitchTraits.cpp
    Source/Nodes/BandSplitterTraits.cpp
    Source/Nodes/ButtonMacroTraits.cpp
    Source/Nodes/ChorusTraits.cpp
    Source/Nodes/CompressorTraits.cpp
    Source/Nodes/CurveLfoTraits.cpp
    Source/Nodes/SaturationTraits.cpp
    Source/Nodes/DelayTraits.cpp
    Source/Nodes/EnvelopeTraits.cpp
    Source/Nodes/FadeTraits.cpp
    Source/Nodes/FeedbackDelayTraits.cpp
    Source/Nodes/FilterTraits.cpp
    Source/Nodes/GainTraits.cpp
    Source/Nodes/GateTraits.cpp
    Source/Nodes/GranularTraits.cpp
    Source/Nodes/GroupTraits.cpp
    Source/Nodes/LfoTraits.cpp
    Source/Nodes/LimiterTraits.cpp
    Source/Nodes/MacroTraits.cpp
    Source/Nodes/MathTraits.cpp
    Source/Nodes/MeterTraits.cpp
    Source/Nodes/MidiRecorderTraits.cpp
    Source/Nodes/MidiSwitchTraits.cpp
    Source/Nodes/MidiTransposeTraits.cpp
    Source/Nodes/MidiVelocityTraits.cpp
    Source/Nodes/MidiClockTraits.cpp
    Source/Nodes/EnvelopeFollowerTraits.cpp
    Source/Nodes/PhaserTraits.cpp
    Source/Nodes/FlangerTraits.cpp
    Source/Nodes/HardwareInputTraits.cpp
    Source/Nodes/MixerTraits.cpp
    Source/Nodes/NoiseModulatorTraits.cpp
    Source/Nodes/NoteTraits.cpp
    Source/Nodes/OscillatorTraits.cpp
    Source/Nodes/PanTraits.cpp
    Source/Nodes/ParametricEqTraits.cpp
    Source/Nodes/PianoInputTraits.cpp
    Source/Nodes/MidiOutputTraits.cpp
    Source/Nodes/MidiSplitterTraits.cpp
    Source/Nodes/MidiToControlTraits.cpp
    Source/Nodes/LooperTraits.cpp
    Source/Nodes/PianoRollTraits.cpp
    Source/Nodes/PitchTrackerTraits.cpp
    Source/Nodes/RecorderTraits.cpp
    Source/Nodes/ResamplerTraits.cpp
    Source/Nodes/ReverbTraits.cpp
    Source/Nodes/SamplerTraits.cpp
    Source/Nodes/DrumKitTraits.cpp
    Source/Nodes/DrumPatternTraits.cpp
    Source/Nodes/ScaleFitTraits.cpp
    Source/Nodes/SequencerTraits.cpp
    Source/Nodes/StereoMergerTraits.cpp
    Source/Nodes/StereoSplitterTraits.cpp
    Source/Nodes/StereoUtilityTraits.cpp
    Source/Nodes/TunnelTraits.cpp
    Source/Nodes/VocoderTraits.cpp
    Source/Nodes/PitchShifterTraits.cpp
    Source/Nodes/GainProcessor.h
    Source/Nodes/GainProcessor.cpp
    Source/Nodes/LevelTapProcessor.h
    Source/Nodes/LevelTapProcessor.cpp
    Source/Nodes/LevelTapProcessorTests.cpp
    Source/Nodes/Analysis/TruePeakDetector.h
    Source/Nodes/Analysis/TruePeakDetector.cpp
    Source/Nodes/Analysis/TruePeakDetectorTests.cpp
    Source/Nodes/Analysis/SpectrumAnalyzer.h
    Source/Nodes/Analysis/SpectrumAnalyzer.cpp
    Source/Nodes/Analysis/SpectrumAnalyzerTests.cpp
    Source/Nodes/Analysis/LoudnessMeter.h
    Source/Nodes/Analysis/LoudnessMeter.cpp
    Source/Nodes/Analysis/LoudnessMeterTests.cpp
    Source/Nodes/Analysis/ScopeCapture.h
    Source/Nodes/Analysis/ScopeCapture.cpp
    Source/Nodes/Analysis/ScopeCaptureTests.cpp
    Source/Nodes/Analysis/StereoAnalyzer.h
    Source/Nodes/Analysis/StereoAnalyzer.cpp
    Source/Nodes/Analysis/StereoAnalyzerTests.cpp
    Source/Nodes/Analysis/AutoGainCompensation.h
    Source/Nodes/Analysis/AutoGainCompensation.cpp
    Source/Nodes/Analysis/AutoGainCompensationTests.cpp
    Source/Nodes/PanProcessor.h
    Source/Nodes/PanProcessor.cpp
    Source/Nodes/MixerProcessor.h
    Source/Nodes/MixerProcessor.cpp
    Source/Nodes/MixerRecordTests.cpp
    Source/Nodes/BarQuantizedStart.h
    Source/Nodes/BlockPpq.h
    Source/Nodes/MeterAwareNodeTests.cpp
    Source/Nodes/PlayheadJumpDetector.h
    Source/Nodes/ArrangementLane.h
    Source/Nodes/SwitchChangeReporter.h
    Source/Nodes/SwitchArrangementTests.cpp
    Source/Nodes/TransportJumpTests.cpp
    Source/Nodes/RtTakeWriter.h
    Source/Nodes/StereoTakeWriter.h
    Source/Nodes/StereoTakeWriter.cpp
    Source/Nodes/FeedbackDelayProcessor.h
    Source/Nodes/FeedbackDelayProcessor.cpp
    Source/Nodes/PassthroughProcessor.h
    Source/Nodes/PassthroughProcessor.cpp
    Source/Nodes/FreezeProcessors.h
    Source/Nodes/FreezeProcessors.cpp
    Source/Nodes/MeterProcessor.h
    Source/Nodes/MeterProcessor.cpp
    Source/Nodes/MeterProcessorTests.cpp
    Source/Nodes/SineSourceProcessor.h
    Source/Nodes/SineSourceProcessor.cpp
    Source/Nodes/PianoRollProcessor.h
    Source/Nodes/PianoRollProcessor.cpp
    Source/Nodes/PianoRollProcessorTests.cpp
    Source/Nodes/SeededHash.h
    Source/Nodes/SequencerProcessor.h
    Source/Nodes/SequencerProcessor.cpp
    Source/Nodes/SequencerProcessorTests.cpp
    Source/Nodes/PianoInputProcessor.h
    Source/Nodes/PianoInputProcessor.cpp
    Source/Nodes/PianoInputProcessorTests.cpp
    Source/Nodes/MidiOutputProcessor.h
    Source/Nodes/MidiOutputProcessor.cpp
    Source/Nodes/MidiOutputProcessorTests.cpp
    Source/Nodes/MidiReleaseProcessor.h
    Source/Nodes/MidiReleaseProcessor.cpp
    Source/Nodes/MidiReleaseProcessorTests.cpp
    Source/Nodes/MidiSplitterProcessor.h
    Source/Nodes/MidiSplitterProcessor.cpp
    Source/Nodes/MidiSplitterProcessorTests.cpp
    Source/Nodes/MidiToControlProcessor.h
    Source/Nodes/MidiToControlProcessor.cpp
    Source/Nodes/MidiToControlProcessorTests.cpp
    Source/Nodes/LooperProcessor.h
    Source/Nodes/LooperProcessor.cpp
    Source/Nodes/LooperProcessorTests.cpp
    Source/Nodes/MidiSwitchProcessor.h
    Source/Nodes/MidiSwitchProcessor.cpp
    Source/Nodes/MidiSwitchProcessorTests.cpp
    Source/Nodes/AudioSwitchProcessor.h
    Source/Nodes/AudioSwitchProcessor.cpp
    Source/Nodes/AudioSwitchProcessorTests.cpp
    Source/Nodes/SamplerProcessor.h
    Source/Nodes/SamplerProcessor.cpp
    Source/Nodes/SamplerProcessorTests.cpp
    Source/Nodes/DrumKitLayout.h
    Source/Nodes/DrumKitProcessor.h
    Source/Nodes/DrumKitProcessor.cpp
    Source/Nodes/DrumKitProcessorTests.cpp
    Source/Nodes/DrumPatternProcessor.h
    Source/Nodes/DrumPatternProcessor.cpp
    Source/Nodes/DrumPatternProcessorTests.cpp
    Source/Nodes/OscillatorProcessor.h
    Source/Nodes/OscillatorProcessor.cpp
    Source/Nodes/OscillatorProcessorTests.cpp
    Source/Nodes/FilterProcessor.h
    Source/Nodes/FilterProcessor.cpp
    Source/Nodes/ParametricEqProcessor.h
    Source/Nodes/ParametricEqProcessor.cpp
    Source/Nodes/ParametricEqProcessorTests.cpp
    Source/Nodes/CompressorProcessor.h
    Source/Nodes/CompressorProcessor.cpp
    Source/Nodes/SaturationProcessor.h
    Source/Nodes/SaturationProcessor.cpp
    Source/Nodes/SaturationProcessorTests.cpp
    Source/Nodes/ChorusProcessor.h
    Source/Nodes/ChorusProcessor.cpp
    Source/Nodes/DelayProcessor.h
    Source/Nodes/DelayProcessor.cpp
    Source/Nodes/ReverbProcessor.h
    Source/Nodes/ReverbProcessor.cpp
    Source/Nodes/Reverb/FdnReverb.h
    Source/Nodes/Reverb/FdnReverb.cpp
    Source/Nodes/Reverb/EarlyReflections.h
    Source/Nodes/Reverb/ShimmerShifter.h
    Source/Nodes/ReverbProcessorTests.cpp
    Source/Nodes/StereoUtilityProcessor.h
    Source/Nodes/StereoUtilityProcessor.cpp
    Source/Nodes/StereoUtilityProcessorTests.cpp
    Source/Nodes/BandSplitterProcessor.h
    Source/Nodes/BandSplitterProcessor.cpp
    Source/Nodes/StereoSplitterProcessor.h
    Source/Nodes/StereoSplitterProcessor.cpp
    Source/Nodes/StereoMergerProcessor.h
    Source/Nodes/StereoMergerProcessor.cpp
    Source/Nodes/FadeProcessor.h
    Source/Nodes/FadeProcessor.cpp
    Source/Nodes/FadeProcessorTests.cpp
    Source/Nodes/LfoProcessor.h
    Source/Nodes/LfoProcessor.cpp
    Source/Nodes/EnvelopeProcessor.h
    Source/Nodes/EnvelopeProcessor.cpp
    Source/Nodes/CurveLfoProcessor.h
    Source/Nodes/CurveLfoProcessor.cpp
    Source/Nodes/MacroProcessor.h
    Source/Nodes/MacroProcessor.cpp
    Source/Nodes/ButtonMacroButtonProcessor.h
    Source/Nodes/ButtonMacroButtonProcessor.cpp
    Source/Nodes/ButtonMacroButtonProcessorTests.cpp
    Source/Nodes/NoiseModulatorProcessor.h
    Source/Nodes/NoiseModulatorProcessor.cpp
    Source/Nodes/MidiTransposeProcessor.h
    Source/Nodes/MidiTransposeProcessor.cpp
    Source/Nodes/MidiVelocityProcessor.h
    Source/Nodes/MidiVelocityProcessor.cpp
    Source/Nodes/MidiClockProcessor.h
    Source/Nodes/MidiClockProcessor.cpp
    Source/Nodes/MidiClockProcessorTests.cpp
    Source/Nodes/EnvelopeFollowerProcessor.h
    Source/Nodes/EnvelopeFollowerProcessor.cpp
    Source/Nodes/EnvelopeFollowerProcessorTests.cpp
    Source/Nodes/ModFxLfo.h
    Source/Nodes/ModFxDelayLine.h
    Source/Nodes/PhaserProcessor.h
    Source/Nodes/PhaserProcessor.cpp
    Source/Nodes/FlangerProcessor.h
    Source/Nodes/FlangerProcessor.cpp
    Source/Nodes/ModFxTests.cpp
    Source/Nodes/HardwareInputProcessor.h
    Source/Nodes/HardwareInputProcessor.cpp
    Source/Nodes/HardwareInputProcessorTests.cpp
    Source/Nodes/ScaleFitProcessor.h
    Source/Nodes/ScaleFitProcessor.cpp
    Source/Nodes/ArpeggiatorProcessor.h
    Source/Nodes/ArpeggiatorProcessor.cpp
    Source/Nodes/ArpeggiatorProcessorTests.cpp
    Source/Nodes/GranularProcessor.h
    Source/Nodes/GranularProcessor.cpp
    Source/Nodes/GranularProcessorTests.cpp
    Source/Nodes/LimiterProcessor.h
    Source/Nodes/LimiterProcessor.cpp
    Source/Nodes/LimiterProcessorTests.cpp
    Source/Nodes/GateProcessor.h
    Source/Nodes/GateProcessor.cpp
    Source/Nodes/GateProcessorTests.cpp
    Source/Nodes/VocoderProcessor.h
    Source/Nodes/VocoderProcessor.cpp
    Source/Nodes/VocoderProcessorTests.cpp
    Source/Nodes/PitchShifterProcessor.h
    Source/Nodes/PitchShifterProcessor.cpp
    Source/Nodes/PitchShifterProcessorTests.cpp
    Source/Nodes/PitchTrackerProcessor.h
    Source/Nodes/PitchTrackerProcessor.cpp
    Source/Nodes/PitchTrackerProcessorTests.cpp
    Source/Nodes/MathProcessor.h
    Source/Nodes/MathProcessor.cpp
    Source/Nodes/MathProcessorTests.cpp
    Source/Nodes/RecorderProcessor.h
    Source/Nodes/RecorderProcessor.cpp
    Source/Nodes/RecorderProcessorTests.cpp
    Source/Nodes/MidiRecorderProcessor.h
    Source/Nodes/MidiRecorderProcessor.cpp
    Source/Nodes/MidiRecorderProcessorTests.cpp
    Source/Nodes/ResamplerProcessor.h
    Source/Nodes/ResamplerProcessor.cpp
    Source/Nodes/ResamplerProcessorTests.cpp
    Source/Nodes/AudioLoopProcessor.h
    Source/Nodes/AudioLoopProcessor.cpp
    Source/Nodes/AudioLoopProcessorTests.cpp
    Source/Nodes/AudioLoopStretch.h
    Source/Nodes/AudioLoopStretch.cpp
    Source/Nodes/NodeProcessorTests.cpp
    Source/Nodes/NodeBenchTests.cpp
    Source/App/SubBlockBenchTests.cpp
    Source/PluginHosting/PluginHost.h
    Source/PluginHosting/PluginHost.cpp
    Source/PluginHosting/PluginInstanceTraits.cpp
    Source/PluginHosting/PluginEditorWindow.h
    Source/PluginHosting/PluginGuiManager.h
    Source/PluginHosting/PluginGuiManager.cpp
    Source/PluginHosting/PluginHostingTests.cpp
    Source/PluginHosting/PluginScanner.h
    Source/PluginHosting/PluginScanner.cpp
    Source/PluginHosting/PluginScannerTests.cpp
    Source/PluginHosting/PluginDirectoryScanner.h
    Source/PluginHosting/PluginDirectoryScanner.cpp
    Source/PluginHosting/PluginDirectoryScannerTests.cpp
    Source/PluginHosting/PluginLoadPreparation.h
    Source/PluginHosting/PluginLoadPreparation.cpp
    Source/PluginHosting/PluginInstantiationWorker.h
    Source/PluginHosting/PluginInstantiationWorker.cpp
    Source/PluginHosting/PluginInstantiationWorkerTests.cpp
    Source/PluginHosting/PluginCache.h
    Source/PluginHosting/PluginCache.cpp
    Source/PluginHosting/PluginCacheTests.cpp
    Source/PluginHosting/PluginVettingCache.h
    Source/PluginHosting/PluginVettingCache.cpp
    Source/PluginHosting/PluginVettingCacheTests.cpp
    Source/PluginHosting/ClapPluginFormat.h
    Source/PluginHosting/PluginIdentifier.h
    Source/PluginHosting/ClapPluginFormat.cpp
    Source/PluginHosting/ClapHostingTests.cpp
    Source/PluginHosting/PluginSandboxProtocol.h
    Source/PluginHosting/SandboxWakeEvent.h
    Source/PluginHosting/SandboxWakeEvent.cpp
    Source/PluginHosting/PluginSandboxWorker.h
    Source/PluginHosting/PluginSandboxWorker.cpp
    Source/PluginHosting/SandboxedPluginNode.h
    Source/PluginHosting/SandboxedPluginNode.cpp
    Source/PluginHosting/PluginSandboxTests.cpp
    Source/Midi/MidiControllerHub.h
    Source/Midi/MidiControllerHub.cpp
    Source/Midi/MidiControllerHubTests.cpp
    Source/Midi/MidiMappingManager.h
    Source/Midi/MidiMappingManager.cpp
    Source/Midi/MidiMappingManagerTests.cpp
    Source/Sync/MidiClockFollower.h
    Source/Sync/MidiClockFollower.cpp
    Source/Sync/MidiClockInput.h
    Source/Sync/MidiClockInput.cpp
    Source/Sync/LinkSession.h
    Source/Sync/LinkSession.cpp
    Source/Sync/ExternalSync.h
    Source/Sync/ExternalSync.cpp
    Source/Sync/ExternalSyncTests.cpp
)

# The Vite build, zipped into Loom.exe. One file runs anywhere.
# Served when LOOM_UI_DIST_DIR is missing on disk.
# index.html changes on every build, so it tracks ui/dist.
set (LOOM_UI_DIST "${CMAKE_CURRENT_SOURCE_DIR}/ui/dist")
set (LOOM_UI_ZIP  "${CMAKE_CURRENT_BINARY_DIR}/LoomUi.zip")

add_custom_command (OUTPUT "${LOOM_UI_ZIP}"
    COMMAND "${CMAKE_COMMAND}" -E rm -f "${LOOM_UI_ZIP}"
    COMMAND "${CMAKE_COMMAND}" -E tar cf "${LOOM_UI_ZIP}" --format=zip .
    WORKING_DIRECTORY "${LOOM_UI_DIST}"
    DEPENDS "${LOOM_UI_DIST}/index.html"
    COMMENT "Packing ui/dist into LoomUi.zip"
    VERBATIM)

juce_add_binary_data (LoomUiData
    NAMESPACE   LoomUiData
    HEADER_NAME LoomUiData.h
    SOURCES     "${LOOM_UI_ZIP}")

# File > Examples, compiled in for the portable exe.
file (GLOB loom_example_projects CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/examples/*.loomproj")
if (NOT loom_example_projects)
    message (FATAL_ERROR "No example projects found in examples/.")
endif ()
# The splash draws the logo before the WebView exists.
juce_add_binary_data (LoomBrand
    NAMESPACE   LoomBrand
    HEADER_NAME LoomBrand.h
    SOURCES     "${CMAKE_CURRENT_SOURCE_DIR}/logo.svg")

juce_add_binary_data (LoomExamples
    NAMESPACE   LoomExamples
    HEADER_NAME LoomExamples.h
    SOURCES     ${loom_example_projects})

# Ableton Link, header only with bundled asio.
# AbletonLinkConfig.cmake is skipped: it sets C++17 in this scope.
# Defines go to one file, so asio macros stay contained.
include (ThirdParty/link/cmake_include/ConfigureAbletonLink.cmake)
ConfigureAbletonLink (${CMAKE_SOURCE_DIR}/ThirdParty/link)
get_target_property (loom_link_includes Ableton::Link INTERFACE_INCLUDE_DIRECTORIES)
get_target_property (loom_link_defines Ableton::Link INTERFACE_COMPILE_DEFINITIONS)
get_target_property (loom_asio_includes AsioStandalone::AsioStandalone INTERFACE_INCLUDE_DIRECTORIES)
get_target_property (loom_asio_defines AsioStandalone::AsioStandalone INTERFACE_COMPILE_DEFINITIONS)
set_source_files_properties (Source/Sync/LinkSession.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${loom_link_includes};${loom_asio_includes}"
    COMPILE_DEFINITIONS "${loom_link_defines};${loom_asio_defines};_WIN32_WINNT=0x0A00")

target_link_libraries (Loom PRIVATE
    LoomUiData
    LoomBrand
    LoomExamples
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_data_structures
    juce::juce_dsp
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions (Loom PRIVATE
    JUCE_WEB_BROWSER=1
    JUCE_USE_CURL=0
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:Loom,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:Loom,JUCE_VERSION>"

    # Only PluginSandboxTests needs this, for runDispatchLoopUntil.
    # --run-tests starts no message loop to deliver handleConnectionLost.
    # stopDispatchLoop would block all later message posting.
    # No production code calls a modal loop.
    JUCE_MODAL_LOOPS_PERMITTED=1

    # Compiles the WebView2 path. NEEDS_WEBVIEW2 links the library.
    JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1

    $<$<BOOL:${LOOM_DEV_SERVER}>:LOOM_DEV_SERVER_ORIGIN="${LOOM_DEV_SERVER_ORIGIN}">

    # Without this no plugin format registers and loads fail silently.
    JUCE_PLUGINHOST_VST3=1

    # Defaults to 0: no ASIO driver would ever be listed.
    # JUCE bundles the SDK headers, so no download is needed.
    # SDK is dual licensed. Loom takes GPLv3, AGPL compatible.
    JUCE_ASIO=1
)

# --- Paths on this machine ---
# Per source file, so flipping LOOM_SHIP recompiles little.
# LOOM_SHIP omits the UI path and blanks fixture paths.
# Fixture plugin tests then fail, which is acceptable.
#
# The source tree ui/dist lets UI changes skip C++ rebuilds.
if (NOT LOOM_SHIP)
    set_property (SOURCE Source/App/WebAssetProvider.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        LOOM_UI_DIST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ui/dist")
endif ()

# Help > About URL. Per file, so edits recompile one file.
set_property (SOURCE Source/App/LoomSplash.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    LOOM_COPYRIGHT="${LOOM_COPYRIGHT}")
set_property (SOURCE Source/App/Bridge/WindowBridge.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    LOOM_SOURCE_URL="${LOOM_SOURCE_URL}"
    LOOM_COPYRIGHT="${LOOM_COPYRIGHT}")

# Fixture plugins, built by this configure and baked into tests.
#
# VST3 path: JUCE_PLUGIN_ARTEFACT_FILE needs the outer GENEX_EVAL.
# Without it the define holds literal "$<...>" text.
# CLAP targets use $<TARGET_FILE:...> directly.
set (loom_fixture_sources
    Source/App/ProjectPersistenceTests.cpp
    Source/Graph/Render/ParallelGraphRendererTests.cpp
    Source/PluginHosting/ClapHostingTests.cpp
    Source/PluginHosting/PluginDirectoryScannerTests.cpp
    Source/PluginHosting/PluginHostingTests.cpp
    Source/PluginHosting/PluginInstantiationWorkerTests.cpp
    Source/PluginHosting/PluginSandboxTests.cpp
    Source/PluginHosting/PluginScannerTests.cpp
    Source/PluginHosting/PluginVettingCacheTests.cpp)

if (LOOM_SHIP)
    set (loom_fixture_definitions
        LOOM_TEST_PLUGIN_VST3_PATH=""
        LOOM_CRASH_TEST_PLUGIN_VST3_PATH=""
        LOOM_CLAP_TEST_PLUGIN_PATH=""
        LOOM_CLAP_CRASH_TEST_PLUGIN_PATH=""
        LOOM_CLAP_SYNTH_TEST_PLUGIN_PATH="")
else ()
    set (loom_fixture_definitions
        LOOM_TEST_PLUGIN_VST3_PATH="$<GENEX_EVAL:$<TARGET_PROPERTY:LoomTestPlugin_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>"
        LOOM_CRASH_TEST_PLUGIN_VST3_PATH="$<GENEX_EVAL:$<TARGET_PROPERTY:LoomCrashTestPlugin_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>"
        LOOM_CLAP_TEST_PLUGIN_PATH="$<TARGET_FILE:LoomClapTestPlugin>"
        LOOM_CLAP_CRASH_TEST_PLUGIN_PATH="$<TARGET_FILE:LoomClapCrashTestPlugin>"
        LOOM_CLAP_SYNTH_TEST_PLUGIN_PATH="$<TARGET_FILE:LoomClapSynthTestPlugin>")
endif ()

set_property (SOURCE ${loom_fixture_sources} APPEND PROPERTY COMPILE_DEFINITIONS ${loom_fixture_definitions})

add_dependencies (Loom LoomTestPlugin_VST3 LoomCrashTestPlugin_VST3 LoomClapTestPlugin LoomClapCrashTestPlugin LoomClapSynthTestPlugin)

target_include_directories (Loom PRIVATE Source ${CMAKE_SOURCE_DIR}/ThirdParty/clap/include)
target_compile_features (Loom PRIVATE cxx_std_20)

# --- Precompiled header ---
# Parses JUCE headers once, cutting 10+ minute rebuilds.
# CXX only: juce_core_zlib.c is C. JUCE unity files skip it.
# They set defines before their module header.
# -DLOOM_PCH=OFF checks every file includes what it uses.
option (LOOM_PCH "Build Loom with a precompiled header" ON)
if (LOOM_PCH)
    target_precompile_headers (Loom PRIVATE
        "$<$<COMPILE_LANGUAGE:CXX>:<algorithm$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<array$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<atomic$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<cmath$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<cstdint$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<cstring$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<functional$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<limits$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<map$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<memory$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<optional$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<set$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<unordered_map$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<unordered_set$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<utility$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<vector$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<juce_core/juce_core.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<juce_events/juce_events.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<juce_data_structures/juce_data_structures.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<juce_audio_basics/juce_audio_basics.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<juce_audio_formats/juce_audio_formats.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<juce_audio_devices/juce_audio_devices.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<juce_audio_processors/juce_audio_processors.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<juce_dsp/juce_dsp.h$<ANGLE-R>>"
        "$<$<COMPILE_LANGUAGE:CXX>:<juce_gui_extra/juce_gui_extra.h$<ANGLE-R>>"
    )

    file (GLOB loom_juce_module_sources
        "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/JUCE/modules/*/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/JUCE/modules/*/*.c")
    set_source_files_properties (${loom_juce_module_sources} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    # asio needs winsock2.h first, which the PCH would break.
    set_source_files_properties (Source/Sync/LinkSession.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
endif()
