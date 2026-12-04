#include "MidiOutputProcessor.h"
#include "MidiClockProcessor.h"
#include "NodeKindTraits.h"

#include "../App/ProjectController.h"
#include "../Graph/DeviceOutputLatency.h"
#include "../Graph/TransportState.h"
#include "../Persistence/ProjectState.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 480;
    constexpr double bpm = 120.0;
    // One clock tick at 120 BPM, 24 per beat, at 48 kHz.
    constexpr int64_t tickSamples = 1000;
    constexpr double tickMs = 1000.0 * (double) tickSamples / sampleRate;

    using Out = MidiOutputProcessor;

    struct Input
    {
        int64_t at = 0;
        juce::MidiMessage message;
    };

    // One processor in test capture mode against a TransportState, rendered
    // block by block. Every queued message lands in `sent`, in queue order.
    struct Harness
    {
        TransportState transport;
        Out out;
        int64_t rendered = 0;
        std::vector<Out::Drained> sent;

        explicit Harness (bool playing)
        {
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);
            if (playing)
                transport.play();
            out.setPlayHead (&transport);
            out.prepareToPlay (sampleRate, blockSize);
            out.enableTestCapture();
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

                transport.applyPendingSeek();
                transport.setPassLength (n);
                out.processBlock (buffer, midi);
                for (const auto& m : out.drainForTest())
                    sent.push_back (m);

                transport.advance (n);
                rendered += n;
            }
        }

        [[nodiscard]] std::vector<Out::Outgoing> withStatus (int status) const
        {
            std::vector<Out::Outgoing> result;
            for (const auto& m : sent)
                if (m.bytes[0] == status)
                    result.push_back (m);
            return result;
        }

        [[nodiscard]] int count (int status) const { return (int) withStatus (status).size(); }

        [[nodiscard]] std::vector<int> statuses() const
        {
            std::vector<int> result;
            for (const auto& m : sent)
                result.push_back (m.bytes[0]);
            return result;
        }

        void clear() { sent.clear(); }
    };
} // namespace

class MidiOutputProcessorTests final : public juce::UnitTest
{
public:
    MidiOutputProcessorTests() : juce::UnitTest ("MidiOutputProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("forwards channel messages and SysEx in sample order, keeping sample spacing as time");
        runForwardTest();

        beginTest ("Channel override remaps, and a held note's Off follows it to its original channel");
        runChannelOverrideTest();

        beginTest ("Clock: Start at song zero, then 24 ticks a beat on time");
        runClockStartTest();

        beginTest ("Clock: starting mid-song sends Song Position then Continue on the next 16th");
        runClockContinueTest();

        beginTest ("Clock: a seek while running sends Stop, Song Position, Continue");
        runClockSeekTest();

        beginTest ("transport stop: clock Stop, Note Offs for held notes, then All Notes Off on 16 channels");
        runStopPanicTest();

        beginTest ("latency: graph latency ahead of the node, device latency and Offset delay every message");
        runLatencyTest();

        beginTest ("shared device: a stop panic sends only this node's Note Offs and its own Sustain Off");
        runSharedPanicTest();

    }

private:
    void runForwardTest()
    {
        Harness h (false);
        const juce::uint8 sysExData[] { 0x7D, 0x01, 0x02, 0x03 };
        h.run (blockSize * 2, { { 10, juce::MidiMessage::noteOn (3, 60, (juce::uint8) 100) },
                                { 490, juce::MidiMessage::controllerEvent (3, 1, 64) },
                                { 700, juce::MidiMessage::noteOff (3, 60) },
                                { 20, juce::MidiMessage::createSysExMessage (sysExData, 4) } });

        expectEquals ((int) h.sent.size(), 4, "SysEx is sent too");
        if (h.sent.size() != 4)
            return;

        expectEquals ((int) h.sent[0].bytes[0], 0x92, "Note On stays on channel 3");
        expectEquals ((int) h.sent[0].bytes[1], 60);
        expectEquals ((int) h.sent[1].sysexSize, 6, "SysEx second, at its own sample, F0 and F7 included");
        expect (h.sent[1].sysex == std::vector<juce::uint8> { 0xF0, 0x7D, 0x01, 0x02, 0x03, 0xF7 });
        expectWithinAbsoluteError (h.sent[1].timeMs - h.sent[0].timeMs, 1000.0 * 10.0 / sampleRate, 1.0e-6);
        expectEquals ((int) h.sent[2].bytes[0], 0xB2);
        expectEquals ((int) h.sent[3].bytes[0], 0x82);

        const double spacing = h.sent[3].timeMs - h.sent[0].timeMs;
        expectWithinAbsoluteError (spacing, 1000.0 * 690.0 / sampleRate, 1.0e-6,
                                   "times keep the samples' spacing across blocks");
    }

    void runLatencyTest()
    {
        const double savedDevice = DeviceOutputLatency::get();
        DeviceOutputLatency::set (0.0);

        Harness h (false);
        // Block 1: no compensation. Block 2: 480 samples (10 ms) of graph
        // latency still ahead of this node plus 5 ms device latency plus a
        // 3 ms Offset. Block 3: an Offset below the rest clamps to zero.
        h.run (blockSize, { { 0, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100) } });
        h.out.setPlanLatency (960, 480);
        DeviceOutputLatency::set (0.005);
        h.out.setParamValue (Out::offsetParamId, 3.0f);
        h.run (blockSize, { { blockSize, juce::MidiMessage::noteOn (1, 61, (juce::uint8) 100) } });
        h.out.setParamValue (Out::offsetParamId, -100.0f);
        h.run (blockSize, { { blockSize * 2, juce::MidiMessage::noteOn (1, 62, (juce::uint8) 100) } });

        DeviceOutputLatency::set (savedDevice);

        expectEquals ((int) h.sent.size(), 3);
        if (h.sent.size() != 3)
            return;
        const double blockMs = 1000.0 * blockSize / sampleRate;
        expectWithinAbsoluteError (h.sent[1].timeMs - h.sent[0].timeMs, blockMs + 10.0 + 5.0 + 3.0, 1.0e-6,
                                   "10 ms graph + 5 ms device + 3 ms Offset");
        expectWithinAbsoluteError (h.sent[2].timeMs - h.sent[0].timeMs, 2.0 * blockMs, 1.0e-6,
                                   "the total never goes below zero");
    }

    void runSharedPanicTest()
    {
        Harness h (true);
        h.out.setSharedForTest (true);
        h.run (blockSize, { { 0, juce::MidiMessage::noteOn (2, 60, (juce::uint8) 100) },
                            { 1, juce::MidiMessage::controllerEvent (2, 64, 127) } });
        h.clear();
        h.transport.stop();
        h.run (blockSize);

        const auto s = h.statuses();
        expectEquals ((int) s.size(), 2, "one Note Off and one Sustain Off");
        if (s.size() != 2)
            return;
        expectEquals (s[0], 0x81);
        expectEquals (s[1], 0xB1, "Sustain Off on the channel this node held it on, nothing else");
        expectEquals ((int) h.sent[1].bytes[1], 64);
    }

    void runChannelOverrideTest()
    {
        Harness h (false);
        h.out.setParamValue (Out::channelParamId, 10.0f);
        h.run (blockSize, { { 0, juce::MidiMessage::noteOn (1, 64, (juce::uint8) 90) },
                            { 5, juce::MidiMessage::pitchWheel (2, 9000) } });
        h.out.setParamValue (Out::channelParamId, 4.0f);
        h.run (blockSize, { { blockSize + 3, juce::MidiMessage::noteOff (1, 64) },
                            { blockSize + 4, juce::MidiMessage::noteOn (1, 65, (juce::uint8) 90) } });

        const auto s = h.statuses();
        expectEquals ((int) s.size(), 4);
        if (s.size() != 4)
            return;
        expectEquals (s[0], 0x99, "Note On forced to channel 10");
        expectEquals (s[1], 0xE9, "pitch bend forced to channel 10");
        expectEquals (s[2], 0x89, "the Off follows its note to channel 10 after Channel moved");
        expectEquals (s[3], 0x93, "a new note goes to the new channel 4");
    }

    void runClockStartTest()
    {
        Harness h (true);
        h.out.setParamValue (Out::clockParamId, 1.0f);
        h.run (blockSize * 10);   // 4800 samples: ticks at 0, 1000, ..., 4000

        expectEquals ((int) h.sent.front().bytes[0], 0xFA, "Start comes first");
        expectEquals (h.count (0xFB), 0);
        expectEquals (h.count (0xF2), 0);

        const auto ticks = h.withStatus (0xF8);
        expectEquals ((int) ticks.size(), 5);
        for (size_t i = 1; i < ticks.size(); ++i)
            expectWithinAbsoluteError (ticks[i].timeMs - ticks[i - 1].timeMs, tickMs, 0.05,
                                       "ticks one 1/24 beat apart");
    }

    void runClockContinueTest()
    {
        Harness h (false);
        h.out.setParamValue (Out::clockParamId, 1.0f);
        // Beat 2.1: the next 16th is 2.25 beats = 16th number 9.
        h.transport.requestSeek ((int64_t) (2.1 * 24000.0));
        h.transport.applyPendingSeek();
        h.transport.play();
        h.run (blockSize * 10);

        const auto s = h.statuses();
        expect (s.size() >= 3);
        if (s.size() < 3)
            return;
        expectEquals (s[0], 0xF2, "Song Position first");
        expectEquals ((int) h.sent[0].bytes[1], 9, "pointer names the coming 16th");
        expectEquals ((int) h.sent[0].bytes[2], 0);
        expectEquals (s[1], 0xFB, "then Continue");
        expectEquals (h.count (0xFA), 0, "no Start mid-song");

        // First tick is 16th 9 itself: 0.15 beats in = 3600 samples.
        const auto ticks = h.withStatus (0xF8);
        expect (! ticks.empty());
        if (! ticks.empty())
            expectWithinAbsoluteError (ticks.front().timeMs - h.sent[0].timeMs, 1000.0 * 3600.0 / sampleRate, 0.05,
                                       "first tick lands on the named 16th");
    }

    void runClockSeekTest()
    {
        Harness h (true);
        h.out.setParamValue (Out::clockParamId, 1.0f);
        h.run (blockSize * 2);
        h.clear();

        h.transport.requestSeek (24000 * 4);   // bar 2
        h.run (blockSize);

        const auto s = h.statuses();
        expect (s.size() >= 3);
        if (s.size() < 3)
            return;
        expectEquals (s[0], 0xFC);
        expectEquals (s[1], 0xF2);
        expectEquals ((int) h.sent[1].bytes[1], 16, "beat 4 is 16th number 16");
        expectEquals (s[2], 0xFB);
    }

    void runStopPanicTest()
    {
        Harness h (true);
        h.out.setParamValue (Out::clockParamId, 1.0f);
        h.out.setParamValue (Out::channelParamId, 5.0f);
        h.run (blockSize, { { 0, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100) } });
        h.clear();

        h.transport.stop();
        h.run (blockSize);

        const auto s = h.statuses();
        expectEquals ((int) s.size(), 1 + 1 + 32, "one Off, one Stop, 16 x (Sustain Off + All Notes Off)");
        if (s.size() != 34)
            return;
        expectEquals (s[0], 0x84, "the held note's Off on the channel it went out on");
        expectEquals ((int) h.sent[0].bytes[1], 60);
        expectEquals (h.count (0xFC), 1, "clock Stop");

        int allNotesOff = 0;
        for (const auto& m : h.sent)
            if ((m.bytes[0] & 0xF0) == 0xB0 && m.bytes[1] == 123)
                ++allNotesOff;
        expectEquals (allNotesOff, 16);

        // Held table cleared: a second stop-to-stop block sends nothing.
        h.clear();
        h.run (blockSize);
        expect (h.sent.empty());
    }

};

static MidiOutputProcessorTests midiOutputProcessorTests;

} // namespace loom
