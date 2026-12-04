#include "MidiControllerHub.h"

#include <juce_core/juce_core.h>

#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

namespace loom
{

/**
    M-MIDI.1: exercises the callback-hand-off path directly (calling
    handleIncomingMidiMessage() the way a real juce::MidiInput device would,
    per this class's own doc comment on why that override is public) rather
    than through real hardware, which no CI machine can guarantee - same
    "drive the code path directly, not the OS device" precedent
    SamplePreviewPlayerTests.cpp already establishes for audio.

    runBurstThenSingleDrainTest and runConcurrentPushDrainStressTest both
    specifically exist to pin down the behaviour this class's header
    DESIGN NOTE argues a naive reuse of ModulationRouter's triple buffer
    would have gotten wrong - see that comment for the full reasoning.
*/
class MidiControllerHubTests final : public juce::UnitTest
{
public:
    MidiControllerHubTests() : juce::UnitTest ("MidiControllerHub", "Loom") {}

    void runTest() override
    {
        beginTest ("a single message pushed through the callback path is retrievable via drainPendingMessages, byte-for-byte");
        runSingleMessageRoundTripTest();

        beginTest ("a whole burst pushed before any drain arrives complete and in order from a single drain call");
        runBurstThenSingleDrainTest();

        beginTest ("concurrent MIDI-thread pushes and message-thread drains lose no message and preserve arrival order");
        runConcurrentPushDrainStressTest();

        beginTest ("M-MIDI.11: decideHotPlugAction - open but no longer available means close");
        runDecideHotPlugActionDeviceDisappearedTest();

        beginTest ("MIDI clock, active sensing and SysEx are dropped on arrival; everything around them gets through");
        runFilteredMessagesTest();

    }

private:
    void runFilteredMessagesTest()
    {
        MidiControllerHub hub;
        const juce::uint8 sysex[] = { 0x7e, 0x7f, 0x06, 0x01 };

        hub.handleIncomingMidiMessage (nullptr, juce::MidiMessage::midiClock());
        hub.handleIncomingMidiMessage (nullptr, juce::MidiMessage::controllerEvent (1, 7, 64));
        hub.handleIncomingMidiMessage (nullptr, juce::MidiMessage (0xfe));
        hub.handleIncomingMidiMessage (nullptr, juce::MidiMessage::createSysExMessage (sysex, (int) sizeof (sysex)));
        hub.handleIncomingMidiMessage (nullptr, juce::MidiMessage::midiStart());
        hub.handleIncomingMidiMessage (nullptr, juce::MidiMessage::midiClock());

        const auto drained = hub.drainPendingMessages();
        expectEquals ((int) drained.size(), 2, "only the CC and the Start survive");
        if (drained.size() == 2)
        {
            expect (drained[0].isController(), "the CC first");
            expect (drained[1].isMidiStart(), "then Start: only clock ticks and sensing are filtered");
        }
        expect (hub.drainPendingMessages().empty(), "nothing filtered is left queued");
    }

    void runSingleMessageRoundTripTest()
    {
        MidiControllerHub hub;
        const auto sent = juce::MidiMessage::noteOn (3, 60, (juce::uint8) 100);

        hub.handleIncomingMidiMessage (nullptr, sent);
        const auto drained = hub.drainPendingMessages();

        expectEquals ((int) drained.size(), 1, "exactly one message should be retrievable after exactly one push");
        expect (drained[0].getRawDataSize() == sent.getRawDataSize()
                    && std::memcmp (drained[0].getRawData(), sent.getRawData(), (size_t) sent.getRawDataSize()) == 0,
                "the drained message's raw bytes should exactly match what was pushed");
    }

    void runBurstThenSingleDrainTest()
    {
        MidiControllerHub hub;
        constexpr int burstSize = 20;

        // Encodes its own push order into the controller value so this test
        // can verify ordering, not just count.
        for (int i = 0; i < burstSize; ++i)
            hub.handleIncomingMidiMessage (nullptr, juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) i));

        const auto drained = hub.drainPendingMessages();
        expectEquals ((int) drained.size(), burstSize,
                      "a whole burst pushed before any drain should arrive complete in one drain call, not an "
                      "arbitrary subset");

        for (int i = 0; i < burstSize; ++i)
            expectEquals ((int) drained[(size_t) i].getControllerValue(), i,
                          "messages should come back in exactly the order they were pushed");
    }

    void runConcurrentPushDrainStressTest()
    {
        MidiControllerHub hub;

        // Deliberately kept below MidiControllerHub's ring capacity (512,
        // 511 usable - see its own class comment): this test's producer
        // thread has no pacing at all, unlike any real MIDI controller
        // (bounded by USB-MIDI throughput and human gesture speed), so an
        // unthrottled tight loop can legitimately outrun the reader thread
        // under CI scheduling jitter even though real MIDI traffic never
        // would. Staying under capacity makes the "nothing lost" assertion
        // below hold even in the worst case (the reader thread not getting
        // scheduled at all until after the writer thread has already
        // finished), rather than depending on how finely the two threads
        // happen to interleave.
        constexpr int totalMessages = 400;

        // channel/note jointly encode this message's push index (channel in
        // [1,16], note in [0,127] covers 2048 distinct indices, comfortably
        // above totalMessages) so the reader can verify both completeness
        // and arrival order, not just a count.
        std::thread midiThread ([&hub]
        {
            for (int i = 0; i < totalMessages; ++i)
            {
                const int channel = 1 + (i / 128) % 16;
                const int note = i % 128;
                hub.handleIncomingMidiMessage (nullptr, juce::MidiMessage::noteOn (channel, note, (juce::uint8) 100));
            }
        });

        std::vector<juce::MidiMessage> received;
        received.reserve ((size_t) totalMessages);

        const auto deadline = juce::Time::getMillisecondCounter() + 5000;
        while ((int) received.size() < totalMessages && juce::Time::getMillisecondCounter() < deadline)
        {
            for (auto& m : hub.drainPendingMessages())
                received.push_back (m);
        }

        midiThread.join();

        // One final drain in case the last message(s) were still mid-flight
        // when the loop above last checked.
        for (auto& m : hub.drainPendingMessages())
            received.push_back (m);

        expectEquals ((int) received.size(), totalMessages,
                      "every message pushed from the MIDI-thread side should reach the message-thread side "
                      "intact, none dropped, even under sustained concurrent push/drain");

        bool inOrder = true;
        for (int i = 0; i < (int) received.size(); ++i)
        {
            const auto& m = received[(size_t) i];
            if ((m.getChannel() - 1) * 128 + m.getNoteNumber() != i) { inOrder = false; break; }
        }
        expect (inOrder, "messages should arrive in exactly the order they were pushed, even under concurrency");
    }

    void runDecideHotPlugActionDeviceDisappearedTest()
    {
        juce::Array<juce::MidiDeviceInfo> available;   // desired device not present
        available.add ({ "Some Other Device", "other-id" });

        expect (MidiControllerHub::decideHotPlugAction (true, "my-id", available)
                    == MidiControllerHub::HotPlugAction::closeMissingDevice,
                "open, but the desired identifier is no longer listed - should close");
    }

};

static MidiControllerHubTests midiControllerHubTests;

} // namespace loom
