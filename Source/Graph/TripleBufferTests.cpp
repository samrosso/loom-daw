#include "TripleBuffer.h"
#include "../Nodes/PianoRollProcessor.h"
#include "../Nodes/SequencerProcessor.h"

#include <juce_core/juce_core.h>

#include <thread>

namespace loom
{

namespace
{
    // Every field carries the same sequence number, so a torn read (part of
    // one snapshot, part of another) shows up as a mismatch.
    struct Stamped
    {
        std::array<int64_t, 256> values {};
    };

    // Plays `processor` on this thread while `edit` runs on a second thread
    // as fast as it can, for `blocks` blocks. A lapped hand-off shows up as
    // a crash or an ASan report here, not as an expect failure.
    template <typename Processor, typename Edit>
    void hammer (Processor& processor, Edit edit, int blocks)
    {
        juce::AudioBuffer<float> buffer (0, 64);
        juce::MidiBuffer midi;
        std::atomic<bool> stop { false };

        std::thread writer ([&]
        {
            for (int i = 0; ! stop.load (std::memory_order_relaxed); ++i)
                edit (i);
        });

        for (int b = 0; b < blocks; ++b)
            processor.processBlock (buffer, midi);

        stop.store (true);
        writer.join();
    }

    // A playhead that is always playing at 120 BPM, moving one block a call.
    struct RunningPlayHead final : juce::AudioPlayHead
    {
        juce::Optional<PositionInfo> getPosition() const override
        {
            PositionInfo info;
            info.setIsPlaying (true);
            info.setBpm (120.0);
            info.setPpqPosition (ppq);
            ppq += 64.0 / 48000.0 * 2.0;
            return info;
        }
        mutable double ppq = 0.0;
    };

    std::vector<MidiNoteDescriptor> patternFor (int i, int count)
    {
        std::vector<MidiNoteDescriptor> notes ((size_t) count);
        for (int n = 0; n < count; ++n)
        {
            notes[(size_t) n].pitch = 36 + (i + n) % 48;
            notes[(size_t) n].startBeat = n * 0.25;
            notes[(size_t) n].lengthBeats = 0.2;
            notes[(size_t) n].velocity = 0.8f;
        }
        return notes;
    }
}

class TripleBufferTests final : public juce::UnitTest
{
public:
    TripleBufferTests() : juce::UnitTest ("TripleBuffer", "Loom") {}

    void runTest() override
    {
        beginTest ("a writer flooding publishes never tears or rewinds a read");
        {
            TripleBuffer<Stamped> tb;
            std::atomic<bool> stop { false };

            std::thread writer ([&]
            {
                for (int64_t seq = 1; ! stop.load (std::memory_order_relaxed); ++seq)
                {
                    tb.writeBuffer().values.fill (seq);
                    tb.publish();
                }
            });

            int torn = 0, rewound = 0, fresh = 0;
            int64_t last = 0;
            for (int i = 0; i < 200000; ++i)
            {
                if (tb.acquireLatest())
                    ++fresh;

                const auto& v = tb.readBuffer().values;
                const auto first = v.front();
                for (const auto x : v)
                    if (x != first)
                    {
                        ++torn;
                        break;
                    }
                if (first < last)
                    ++rewound;
                last = first;
            }

            stop.store (true);
            writer.join();

            expectEquals (torn, 0);
            expectEquals (rewound, 0);
            expect (fresh > 0, "the reader must have picked up new snapshots");
        }

        beginTest ("Piano Roll survives a pattern edit storm during playback");
        {
            PianoRollProcessor roll;
            RunningPlayHead head;
            roll.setPlayHead (&head);
            roll.prepareToPlay (48000.0, 64);
            hammer (roll, [&roll] (int i) { roll.setPattern (patternFor (i, 64), 4.0); }, 20000);
            expect (true);
        }
    }
};

static TripleBufferTests tripleBufferTests;

} // namespace loom
