#include "HardwareInputProcessor.h"
#include "NodeKindTraits.h"

#include "../App/LoomAudioEngine.h"
#include "../App/ProjectController.h"
#include "../Graph/ModulationRouter.h"

#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 256;

    using Input = HardwareInputProcessor;

    // A fake device input: `numChannels` channels, channel c holding the
    // constant value (c + 1) / 100, so every channel is recognisable.
    struct FakeDevice
    {
        std::vector<std::vector<float>> data;
        std::vector<const float*> pointers;

        FakeDevice (int numChannels, int numSamples)
        {
            for (int c = 0; c < numChannels; ++c)
                data.emplace_back ((size_t) numSamples, valueFor (c));
            for (auto& ch : data)
                pointers.push_back (ch.data());
        }

        static float valueFor (int channel) { return (float) (channel + 1) / 100.0f; }
    };

    // Ends the bus's callback however the test leaves, so no later test
    // inherits a published input.
    struct BusScope
    {
        BusScope (const FakeDevice& device, int numSamples)
        {
            HardwareInputBus::get().beginCallback (device.pointers.data(), (int) device.pointers.size(), numSamples);
        }
        ~BusScope() { HardwareInputBus::get().endCallback(); }
    };

    struct Rendered { float left; float right; };

    Rendered renderOnce (Input& input, int numSamples = blockSize)
    {
        juce::AudioBuffer<float> buffer (2, numSamples);
        buffer.clear();
        juce::MidiBuffer midi;
        input.processBlock (buffer, midi);
        return { buffer.getSample (0, numSamples - 1), buffer.getSample (1, numSamples - 1) };
    }
}

class HardwareInputProcessorTests final : public juce::UnitTest
{
public:
    HardwareInputProcessorTests() : juce::UnitTest ("HardwareInputProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("no device callback: silence, no signal source");
        runInactiveBusTest();

        beginTest ("stereo pair and mono choices read the right device channels");
        runChannelSelectionTest();

        beginTest ("pass offset: each sub-block reads its own slice, never past the callback");
        runPassOffsetTest();

        beginTest ("engine: device input reaches Output through sub-blocks, export path renders silence");
        runEngineTest();
    }

private:
    void runInactiveBusTest()
    {
        HardwareInputBus::get().endCallback();
        Input input;
        input.prepareToPlay (sampleRate, blockSize);
        const auto out = renderOnce (input);
        expectEquals (out.left, 0.0f);
        expectEquals (out.right, 0.0f);
        expect (! input.hasSignalSource());
    }

    void runChannelSelectionTest()
    {
        FakeDevice device (4, blockSize);
        BusScope scope (device, blockSize);

        Input input;
        input.prepareToPlay (sampleRate, blockSize);

        auto out = renderOnce (input);
        expectEquals (out.left, FakeDevice::valueFor (0), "default 1/2: left is channel 1");
        expectEquals (out.right, FakeDevice::valueFor (1), "default 1/2: right is channel 2");
        expect (input.hasSignalSource());

        input.setParamValue (Input::channelParamId, 1.0f);
        out = renderOnce (input);
        expectEquals (out.left, FakeDevice::valueFor (2), "3/4: left is channel 3");
        expectEquals (out.right, FakeDevice::valueFor (3), "3/4: right is channel 4");

        input.setParamValue (Input::channelParamId, (float) (Input::stereoChoices + 2));
        out = renderOnce (input);
        expectEquals (out.left, FakeDevice::valueFor (2), "mono 3 on the left");
        expectEquals (out.right, FakeDevice::valueFor (2), "mono 3 on the right too");
    }

    void runPassOffsetTest()
    {
        // One channel pair holding its own sample index, so a read shows
        // exactly which slice it got.
        std::vector<float> ramp ((size_t) blockSize);
        for (int i = 0; i < blockSize; ++i)
            ramp[(size_t) i] = (float) i;
        const float* pointers[2] = { ramp.data(), ramp.data() };

        auto& bus = HardwareInputBus::get();
        bus.beginCallback (pointers, 2, blockSize);

        bus.setPassOffset (64);
        const float* slice = bus.getChannel (0, 64);
        expect (slice != nullptr);
        if (slice != nullptr)
        {
            expectEquals (slice[0], 64.0f);
            expectEquals (slice[63], 127.0f);
        }

        bus.setPassOffset (blockSize - 32);
        expect (bus.getChannel (0, 32) != nullptr, "the callback's last 32 samples");
        expect (bus.getChannel (0, 33) == nullptr, "one sample past the callback");
        expect (bus.getChannel (2, 8) == nullptr, "a channel the device does not have");
        expect (bus.getChannel (-1, 8) == nullptr);

        bus.endCallback();
        bus.setPassOffset (0);
        expect (bus.getChannel (0, 1) == nullptr, "inactive after endCallback");
    }

    void runEngineTest()
    {
        ProjectController controller;
        const auto input = controller.addNode (NodeKind::HardwareInput, {});
        const auto output = controller.addNode (NodeKind::Output, {});
        expect (controller.connectEdge (input, Input::audioOutPortId, output, 1) != invalidEdgeId);

        auto& graph = controller.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        SamplePreviewPlayer preview;
        preview.prepareToPlay (sampleRate);
        LoomAudioEngine engine (graph, controller.getTransportState(), controller.getModulationRouter(), preview);
        engine.prepareInput (2, blockSize);

        // Sub-blocks of 64 need a route to exist; a default one is skipped
        // safely by deliverBlock (LoomAudioEngineTests' own trick).
        engine.setModulationBlockSize (64);
        ModulationSnapshot snapshot;
        snapshot.count = 1;
        controller.getModulationRouter().publish (std::move (snapshot));
        controller.getModulationRouter().deliverBlock();

        // Left carries the sample index, right its negative, so a wrong
        // pass offset or a swapped channel both show.
        std::vector<float> left ((size_t) blockSize), right ((size_t) blockSize);
        for (int i = 0; i < blockSize; ++i)
        {
            left[(size_t) i] = (float) i / (float) blockSize;
            right[(size_t) i] = -(float) i / (float) blockSize;
        }
        const float* ins[2] = { left.data(), right.data() };

        juce::AudioBuffer<float> out (2, blockSize);
        out.clear();
        float* outs[2] = { out.getWritePointer (0), out.getWritePointer (1) };
        engine.audioDeviceIOCallbackWithContext (ins, 2, outs, 2, blockSize, {});

        int mismatches = 0;
        for (int i = 0; i < blockSize; ++i)
            if (out.getSample (0, i) != left[(size_t) i] || out.getSample (1, i) != right[(size_t) i])
                ++mismatches;
        expectEquals (mismatches, 0, "Output carries the device input sample for sample across 4 sub-blocks");
        expect (HardwareInputBus::get().getChannel (0, 1) == nullptr, "the bus is withdrawn after the callback");

        // Song export renders the graph with no device callback running.
        juce::AudioBuffer<float> offline (2, blockSize);
        offline.clear();
        juce::MidiBuffer midi;
        graph.processBlock (offline, midi);
        expectEquals (offline.getMagnitude (0, blockSize), 0.0f, "no live input leaks into an offline render");

        graph.releaseResources();
    }
};

static HardwareInputProcessorTests hardwareInputProcessorTests;

} // namespace loom
