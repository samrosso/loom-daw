#include "PianoInputProcessor.h"

#include <juce_core/juce_core.h>

#include <cstring>
#include <thread>
#include <vector>

namespace loom
{

/**
    Drives PianoInputProcessor's callback-hand-off path directly (calling
    handleIncomingMidiMessage() the way a real juce::MidiInput device would,
    per this class's own doc comment on why that override is public) rather
    than through real hardware, which no CI machine can guarantee - the same
    approach MidiControllerHubTests.cpp takes for the identical AbstractFifo
    ring this processor copies.
*/
class PianoInputProcessorTests final : public juce::UnitTest
{
public:
    PianoInputProcessorTests() : juce::UnitTest ("PianoInputProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("messages pushed from a background thread all drain out midiOut in order, byte-for-byte, at sample 0");
        runRoundTripInOrderTest();

        beginTest ("a burst larger than the ring capacity drops the overflow without crashing; what fit still drains in order");
        runOverflowTest();

        beginTest ("closing the device releases every held note and sustain pedal, once");
        runCloseReleasesHeldTest();

        beginTest ("Stable timing places each message at its arrival time, one buffer late, across sub-blocks");
        runStableTimingTest();
    }

    static inline double fakeNowMs = 0.0;
    static double fakeClock() noexcept { return fakeNowMs; }

    // 48 kHz, 480-sample device buffer: 10 ms, 48 samples per ms.
    void runStableTimingTest()
    {
        PianoInputProcessor p;
        p.setClockForTest (&fakeClock);
        p.prepareToPlay (48000.0, 480);
        p.setParamValue (PianoInputProcessor::timingParamId, 1.0f);

        fakeNowMs = 1000.0;
        expect (renderBlock (p, 480).empty(), "first callback: anchors, nothing queued");

        // Two notes 2.5 ms and 7.5 ms into the next buffer period.
        fakeNowMs = 1002.5;
        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        fakeNowMs = 1007.5;
        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOn (1, 62, (juce::uint8) 100));

        // The next callback, split into two 240-sample sub-blocks.
        fakeNowMs = 1010.0;
        const auto first = renderBlock (p, 240);
        const auto second = renderBlock (p, 240);

        expect (first.size() == 1 && first[0].first == 120 && first[0].second.getNoteNumber() == 60,
                "2.5 ms in lands 120 samples into the first sub-block");
        expect (second.size() == 1 && second[0].first == 120 && second[0].second.getNoteNumber() == 62,
                "7.5 ms in waits for the second sub-block, 120 samples in");

        // Direct puts the same arrivals both at sample 0 of one block.
        p.setParamValue (PianoInputProcessor::timingParamId, 0.0f);
        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOff (1, 60));
        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOff (1, 62));
        const auto direct = renderBlock (p, 480);
        expect (direct.size() == 2 && direct[0].first == 0 && direct[1].first == 0, "Direct: everything at sample 0");
    }

    // MIDI debug pass: a key or pedal held while the device closes must not
    // ring forever downstream.
    void runCloseReleasesHeldTest()
    {
        PianoInputProcessor p;
        p.prepareToPlay (44100.0, 512);

        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100));
        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOn (3, 40, (juce::uint8) 100));
        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::controllerEvent (1, 64, 127));
        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOff (1, 64));
        expectEquals ((int) renderBlock (p, 512).size(), 5, "the five messages pass through as before");

        // Queued before the close, drained in the same block as the release.
        p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOn (2, 70, (juce::uint8) 100));
        p.closeDevice();
        const auto released = renderBlock (p, 512);

        int offsets = 0;
        bool off60 = false, off40 = false, off70 = false, pedalUp = false, stray = false;
        for (const auto& [pos, msg] : released)
        {
            if (pos != 0)
                stray = true;
            if (msg.isNoteOff())
            {
                ++offsets;
                off60 = off60 || (msg.getChannel() == 1 && msg.getNoteNumber() == 60);
                off40 = off40 || (msg.getChannel() == 3 && msg.getNoteNumber() == 40);
                off70 = off70 || (msg.getChannel() == 2 && msg.getNoteNumber() == 70);
                stray = stray || msg.getNoteNumber() == 64;
            }
            else if (msg.isSustainPedalOff())
            {
                pedalUp = pedalUp || msg.getChannel() == 1;
            }
        }

        expect (off60 && off40 && off70 && offsets == 3,
                "every held note gets exactly one Note Off on its own channel, the released 64 none");
        expect (pedalUp, "the held sustain pedal on channel 1 is lifted");
        expect (! stray, "everything lands at sample 0, nothing for the already released note");
        expect (renderBlock (p, 512).empty(), "the release is sent once, not again next block");
    }

private:
    // Renders one block and returns every MIDI event that came out, paired
    // with its sample offset.
    static std::vector<std::pair<int, juce::MidiMessage>> renderBlock (PianoInputProcessor& p, int numSamples)
    {
        juce::AudioBuffer<float> buffer (1, numSamples);   // ignored - no audio buses
        juce::MidiBuffer midiOut;
        p.processBlock (buffer, midiOut);

        std::vector<std::pair<int, juce::MidiMessage>> out;
        for (const auto meta : midiOut)
            out.emplace_back (meta.samplePosition, meta.getMessage());
        return out;
    }

    void runRoundTripInOrderTest()
    {
        PianoInputProcessor p;
        p.prepareToPlay (44100.0, 512);

        constexpr int burstSize = 32;

        // Push from a real background thread, as MidiControllerHubTests does,
        // to exercise the single-producer/single-consumer boundary for real.
        // Each message encodes its own push index in its controller value so
        // ordering (not just count) can be verified.
        std::thread midiThread ([&p]
        {
            for (int i = 0; i < burstSize; ++i)
                p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::controllerEvent (1, 20, (juce::uint8) i));
        });
        midiThread.join();

        const auto drained = renderBlock (p, 512);
        expectEquals ((int) drained.size(), burstSize, "every pushed message should drain from one processBlock call");

        bool inOrderAtZero = true;
        for (int i = 0; i < (int) drained.size(); ++i)
            if (drained[(size_t) i].first != 0 || (int) drained[(size_t) i].second.getControllerValue() != i)
            {
                inOrderAtZero = false;
                break;
            }
        expect (inOrderAtZero,
                "messages come back in exactly the order they were pushed, each at sample offset 0, byte-for-byte");

        expect (renderBlock (p, 512).empty(), "a second block after the burst drained is empty");
    }

    void runOverflowTest()
    {
        PianoInputProcessor p;
        p.prepareToPlay (44100.0, 512);

        // AbstractFifo's usable capacity is one less than its declared size
        // (one slot is a full/empty sentinel) - fifoCapacity is 512, so 511
        // fit. Push well past that in one go with no drain in between.
        constexpr int pushed = 700;
        constexpr int expectedKept = 511;

        for (int i = 0; i < pushed; ++i)
            p.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOn (1, i % 128, (juce::uint8) 100));

        const auto drained = renderBlock (p, 512);
        expectEquals ((int) drained.size(), expectedKept,
                      "an over-capacity burst keeps exactly the usable capacity and drops the rest without crashing");

        // Verify order + sample-0 offset with a single boolean walk rather
        // than 500+ individual assertions, same shape MidiControllerHubTests'
        // own concurrency stress test uses.
        bool intactAndInOrder = true;
        for (int i = 0; i < (int) drained.size(); ++i)
            if (drained[(size_t) i].first != 0 || drained[(size_t) i].second.getNoteNumber() != i % 128)
            {
                intactAndInOrder = false;
                break;
            }
        expect (intactAndInOrder, "the messages that did fit still drain in their original order, all at sample 0");
    }
};

static PianoInputProcessorTests pianoInputProcessorTests;

} // namespace loom
