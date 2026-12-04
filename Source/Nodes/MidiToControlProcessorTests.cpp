#include "MidiToControlProcessor.h"

#include "../App/ProjectController.h"
#include "../Graph/ModulationRouter.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <memory>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    using M2C = MidiToControlProcessor;

    // One processor with its own five cells. Each cell is 128 KB, so heap.
    struct Harness
    {
        M2C node;
        std::array<std::unique_ptr<SourceValueBlock>, M2C::numOutputs> cells;

        explicit Harness (float smoothMs = 0.0f)
        {
            for (int o = 0; o < M2C::numOutputs; ++o)
            {
                cells[(size_t) o] = std::make_unique<SourceValueBlock>();
                node.setOutputCell ((M2C::Output) o, cells[(size_t) o].get());
            }
            node.setParamValue (M2C::smoothParamId, smoothMs);
            node.prepareToPlay (sampleRate, blockSize);
        }

        void run (juce::MidiBuffer midi = {})
        {
            juce::AudioBuffer<float> buffer (0, blockSize);
            node.processBlock (buffer, midi);
        }

        float at (M2C::Output o, int sample) const { return cells[(size_t) o]->samples[(size_t) sample]; }
        float last (M2C::Output o) const { return cells[(size_t) o]->last(); }
    };

    juce::MidiBuffer events (std::initializer_list<std::pair<juce::MidiMessage, int>> list)
    {
        juce::MidiBuffer b;
        for (const auto& [msg, pos] : list)
            b.addEvent (msg, pos);
        return b;
    }

    juce::MidiMessage on (int note, int velocity) { return juce::MidiMessage::noteOn (1, note, (juce::uint8) velocity); }
    juce::MidiMessage off (int note) { return juce::MidiMessage::noteOff (1, note); }

    // A route target that keeps the last value each delivery path handed it.
    struct LastValueTarget final : public ParameterizedNode
    {
        float last = -999.0f;
        float peak = -999.0f;
        void setParamValue (uint32_t, float value) override { last = value; peak = juce::jmax (peak, value); }
        void setParamValueRamp (uint32_t, const float* values, int numSamples) override
        {
            for (int i = 0; i < numSamples; ++i)
                peak = juce::jmax (peak, values[i]);
            if (numSamples > 0)
                last = values[numSamples - 1];
        }
    };
}

class MidiToControlProcessorTests final : public juce::UnitTest
{
public:
    MidiToControlProcessorTests() : juce::UnitTest ("MidiToControlProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("mapping: pitch over Low..High clamps and inverts, bend reaches exactly -1 and +1");
        runMappingTest();

        beginTest ("notes: last-note priority, values hold after the last Note Off, events land on their sample");
        runNoteTest();

        beginTest ("CC memory, channel pressure, and poly pressure following the sounding note");
        runControllerTest();

        beginTest ("smooth: outputs slew along 1 - c^n, 0 ms jumps");
        runSmoothTest();

        beginTest ("router: a MIDI step reaches its target at its own value, never doubled by extrapolation");
        runRouterStepTest();

        beginTest ("Bend port stays bipolar and the rest unipolar after a save and load");
        runRangeRoundTripTest();
    }

private:
    void runMappingTest()
    {
        expectEquals (M2C::mapPitch (36, 36, 96), 0.0f);
        expectEquals (M2C::mapPitch (96, 36, 96), 1.0f);
        expectWithinAbsoluteError (M2C::mapPitch (66, 36, 96), 0.5f, 1.0e-6f);
        expectEquals (M2C::mapPitch (10, 36, 96), 0.0f, "below Low clamps");
        expectEquals (M2C::mapPitch (120, 36, 96), 1.0f, "above High clamps");
        expectEquals (M2C::mapPitch (36, 96, 36), 1.0f, "High below Low inverts");
        expectEquals (M2C::mapPitch (60, 60, 60), 1.0f, "Low == High is a step");
        expectEquals (M2C::mapPitch (59, 60, 60), 0.0f);

        expectEquals (M2C::mapBend (8192), 0.0f);
        expectEquals (M2C::mapBend (0), -1.0f);
        expectEquals (M2C::mapBend (16383), 1.0f);
    }

    void runNoteTest()
    {
        Harness h;
        h.node.setParamValue (M2C::lowNoteParamId, 48.0f);
        h.node.setParamValue (M2C::highNoteParamId, 72.0f);

        h.run (events ({ { on (60, 127), 100 } }));
        expectEquals (h.at (M2C::pitch, 99), 0.0f, "nothing before the Note On's sample");
        expectEquals (h.at (M2C::pitch, 100), 0.5f, "pitch on the Note On's own sample");
        expectEquals (h.at (M2C::velocity, 100), 1.0f);

        h.run (events ({ { on (72, 64), 0 } }));
        expectEquals (h.last (M2C::pitch), 1.0f, "newest note wins");
        expectWithinAbsoluteError (h.last (M2C::velocity), 64.0f / 127.0f, 1.0e-6f);

        h.run (events ({ { off (72), 0 } }));
        expectEquals (h.last (M2C::pitch), 0.5f, "back to the note still held");
        expectWithinAbsoluteError (h.last (M2C::velocity), 64.0f / 127.0f, 1.0e-6f, "velocity is the newest Note On's");

        h.run (events ({ { off (60), 0 } }));
        expectEquals (h.last (M2C::pitch), 0.5f, "pitch holds once nothing is held");
        expectWithinAbsoluteError (h.last (M2C::velocity), 64.0f / 127.0f, 1.0e-6f, "velocity holds");

        h.node.setParamValue (M2C::highNoteParamId, 60.0f);
        h.run();
        expectEquals (h.last (M2C::pitch), 1.0f, "a High Note move remaps the held note");

        // A repeated Note On for one pitch needs only one Note Off.
        h.run (events ({ { on (50, 100), 0 }, { on (55, 100), 1 }, { on (50, 100), 2 }, { off (50), 3 } }));
        expectEquals (h.last (M2C::pitch), M2C::mapPitch (55, 48, 60), "the repeated pitch is gone from the stack");
    }

    void runControllerTest()
    {
        Harness h;
        h.node.setParamValue (M2C::ccNumberParamId, 74.0f);

        h.run (events ({ { juce::MidiMessage::controllerEvent (1, 1, 127), 0 },
                         { juce::MidiMessage::controllerEvent (3, 74, 100), 10 } }));
        expectWithinAbsoluteError (h.last (M2C::cc), 100.0f / 127.0f, 1.0e-6f, "only the chosen CC, any channel");

        h.run (events ({ { juce::MidiMessage::channelPressureChange (1, 90), 0 } }));
        expectWithinAbsoluteError (h.last (M2C::aftertouch), 90.0f / 127.0f, 1.0e-6f);

        h.run (events ({ { on (60, 100), 0 },
                         { juce::MidiMessage::aftertouchChange (1, 61, 10), 1 } }));
        expectWithinAbsoluteError (h.last (M2C::aftertouch), 90.0f / 127.0f, 1.0e-6f, "pressure for another note is ignored");

        h.run (events ({ { juce::MidiMessage::aftertouchChange (1, 60, 20), 0 } }));
        expectWithinAbsoluteError (h.last (M2C::aftertouch), 20.0f / 127.0f, 1.0e-6f, "pressure for the sounding note");

        h.run (events ({ { on (64, 100), 0 }, { juce::MidiMessage::aftertouchChange (1, 64, 50), 1 } }));
        expectWithinAbsoluteError (h.last (M2C::aftertouch), 50.0f / 127.0f, 1.0e-6f);
        h.run (events ({ { off (64), 0 } }));
        expectWithinAbsoluteError (h.last (M2C::aftertouch), 20.0f / 127.0f, 1.0e-6f,
                                   "falling back to the held note restores its own pressure");

        h.run (events ({ { juce::MidiMessage::pitchWheel (1, 0), 0 } }));
        expectEquals (h.last (M2C::bend), -1.0f);

        h.node.setParamValue (M2C::ccNumberParamId, 1.0f);
        h.run();
        expectEquals (h.last (M2C::cc), 1.0f, "switching CC Number shows CC 1's earlier value at once");
    }

    void runSmoothTest()
    {
        Harness h (10.0f);
        h.run (events ({ { juce::MidiMessage::controllerEvent (1, 1, 127), 0 } }));

        const float c = M2C::smoothingCoefficient (10.0f, sampleRate);
        for (const int i : { 0, 47, 479 })
            expectWithinAbsoluteError (h.at (M2C::cc, i), 1.0f - std::pow (c, (float) (i + 1)), 1.0e-4f,
                                       "sample " + juce::String (i));
        expectEquals (h.at (M2C::velocity, 511), 0.0f, "untouched outputs stay at rest");

        Harness instant;
        instant.run (events ({ { juce::MidiMessage::controllerEvent (1, 1, 127), 5 } }));
        expectEquals (instant.at (M2C::cc, 5), 1.0f);
    }

    void runRouterStepTest()
    {
        ModulationRouter router;
        LastValueTarget target;
        M2C node;
        auto* cell = router.getOrCreateSourceValueCell (1, M2C::portIdFor (M2C::velocity));
        auto* base = router.getOrCreateBaseValueCell (2, 1);
        base->store (0.0f, std::memory_order_relaxed);
        node.setOutputCell (M2C::velocity, cell);
        node.setParamValue (M2C::smoothParamId, 0.0f);
        node.prepareToPlay (sampleRate, blockSize);

        ModulationSnapshot snap;
        snap.count = 1;
        snap.routes[0].target.nativeTarget = &target;
        snap.routes[0].target.nativeParamId = 1;
        snap.routes[0].sourceValue = cell;
        snap.routes[0].baseValue = base;
        snap.routes[0].amount = 1.0f;
        snap.routes[0].targetRange = { -1.0f, 1.0f };   // bipolar depth 0.5 * length 2: delivered == source
        snap.routes[0].sourceRange = { 0.0f, 1.0f };
        router.publish (std::move (snap));

        juce::AudioBuffer<float> buffer (0, blockSize);
        auto block = [&] (juce::MidiBuffer midi)
        {
            node.processBlock (buffer, midi);
            router.deliverBlock();
        };

        block ({});
        const float velocity = 64.0f / 127.0f;
        block (events ({ { on (60, 64), 100 } }));
        expectWithinAbsoluteError (target.last, velocity, 1.0e-4f, "the step's own block");
        expectWithinAbsoluteError (target.peak, velocity, 1.0e-4f, "no overshoot past the step");
        block ({});
        expectWithinAbsoluteError (target.last, velocity, 1.0e-4f, "the hold after it");

        // A Smooth glide must not overshoot either.
        node.setParamValue (M2C::smoothParamId, 5.0f);
        target.peak = -999.0f;
        const float louder = 100.0f / 127.0f;
        for (int i = 0; i < 8; ++i)
            block (i == 0 ? events ({ { on (60, 100), 0 } }) : juce::MidiBuffer {});
        expectWithinAbsoluteError (target.last, louder, 1.0e-4f, "the glide settles on the new velocity");
        expect (target.peak <= louder + 1.0e-4f, "a rising glide never passes where it settles");
    }

    void runRangeRoundTripTest()
    {
        const auto project = juce::File::createTempFile (".loomproj");
        NodeId id = invalidNodeId;
        {
            ProjectController controller;
            id = controller.addNode (NodeKind::MidiToControl, {});
            expect (controller.saveProjectToFile (project));
        }

        ProjectController reloaded;
        expect (reloaded.loadProjectFromFile (project, sampleRate, blockSize));
        project.deleteFile();

        const auto* d = reloaded.getGraphModel().getNodeDescriptor (id);
        expect (d != nullptr);
        if (d == nullptr)
            return;

        int controlOuts = 0;
        for (const auto& port : d->ports)
        {
            if (port.kind != PortKind::Control)
                continue;
            ++controlOuts;
            const bool isBend = port.id == M2C::portIdFor (M2C::bend);
            expectEquals (port.controlRangeMin, isBend ? -1.0f : 0.0f, port.name);
            expectEquals (port.controlRangeMax, 1.0f, port.name);
        }
        expectEquals (controlOuts, (int) M2C::numOutputs);

        // The reloaded live node writes the router's cells.
        auto* live = reloaded.getGraphModel().getLiveProcessor (id);
        expect (live != nullptr);
        if (live == nullptr)
            return;
        reloaded.setParam (id, M2C::smoothParamId, 0.0f);
        live->prepareToPlay (sampleRate, blockSize);
        juce::AudioBuffer<float> buffer (0, blockSize);
        auto midi = events ({ { juce::MidiMessage::pitchWheel (1, 16383), 0 } });
        live->processBlock (buffer, midi);
        const auto* cell = reloaded.getModulationRouter().getOrCreateSourceValueCell (id, M2C::portIdFor (M2C::bend));
        expectEquals (cell->last(), 1.0f);
    }
};

static MidiToControlProcessorTests midiToControlProcessorTests;

} // namespace loom
