#include "ArrangementLane.h"
#include "AudioSwitchProcessor.h"
#include "MidiSwitchProcessor.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <memory>
#include <vector>

namespace loom
{

namespace
{
    using Seg = ArrangementLaneSnapshot::Segment;
    constexpr auto In = LaneSegmentKind::Input;
    constexpr auto Off = LaneSegmentKind::Off;
    constexpr auto Auto = LaneSegmentKind::Auto;

    std::unique_ptr<ArrangementLaneSnapshot> makeLane (std::vector<Seg> segments, double songBeats, bool attached = true)
    {
        auto lane = std::make_unique<ArrangementLaneSnapshot>();
        lane->enabled = true;
        lane->attached = attached;
        lane->songLengthBeats = songBeats;
        lane->count = (int) segments.size();
        for (size_t i = 0; i < segments.size(); ++i)
            lane->segments[i] = segments[i];
        return lane;
    }

    void jumpTo (TransportState& t, double beats)
    {
        t.requestSeekBeats (beats);
        t.applyPendingSeek();
    }

    // --- MidiSwitch harness: 800 samples a beat, quarter-beat blocks ---
    constexpr double midiRate = 800.0;
    constexpr int midiBlock = 200;

    struct MidiRig
    {
        TransportState transport;
        std::shared_ptr<MidiSwitchState> state = std::make_shared<MidiSwitchState>();
        std::unique_ptr<MidiSwitchOutputProcessor> proc;
        juce::AudioBuffer<float> buffer { 0, midiBlock };
        juce::MidiBuffer midi;

        explicit MidiRig (MidiSwitchMode mode, std::vector<MidiSwitchRotationStep> rotation = {})
        {
            transport.setSampleRate (midiRate);
            transport.setTempo (60.0);
            proc = std::make_unique<MidiSwitchOutputProcessor> (state, MidiSwitchState::maxInputs);
            proc->setPlayHead (&transport);
            proc->prepareToPlay (midiRate, midiBlock);
            proc->setSwitchState (mode, 1, 1, rotation, {}, { 1, 2 });   // 1-beat grid
        }

        // One block. `notes` go into input `port` (note-ons at their offsets).
        void block (PortId port = 0, std::vector<MidiSwitchInputSlot::Event> notes = {},
                    std::vector<MidiSwitchInputSlot::Event> trigger = {})
        {
            for (PortId p = 1; p <= 2; ++p)
            {
                MidiSwitchInputSlot slot;
                slot.numSamples = midiBlock;
                if (p == port)
                    for (const auto& n : notes)
                        slot.events[(size_t) slot.count++] = n;
                state->inputSlots[(size_t) (p - 1)].publish (slot);
            }

            MidiSwitchInputSlot trig;
            trig.numSamples = midiBlock;
            for (const auto& n : trigger)
                trig.events[(size_t) trig.count++] = n;
            state->triggerSlot.publish (trig);

            midi.clear();
            proc->processBlock (buffer, midi);
            transport.advance (midiBlock);
        }

        bool sawNoteOff (int pitch, int sample) const
        {
            for (const auto m : midi)
                if (m.getMessage().isNoteOff() && m.getMessage().getNoteNumber() == pitch && m.samplePosition == sample)
                    return true;
            return false;
        }
    };

    // --- AudioSwitch harness: 48kHz, 120 BPM (24000 samples a beat) ---
    constexpr double audioRate = 48000.0;
    constexpr int audioBlock = 480;

    struct AudioRig
    {
        TransportState transport;
        AudioSwitchProcessor proc;
        juce::AudioBuffer<float> buffer;
        std::vector<float> outL;   // every rendered output sample, in order

        explicit AudioRig (AudioSwitchMode mode, std::vector<AudioSwitchRotationStep> rotation = {})
        {
            transport.setSampleRate (audioRate);
            transport.setTempo (120.0);
            proc.setPlayHead (&transport);
            proc.prepareToPlay (audioRate, audioBlock);
            proc.setSwitchState (mode, 1, 1, rotation, {}, { 1, 2 });
            buffer.setSize (juce::jmax (proc.getTotalNumInputChannels(), proc.getTotalNumOutputChannels()), audioBlock);
        }

        // Input 1 is DC 1.0, input 2 is DC 0.5.
        void block (juce::MidiBuffer midi = {})
        {
            buffer.clear();
            for (int i = 0; i < audioBlock; ++i)
            {
                buffer.setSample (0, i, 1.0f);
                buffer.setSample (1, i, 1.0f);
                buffer.setSample (2, i, 0.5f);
                buffer.setSample (3, i, 0.5f);
            }
            proc.processBlock (buffer, midi);
            for (int i = 0; i < audioBlock; ++i)
                outL.push_back (buffer.getSample (0, i));
            transport.advance (audioBlock);
        }

        void blocks (int n) { for (int i = 0; i < n; ++i) block(); }

        float maxStep (size_t from, size_t to) const
        {
            float worst = 0.0f;
            for (size_t i = juce::jmax<size_t> (from, 1); i < juce::jmin (to, outL.size()); ++i)
                worst = juce::jmax (worst, std::abs (outL[i] - outL[i - 1]));
            return worst;
        }
    };
}

/**
    Arrangement panel, phase 3: MidiSwitch and AudioSwitch following a
    published arrangement lane. Driven offline with a bare TransportState,
    the same style as MidiSwitchProcessorTests / AudioSwitchProcessorTests.
*/
class SwitchArrangementTests final : public juce::UnitTest
{
public:
    SwitchArrangementTests() : juce::UnitTest ("SwitchArrangement", "Loom") {}

    void runTest() override
    {
        runMidiTests();
        runAudioTests();
    }

private:
    void runMidiTests()
    {
        beginTest ("MidiSwitch: an Input segment switches on its exact sample and releases the outgoing notes there");
        {
            MidiRig rig (MidiSwitchMode::Manual);
            rig.proc->setArrangementLane (*makeLane ({ { 0.0, In, 1 }, { 1.375, In, 2 } }, 4.0));

            rig.block (1, { { 0, true, 60, 1.0f } });
            expectEquals (rig.proc->getActiveInput(), (PortId) 1);
            for (int i = 0; i < 4; ++i)
                rig.block();   // up to beat 1.25

            rig.block();       // [1.25, 1.5): the boundary is 100 samples in
            expectEquals (rig.proc->getActiveInput(), (PortId) 2);
            expect (rig.sawNoteOff (60, 100), "the note from input 1 must be released on the boundary's own sample");
        }

        beginTest ("MidiSwitch: entering an Auto segment plays the Sequence step at the song position");
        {
            // One-beat steps anchored at bar 1: beat 3 is step 1 (input 2).
            MidiRig rig (MidiSwitchMode::Sequence, { { 1, 1 }, { 2, 1 } });
            rig.proc->setArrangementLane (*makeLane ({ { 0.0, Auto, 0 }, { 1.0, In, 1 }, { 3.0, Auto, 0 } }, 8.0));

            for (int i = 0; i < 12; ++i) rig.block();   // up to beat 3
            expectEquals (rig.proc->getActiveInput(), (PortId) 1, "the In 1 segment holds input 1");

            rig.block();   // [3.0, 3.25): the second Auto segment starts
            expectEquals (rig.proc->getActiveInput(), (PortId) 2, "Auto picks the step at beat 3, not step 0");
            for (int i = 0; i < 3; ++i) rig.block();
            expectEquals (rig.proc->getActiveInput(), (PortId) 1, "and the sequence carries on at beat 4");
        }

        beginTest ("MidiSwitch: a seek mid-segment re-resolves the lane at the new position");
        {
            MidiRig rig (MidiSwitchMode::Manual);
            rig.proc->setArrangementLane (*makeLane ({ { 0.0, In, 1 }, { 2.0, In, 2 } }, 4.0));

            rig.block();
            rig.block();
            expectEquals (rig.proc->getActiveInput(), (PortId) 1);

            jumpTo (rig.transport, 2.5);
            rig.block();
            expectEquals (rig.proc->getActiveInput(), (PortId) 2, "seek forward lands in the In 2 segment");

            jumpTo (rig.transport, 0.5);
            rig.block();
            expectEquals (rig.proc->getActiveInput(), (PortId) 1, "seek back lands in the In 1 segment");
        }

    }

    void runAudioTests()
    {
        constexpr int beat = 24000;

        beginTest ("AudioSwitch: an Input segment starts its crossfade on the exact sample");
        {
            AudioRig rig (AudioSwitchMode::Manual);
            // In 2 from beat 0.51: sample 12240, 240 samples into block 25.
            rig.proc.setArrangementLane (*makeLane ({ { 0.0, In, 1 }, { 0.51, In, 2 } }, 4.0));
            rig.blocks (26);

            expectWithinAbsoluteError (rig.outL[12239], 1.0f, 1.0e-6f, "input 1 untouched up to the boundary");
            expect (std::abs (rig.outL[12241] - 1.0f) > 1.0e-6f, "the fade starts on the boundary sample");
            expectEquals (rig.proc.getActiveInput(), (PortId) 2);
            rig.blocks (2);
            expectWithinAbsoluteError (rig.outL.back(), 0.5f, 1.0e-6f, "input 2 at full level once the fade is done");
        }

        beginTest ("AudioSwitch: Off fades to silence and back in, with no click");
        {
            AudioRig rig (AudioSwitchMode::Manual);
            rig.proc.setArrangementLane (*makeLane ({ { 0.0, In, 1 }, { 1.0, Off, 0 }, { 2.0, In, 1 } }, 4.0));
            rig.blocks (3 * beat / audioBlock);

            expectWithinAbsoluteError (rig.outL[(size_t) beat - 1], 1.0f, 1.0e-6f);
            expectWithinAbsoluteError (rig.outL[(size_t) beat + 1000], 0.0f, 1.0e-6f, "silent after the fade out");
            expectEquals (rig.proc.getActiveInput(), (PortId) 1);
            expectWithinAbsoluteError (rig.outL[(size_t) (2 * beat) + 1000], 1.0f, 1.0e-6f, "back at full level after the fade in");

            // An equal-power fade over 384 samples moves at most ~pi/2/384
            // per sample; a hard cut would step by 1.0.
            expect (rig.maxStep ((size_t) beat - 10, (size_t) beat + 500) < 0.01f, "no click fading out");
            expect (rig.maxStep ((size_t) (2 * beat) - 10, (size_t) (2 * beat) + 500) < 0.01f, "no click fading in");
        }

        beginTest ("AudioSwitch: entering an Auto segment plays the Sequence step at the song position");
        {
            AudioRig rig (AudioSwitchMode::Sequence, { { 1, 1 }, { 2, 1 } });
            rig.proc.setArrangementLane (*makeLane ({ { 0.0, Auto, 0 }, { 1.0, In, 1 }, { 3.0, Auto, 0 } }, 8.0));
            rig.blocks (3 * beat / audioBlock);
            expectEquals (rig.proc.getActiveInput(), (PortId) 1, "the In 1 segment holds input 1");
            rig.block();
            expectEquals (rig.proc.getActiveInput(), (PortId) 2, "Auto picks the step at beat 3, not step 0");
        }

    }
};

static SwitchArrangementTests switchArrangementTests;

} // namespace loom
