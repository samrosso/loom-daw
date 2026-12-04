#include "ArpeggiatorProcessor.h"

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
    // 1/16 at 120 BPM and 48 kHz: a quarter beat, 6000 samples.
    constexpr int sixteenth = 6000;

    using Arp = ArpeggiatorProcessor;

    struct Event
    {
        int64_t at = 0;
        bool on = false;
        int pitch = 0;
        float velocity = 0.0f;
    };

    // Input scheduled at an absolute sample, routed into whichever block holds it.
    struct Input
    {
        int64_t at = 0;
        juce::MidiMessage message;
    };

    // Drives one processor through `totalSamples` of blocks against
    // `transport`, feeding `inputs` at their absolute samples, and returns
    // every note event it emitted (plus the count of non-note messages).
    struct Harness
    {
        TransportState transport;
        Arp arp;
        int64_t rendered = 0;
        std::vector<Event> events;
        int otherMessages = 0;

        explicit Harness (bool playing)
        {
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);
            if (playing)
                transport.play();
            else
                transport.stop();
            arp.setPlayHead (&transport);
            arp.prepareToPlay (sampleRate, blockSize);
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
                arp.processBlock (buffer, midi);

                for (const auto metadata : midi)
                {
                    const auto msg = metadata.getMessage();
                    if (msg.isNoteOn())
                        events.push_back ({ rendered + metadata.samplePosition, true, msg.getNoteNumber(), msg.getFloatVelocity() });
                    else if (msg.isNoteOff())
                        events.push_back ({ rendered + metadata.samplePosition, false, msg.getNoteNumber(), 0.0f });
                    else
                        ++otherMessages;
                }

                transport.advance (n);
                rendered += n;
            }
        }

        std::vector<Event> ons() const
        {
            std::vector<Event> out;
            for (const auto& e : events)
                if (e.on)
                    out.push_back (e);
            return out;
        }
    };

    Input noteOn (int64_t at, int pitch, float velocity = 0.8f) { return { at, juce::MidiMessage::noteOn (1, pitch, velocity) }; }
    Input noteOff (int64_t at, int pitch) { return { at, juce::MidiMessage::noteOff (1, pitch) }; }

    std::vector<int> pitchesOf (const std::vector<Event>& events)
    {
        std::vector<int> out;
        for (const auto& e : events)
            out.push_back (e.pitch);
        return out;
    }
}

class ArpeggiatorProcessorTests final : public juce::UnitTest
{
public:
    ArpeggiatorProcessorTests() : juce::UnitTest ("ArpeggiatorProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("patterns: Up, Down, Up/Down, Down/Up over two octaves, no repeated turn-around notes");
        runPatternTest();

        beginTest ("stopped transport: free-runs at tempo, first step sounds on the key press");
        runFreeRunTest();

        beginTest ("playing transport: steps lock to the beat grid");
        runGridLockTest();

        beginTest ("gate: Off lands at Gate x step; 100% re-fires one pitch as Off then On");
        runGateTest();

        beginTest ("release: steps stop once every key is up, every On gets an Off");
        runReleaseTest();

        beginTest ("latch: keeps playing after release, a fresh press replaces the set");
        runLatchTest();

        beginTest ("chord mode: every held note each step, octave climbs per step");
        runChordTest();

    }

private:
    std::vector<int> firstPitches (Arp::Mode mode, const std::vector<int>& held, int octaves, int n)
    {
        std::vector<int> out;
        for (int i = 0; i < n; ++i)
            out.push_back (Arp::patternEntry (mode, held.data(), (int) held.size(), octaves, (uint64_t) i).pitch);
        return out;
    }

    void runPatternTest()
    {
        const std::vector<int> ceg { 60, 64, 67 };
        expect (firstPitches (Arp::Mode::Up, ceg, 2, 7) == std::vector<int> { 60, 64, 67, 72, 76, 79, 60 }, "Up");
        expect (firstPitches (Arp::Mode::Down, ceg, 2, 7) == std::vector<int> { 79, 76, 72, 67, 64, 60, 79 }, "Down");
        expect (firstPitches (Arp::Mode::UpDown, ceg, 1, 6) == std::vector<int> { 60, 64, 67, 64, 60, 64 }, "Up/Down");
        expect (firstPitches (Arp::Mode::DownUp, ceg, 1, 6) == std::vector<int> { 67, 64, 60, 64, 67, 64 }, "Down/Up");
        expectEquals (Arp::patternLength (Arp::Mode::UpDown, 3, 2), 10);
        expectEquals (Arp::patternLength (Arp::Mode::UpDown, 2, 1), 2, "two notes bounce without doubling");
        expectEquals (Arp::patternLength (Arp::Mode::Chord, 3, 4), 4);

        const auto top = Arp::patternEntry (Arp::Mode::Up, std::vector<int> { 120 }.data(), 1, 2, 1);
        expect (top.pitch <= 127, "pitches past 127 fold down an octave");
        expectEquals (top.octave, 1);
    }

    void runFreeRunTest()
    {
        Harness h (false);
        h.run (sixteenth * 4 + 100, { noteOn (100, 60), noteOn (100, 64), noteOn (100, 67) });

        const auto ons = h.ons();
        expectEquals ((int) ons.size(), 4);
        if (ons.size() < 4)
            return;
        expectEquals ((int) ons[0].at, 100, "first step sounds on the press");
        expectEquals ((int) ons[1].at, 100 + sixteenth);
        expectEquals ((int) ons[3].at, 100 + 3 * sixteenth);
        expect (pitchesOf (ons) == std::vector<int> { 60, 64, 67, 60 });
        expectWithinAbsoluteError (ons[0].velocity, 0.8f, 0.01f, "input velocity is kept");
    }

    void runGridLockTest()
    {
        Harness h (true);
        h.run (sixteenth * 3, { noteOn (1000, 60) });

        const auto ons = h.ons();
        expectEquals ((int) ons.size(), 2, "steps at 6000 and 12000 only");
        if (ons.size() == 2)
        {
            expectEquals ((int) ons[0].at, sixteenth, "waits for the next 1/16");
            expectEquals ((int) ons[1].at, 2 * sixteenth);
        }
    }

    void runGateTest()
    {
        {
            Harness h (false);
            h.arp.setParamValue (Arp::gateParamId, 0.25f);
            h.run (sixteenth, { noteOn (0, 60) });
            expectEquals ((int) h.events.size(), 2);
            if (h.events.size() == 2)
            {
                expect (! h.events[1].on);
                expectEquals ((int) h.events[1].at, sixteenth / 4);
            }
        }
        {
            Harness h (false);
            h.arp.setParamValue (Arp::gateParamId, 1.0f);
            h.run (sixteenth + 10, { noteOn (0, 60) });
            // On@0, Off@6000, On@6000: Off strictly before the re-fire.
            expectEquals ((int) h.events.size(), 3);
            if (h.events.size() == 3)
            {
                expect (h.events[0].on && ! h.events[1].on && h.events[2].on);
                expectEquals ((int) h.events[1].at, sixteenth);
                expectEquals ((int) h.events[2].at, sixteenth);
            }
        }
    }

    void runReleaseTest()
    {
        Harness h (false);
        h.run (sixteenth * 5, { noteOn (0, 60), noteOn (0, 64), noteOff (sixteenth + 100, 60), noteOff (sixteenth + 100, 64) });

        expectEquals ((int) h.ons().size(), 2, "steps at 0 and 6000, then nothing");
        int balance = 0;
        for (const auto& e : h.events)
            balance += e.on ? 1 : -1;
        expectEquals (balance, 0, "every On has its Off");
    }

    void runLatchTest()
    {
        Harness h (false);
        h.arp.setParamValue (Arp::latchParamId, 1.0f);
        h.run (sixteenth * 4, { noteOn (0, 60), noteOn (0, 64), noteOff (100, 60), noteOff (100, 64) });
        expect (pitchesOf (h.ons()) == std::vector<int> { 60, 64, 60, 64 }, "latched notes keep cycling");

        h.events.clear();
        // Pressed exactly on the next step: input is handled before that
        // sample's step, so the old set never gets it.
        const auto t = h.rendered;
        h.run (sixteenth * 3, { noteOn (t, 67), noteOff (t + 100, 67) });
        expect (pitchesOf (h.ons()) == std::vector<int> { 67, 67, 67 }, "a fresh press replaces the latched set");

        h.events.clear();
        h.arp.setParamValue (Arp::latchParamId, 0.0f);
        h.run (sixteenth * 2);
        expect (h.ons().empty(), "unlatching with no key down stops the arp");
    }

    void runChordTest()
    {
        Harness h (false);
        h.arp.setParamValue (Arp::modeParamId, (float) Arp::Mode::Chord);
        h.arp.setParamValue (Arp::octavesParamId, 2.0f);
        h.run (sixteenth * 2 + 10, { noteOn (0, 60), noteOn (0, 64) });

        const auto ons = h.ons();
        expect (pitchesOf (ons) == std::vector<int> { 60, 64, 72, 76, 60, 64 });
        if (ons.size() == 6)
            expectEquals ((int) ons[2].at, sixteenth);
    }

};

static ArpeggiatorProcessorTests arpeggiatorProcessorTests;

} // namespace loom
