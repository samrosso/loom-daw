#include "PluginHost.h"
#include "PluginIdentifier.h"
#include "PluginScanner.h"
#include "PluginGuiManager.h"
#include "../App/ProjectController.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    constexpr double testSampleRate = 44100.0;
    constexpr int testBlockSize = 512;

    // Path set by CMakeLists.txt.
    juce::String testPluginPath() { return LOOM_CLAP_TEST_PLUGIN_PATH; }

    // Instrument fixture: no audio input, note ports both ways.
    juce::String synthPluginPath() { return LOOM_CLAP_SYNTH_TEST_PLUGIN_PATH; }

    struct FixedTempoPlayHead final : juce::AudioPlayHead
    {
        juce::Optional<PositionInfo> getPosition() const override
        {
            PositionInfo info;
            info.setBpm (128.0);
            info.setPpqPosition (4.0);
            info.setTimeSignature (TimeSignature { 3, 4 });
            info.setIsPlaying (true);
            return info;
        }
    };

    bool midiContains (const juce::MidiBuffer& midi, int samplePosition,
                       const std::function<bool (const juce::MidiMessage&)>& match)
    {
        for (const auto meta : midi)
            if (meta.samplePosition == samplePosition && match (meta.getMessage()))
                return true;
        return false;
    }
}

/**
    CLAP counterpart of PluginHostingTests.cpp, deliberately the same shape.
*/
class ClapHostingTests final : public juce::UnitTest
{
public:
    ClapHostingTests() : juce::UnitTest ("ClapHosting", "Loom") {}

    void runTest() override
    {
        beginTest ("PluginHost::loadPlugin loads the real CLAP test fixture");
        runLoadFixtureTest();

        beginTest ("ProjectController::loadPlugin adds a PluginInstance node with correct ports/params/format");
        runLoadPluginNodeTest();

        beginTest ("syncPluginParams picks up a change made directly on the live parameter, and it reaches the DSP");
        runSyncPluginParamsAndAudioTest();

        beginTest ("a CLAP plugin's reported clap.latency reaches getLatencySamples() (latency-compensation pass)");
        runLatencyReportedTest();

        beginTest ("a CLAP instrument loads with no audio input, a stereo output and MIDI both ways");
        runInstrumentLoadTest();

        beginTest ("MIDI notes reach a CLAP instrument sample-accurately, and its note output comes back as MIDI");
        runInstrumentMidiRenderTest();

        beginTest ("the play head's tempo reaches a CLAP plugin as clap_event_transport");
        runInstrumentTransportTest();

        beginTest ("a CLAP-only plugin gets MPE bend, pressure and slide as note expressions");
        runNoteExpressionTest();

        beginTest ("the CLAP editor sizes in logical pixels and follows the plugin's request_resize");
        runGuiResizeTest();
    }

private:
    void runLoadFixtureTest()
    {
        PluginHost host;
        const auto result = host.loadPlugin (testPluginPath(), "CLAP", testSampleRate, testBlockSize);

        expect (result.instance != nullptr, "the fixture plugin should load: " + result.error);
        if (result.instance == nullptr)
            return;

        expectEquals (result.description.name, juce::String ("LoomClapTestPlugin"));
        expectEquals (result.description.pluginFormatName, juce::String ("CLAP"));
        expectEquals (result.instance->getParameters().size(), 1, "exactly the one \"Level\" param this fixture declares");
        expectEquals (result.instance->getTotalNumInputChannels(), 2);
        expectEquals (result.instance->getTotalNumOutputChannels(), 2);
    }

    void runLoadPluginNodeTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, { 10.0f, 20.0f });

        expect (result.id != invalidNodeId, "loadPlugin should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        const auto* desc = controller.getGraphModel().getNodeDescriptor (result.id);
        expect (desc != nullptr, "the new node should be queryable through GraphModel");
        if (desc == nullptr)
            return;

        expect (desc->kind == NodeKind::PluginInstance);
        expectEquals (desc->pluginName, juce::String ("LoomClapTestPlugin"));
        // Proves buildPluginDescriptor() picked CLAP.
        expect (desc->pluginFormat == NodeDescriptor::Format::CLAP, "format should be reported as CLAP, not defaulted to VST3");

        expectEquals (desc->ports.size(), (size_t) 2, "one Audio In + one Audio Out port; no MIDI (fixture has no note-ports)");
        if (desc->ports.size() == 2)
        {
            expect (desc->ports[0].direction == PortDirection::In && desc->ports[0].kind == PortKind::Audio
                   && desc->ports[0].channels == 2);
            expect (desc->ports[1].direction == PortDirection::Out && desc->ports[1].kind == PortKind::Audio
                   && desc->ports[1].channels == 2);
        }

        expectEquals (desc->params.size(), (size_t) 1);
        if (! desc->params.empty())
        {
            expectEquals (desc->params[0].name, juce::String ("Level"));
            expect (! desc->params[0].exposed, "params start unexposed until mapped");
            expectWithinAbsoluteError (desc->params[0].defaultValue, 0.5f, 1.0e-6f, "matches the fixture's declared default");
        }

        expect (controller.getGraphModel().getLiveProcessor (result.id) != nullptr,
               "a live AudioPluginInstance should be wired into the graph");
    }

    // Also renders audio, proving `level` reaches the DSP.
    void runSyncPluginParamsAndAudioTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "loadPlugin should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        expect (! result.descriptor.params.empty());
        if (result.descriptor.params.empty())
            return;

        const auto paramId = result.descriptor.params[0].id;
        controller.mapParameter (result.id, paramId, true);

        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        processor->prepareToPlay (testSampleRate, testBlockSize);

        processor->getParameters().getUnchecked (static_cast<int> (paramId))->setValueNotifyingHost (0.25f);

        const auto changes = controller.syncPluginParams();
        expectEquals (changes.size(), (size_t) 1, "exactly one exposed param changed");
        if (changes.size() == 1)
        {
            expectEquals (changes[0].nodeId, result.id);
            expectEquals (changes[0].paramId, paramId);
            expectWithinAbsoluteError (changes[0].value, 0.25f, 1.0e-3f);
        }

        // Constant 1.0 input should come out near 0.25.
        // The first block after a change pushes it.
        juce::AudioBuffer<float> buffer (2, 256);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, 1.0f);
            buffer.setSample (1, i, 1.0f);
        }

        juce::MidiBuffer midi;
        processor->processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.25f, 1.0e-2f,
                                   "the plugin's DSP should have applied the new gain, not the 0.5 default");
        expectWithinAbsoluteError (buffer.getSample (1, 0), 0.25f, 1.0e-2f);

        processor->releaseResources();
    }

    // The fixture reports 256 samples. The host must relay it.
    void runLatencyReportedTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "loadPlugin should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        expectEquals (processor->getLatencySamples(), 0, "no latency reported before the plugin is ever activated");

        processor->prepareToPlay (testSampleRate, testBlockSize);
        expectEquals (processor->getLatencySamples(), 256, "should match the fixture's fixed clap.latency value");

        processor->releaseResources();
    }

    //==============================================================================
    void runInstrumentLoadTest()
    {
        PluginHost host;
        const auto result = host.loadPlugin (synthPluginPath(), "CLAP", testSampleRate, testBlockSize);

        expect (result.instance != nullptr, "the synth fixture should load: " + result.error);
        if (result.instance == nullptr)
            return;

        expect (result.description.isInstrument, "the \"instrument\" CLAP feature should mark it as an instrument");
        expectEquals (result.description.category, juce::String ("Instrument"));
        expectEquals (result.instance->getBusCount (true), 0, "no audio input port means no input bus at all");
        expectEquals (result.instance->getTotalNumInputChannels(), 0);
        expectEquals (result.instance->getTotalNumOutputChannels(), 2);
        expect (result.instance->acceptsMidi(), "an input note port should make the plugin accept MIDI");
        expect (result.instance->producesMidi(), "an output note port should make the plugin produce MIDI");
    }

    void runInstrumentMidiRenderTest()
    {
        PluginHost host;
        auto result = host.loadPlugin (synthPluginPath(), "CLAP", testSampleRate, testBlockSize);
        expect (result.instance != nullptr, result.error);
        if (result.instance == nullptr)
            return;

        auto& synth = *result.instance;
        synth.prepareToPlay (testSampleRate, testBlockSize);

        // Block 1: raw MIDI CC at 10.
        // CLAP note on at 64.
        juce::AudioBuffer<float> buffer (2, 256);
        buffer.clear();
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::controllerEvent (1, 7, 100), 10);
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 64);

        synth.processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 63), 0.0f, 1.0e-6f, "silent before the note on");
        expectWithinAbsoluteError (buffer.getSample (0, 64), 1.0f, 1.0e-6f, "sounding from the note on's exact sample");
        expectWithinAbsoluteError (buffer.getSample (1, 255), 1.0f, 1.0e-6f);

        expect (midiContains (midi, 64, [] (const juce::MidiMessage& m)
                              { return m.isNoteOn() && m.getNoteNumber() == 60 && m.getVelocity() == 127 && m.getChannel() == 1; }),
                "the plugin's echoed CLAP note on should come back as a MIDI note on at the same sample");
        expect (midiContains (midi, 10, [] (const juce::MidiMessage& m)
                              { return m.isController() && m.getControllerNumber() == 7 && m.getControllerValue() == 100; }),
                "the CC should reach the plugin as raw MIDI and come back out");

        // Block 2: note off at 32.
        buffer.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 32);

        synth.processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 31), 1.0f, 1.0e-6f, "still held before the note off");
        expectWithinAbsoluteError (buffer.getSample (0, 32), 0.0f, 1.0e-6f, "silent from the note off's exact sample");
        expect (midiContains (midi, 32, [] (const juce::MidiMessage& m) { return m.isNoteOff() && m.getNoteNumber() == 60; }));

        synth.releaseResources();
    }

    void runInstrumentTransportTest()
    {
        PluginHost host;
        auto result = host.loadPlugin (synthPluginPath(), "CLAP", testSampleRate, testBlockSize);
        expect (result.instance != nullptr, result.error);
        if (result.instance == nullptr)
            return;

        auto& synth = *result.instance;
        FixedTempoPlayHead playHead;
        synth.setPlayHead (&playHead);
        synth.prepareToPlay (testSampleRate, testBlockSize);

        juce::AudioBuffer<float> buffer (2, 128);
        juce::MidiBuffer midi;
        synth.processBlock (buffer, midi);

        auto* tempo = synth.getParameters()[0];
        expect (tempo != nullptr);
        if (tempo != nullptr)
            expectWithinAbsoluteError (tempo->getValue(), 128.0f / 1000.0f, 1.0e-4f,
                                       "the fixture reports back the tempo it read from clap_event_transport");

        synth.setPlayHead (nullptr);
        synth.releaseResources();
    }

    //==============================================================================
    static juce::String synthSubId (const char* clapId)
    {
        return PluginIdentifier::make (synthPluginPath(), clapId);
    }

    void runNoteExpressionTest()
    {
        PluginHost host;
        auto result = host.loadPlugin (synthSubId ("com.loom.clapexpressiontestplugin"), "CLAP", testSampleRate, testBlockSize);
        expect (result.instance != nullptr, result.error);
        if (result.instance == nullptr)
            return;

        auto& plugin = *result.instance;
        plugin.prepareToPlay (testSampleRate, testBlockSize);

        // MPE member channel 2: note, bend +24 st, pressure, slide.
        juce::AudioBuffer<float> buffer (2, 128);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 100), 0);
        midi.addEvent (juce::MidiMessage::pitchWheel (2, 8192 + 4096), 10);
        midi.addEvent (juce::MidiMessage::channelPressureChange (2, 64), 20);
        midi.addEvent (juce::MidiMessage::controllerEvent (2, 74, 100), 30);
        plugin.processBlock (buffer, midi);

        const auto& params = plugin.getParameters();
        expectEquals (params.size(), 3);
        if (params.size() != 3)
            return;

        // Normalised against the fixture's ranges: tuning -120..120.
        expectWithinAbsoluteError (params[0]->getValue(), (float) ((24.0 + 120.0) / 240.0), 1.0e-3f, "member bend -> +24 st tuning");
        expectWithinAbsoluteError (params[1]->getValue(), 64.0f / 127.0f, 1.0e-3f, "channel pressure -> pressure");
        expectWithinAbsoluteError (params[2]->getValue(), 100.0f / 127.0f, 1.0e-3f, "CC74 -> brightness");

        // Master channel bend adds to every held note.
        buffer.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::pitchWheel (1, 16383), 0);
        plugin.processBlock (buffer, midi);
        expectWithinAbsoluteError (params[0]->getValue(), (float) ((24.0 + 2.0 * 8191.0 / 8192.0 + 120.0) / 240.0), 1.0e-3f,
                                   "master bend adds +2 st to the member channel's note");

        plugin.releaseResources();
    }

    // The fixture's GUI is 300x120, then requests 600x400.
    // Sizes are physical pixels. The editor uses logical ones.
    void runGuiResizeTest()
    {
        PluginHost host;
        auto loaded = host.loadPlugin (testPluginPath(), "CLAP", testSampleRate, testBlockSize);
        expect (loaded.instance != nullptr, "the fixture plugin should load: " + loaded.error);
        if (loaded.instance == nullptr)
            return;

        PluginGuiManager guiManager;
        const NodeId id = 1;
        expect (guiManager.showEditor (id, loaded.instance.get()), "the fixture has a GUI");

        auto* editor = loaded.instance->getActiveEditor();
        expect (editor != nullptr && editor->getPeer() != nullptr, "the editor should be on screen");

        if (editor != nullptr && editor->getPeer() != nullptr)
        {
            const auto scale = editor->getPeer()->getPlatformScaleFactor()
                             * (double) juce::Desktop::getInstance().getGlobalScaleFactor();
            const int expectedW = juce::roundToInt (600.0 / scale);
            const int expectedH = juce::roundToInt (400.0 / scale);

            const auto deadline = juce::Time::getMillisecondCounter() + 3000;
            while (juce::Time::getMillisecondCounter() < deadline
                   && (editor->getWidth() != expectedW || editor->getHeight() != expectedH))
                juce::MessageManager::getInstance()->runDispatchLoopUntil (20);

            expectEquals (editor->getWidth(), expectedW, "width: the requested 600 physical pixels, in logical ones");
            expectEquals (editor->getHeight(), expectedH, "height: the requested 400 physical pixels, in logical ones");
        }

        guiManager.closeEditor (id);
    }
};

static ClapHostingTests clapHostingTests;

} // namespace loom
