#include "MidiClockProcessor.h"

#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;
    constexpr double bpm = 120.0;
    // One beat at 120 BPM and 48 kHz.
    constexpr int64_t beat = 24000;

    using Clock = MidiClockProcessor;

    struct Event
    {
        int64_t at = 0;
        bool on = false;
        int pitch = 0;
        int velocity = 0;
    };

    struct Input
    {
        int64_t at = 0;
        juce::MidiMessage message;
    };

    // Drives one clock through blocks against `transport` (or no play head
    // at all), feeding `inputs` at absolute samples, collecting every note.
    struct Harness
    {
        TransportState transport;
        Clock clock;
        int64_t rendered = 0;
        std::vector<Event> events;
        int otherMessages = 0;

        explicit Harness (bool playing, bool withPlayHead = true)
        {
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);
            if (playing)
                transport.play();
            else
                transport.stop();
            if (withPlayHead)
                clock.setPlayHead (&transport);
            clock.prepareToPlay (sampleRate, blockSize);
        }

        void run (int64_t totalSamples, const std::vector<Input>& inputs = {})
        {
            juce::AudioBuffer<float> buffer (0, blockSize);
            const int64_t end = rendered + totalSamples;
            while (rendered < end)
            {
                const int n = (int) juce::jmin<int64_t> (blockSize, end - rendered);
                buffer.setSize (0, n, false, false, true);
                juce::MidiBuffer midi;
                for (const auto& in : inputs)
                    if (in.at >= rendered && in.at < rendered + n)
                        midi.addEvent (in.message, (int) (in.at - rendered));

                transport.setPassLength (n);
                clock.processBlock (buffer, midi);

                for (const auto metadata : midi)
                {
                    const auto msg = metadata.getMessage();
                    if (msg.isNoteOn())
                        events.push_back ({ rendered + metadata.samplePosition, true, msg.getNoteNumber(), msg.getVelocity() });
                    else if (msg.isNoteOff())
                        events.push_back ({ rendered + metadata.samplePosition, false, msg.getNoteNumber(), 0 });
                    else
                        ++otherMessages;
                }

                transport.advance (n);
                rendered += n;
            }
        }

        std::vector<int64_t> onTimes() const
        {
            std::vector<int64_t> out;
            for (const auto& e : events)
                if (e.on)
                    out.push_back (e.at);
            return out;
        }

        std::vector<int64_t> offTimes() const
        {
            std::vector<int64_t> out;
            for (const auto& e : events)
                if (! e.on)
                    out.push_back (e.at);
            return out;
        }
    };

    Input noteOn (int64_t at, int pitch = 36) { return { at, juce::MidiMessage::noteOn (1, pitch, 0.8f) }; }
} // namespace

class MidiClockProcessorTests final : public juce::UnitTest
{
public:
    MidiClockProcessorTests() : juce::UnitTest ("MidiClockProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("sync: one pulse per Rate beats on the grid, Gate x interval long, Pitch and Velocity as set");
        runSyncGridTest();

        beginTest ("sync: a seek re-locks to the grid without a catch-up burst");
        runSeekTest();

        beginTest ("ms: one pulse every Rate ms from transport zero");
        runMsTest();

        beginTest ("transport: silent while stopped, Stop ends the sounding pulse");
        runStoppedTest();

        beginTest ("reset: a Note On restarts the clock at its sample, in both modes, never passed through");
        runResetTest();

    }

private:
    void runSyncGridTest()
    {
        Harness h (true);
        h.clock.setParamValue (Clock::pitchParamId, 42.4f);
        h.clock.setParamValue (Clock::velocityParamId, 90.0f);
        h.run (beat * 4 + 100);

        const auto ons = h.onTimes();
        expectEquals ((int) ons.size(), 5, "beats 0..4");
        for (size_t i = 0; i < ons.size(); ++i)
            expectEquals (ons[i], (int64_t) i * beat);

        const auto offs = h.offTimes();
        expectEquals ((int) offs.size(), 4, "the pulse on beat 4 still sounds");
        for (size_t i = 0; i < offs.size(); ++i)
            expectEquals (offs[i], (int64_t) i * beat + beat / 2, "default Gate is half the interval");

        expectEquals (h.events.front().pitch, 42, "Pitch rounds to a whole note");
        expectEquals (h.events.front().velocity, 90);

        Harness quarter (true);
        quarter.clock.setParamValue (Clock::rateBeatsParamId, 0.25f);
        quarter.run (beat + 10);
        expectEquals ((int) quarter.onTimes().size(), 5, "a 16th clock fires four times per beat");
        expectEquals (quarter.onTimes()[1], beat / 4);
    }

    void runSeekTest()
    {
        Harness h (true);
        h.run (beat * 2 + 1000);
        h.events.clear();

        h.transport.requestSeekBeats (5.5);
        h.transport.applyPendingSeek();
        const int64_t seekAt = h.rendered;
        h.run (beat);

        const auto ons = h.onTimes();
        expectEquals ((int) ons.size(), 1, "only beat 6 falls in the next beat after 5.5");
        if (! ons.empty())
            expectEquals (ons[0], seekAt + beat / 2, "beat 6 is half a beat past the seek point");
    }

    void runMsTest()
    {
        Harness h (true);
        h.clock.setParamValue (Clock::syncParamId, 0.0f);
        h.clock.setParamValue (Clock::rateMsParamId, 100.0f);
        h.run (4800 * 5 + 10);

        const auto ons = h.onTimes();
        expectEquals ((int) ons.size(), 6);
        for (size_t i = 0; i < ons.size(); ++i)
            expectEquals (ons[i], (int64_t) i * 4800, "100 ms is 4800 samples");
    }

    void runStoppedTest()
    {
        Harness stopped (false);
        stopped.run (beat * 3);
        expect (stopped.events.empty(), "no pulses while the transport is stopped");

        Harness h (true);
        h.run (1000);   // pulse 0 sounding, its Off is at 12000
        h.transport.stop();
        h.run (blockSize);
        const auto offs = h.offTimes();
        expectEquals ((int) offs.size(), 1, "Stop ends the sounding pulse");
        if (! offs.empty())
            expectEquals (offs[0], (int64_t) 1000, "at the first stopped block's start");

        h.transport.play();
        h.events.clear();
        h.run (blockSize);
        expectEquals ((int) h.onTimes().size(), 1, "Play restarts the clock from the top");
    }

    void runResetTest()
    {
        Harness h (true);
        h.run (beat * 3 + 10, { noteOn (10000), { 20000, juce::MidiMessage::controllerEvent (1, 1, 64) } });

        const auto ons = h.onTimes();
        expectEquals ((int) ons.size(), 4, "beat 0, the reset, then two beats from it");
        if (ons.size() == 4)
        {
            expectEquals (ons[0], (int64_t) 0);
            expectEquals (ons[1], (int64_t) 10000, "a pulse fires on the reset");
            expectEquals (ons[2], (int64_t) 10000 + beat, "the grid follows the reset");
            expectEquals (ons[3], (int64_t) 10000 + beat * 2);
        }
        expectEquals (h.otherMessages, 0, "nothing on the Reset input passes through");
        for (const auto& e : h.events)
            expectEquals (e.pitch, Clock::defaultPitch, "the reset note's own pitch never leaks out");

        Harness ms (true);
        ms.clock.setParamValue (Clock::syncParamId, 0.0f);
        ms.clock.setParamValue (Clock::rateMsParamId, 100.0f);
        ms.run (10000, { noteOn (7000) });
        const auto msOns = ms.onTimes();
        expectEquals ((int) msOns.size(), 3, "0, 4800, then the reset at 7000");
        if (msOns.size() == 3)
            expectEquals (msOns[2], (int64_t) 7000);
        ms.events.clear();
        ms.run (4800);
        expectEquals (ms.onTimes().size() == 1 ? ms.onTimes()[0] : (int64_t) -1, (int64_t) 7000 + 4800,
                      "the countdown restarts from the reset");

        Harness stopped (false);
        stopped.run (beat, { noteOn (100) });
        expect (stopped.events.empty(), "a reset while stopped does nothing");
    }

};

static MidiClockProcessorTests midiClockProcessorTests;

} // namespace loom
