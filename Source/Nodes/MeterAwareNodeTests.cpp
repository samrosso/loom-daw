#include "BarQuantizedStart.h"
#include "BlockPpq.h"

#include <juce_core/juce_core.h>

namespace loom
{

/**
    The node-side helpers that follow the tempo/meter map: bar-quantized
    record starts, the switches' bar grid, and exact block ends under a
    tempo map (BlockPpq.h).
*/
class MeterAwareNodeTests final : public juce::UnitTest
{
public:
    MeterAwareNodeTests() : juce::UnitTest ("Meter-aware nodes", "Loom") {}

    void runTest() override
    {
        // 48kHz at 120 BPM: one beat is exactly 24000 samples.
        constexpr double sampleRate = 48000.0;

        auto makeTransport = [&] (TransportState& t)
        {
            t.setSampleRate (sampleRate);
            t.setTempo (120.0);
            t.play();
        };

        beginTest ("a bar-quantized start waits for the real bar line in 3/4");
        {
            TransportState t;
            makeTransport (t);
            t.setTempoMap ({}, 3, {});
            t.advance (36000);   // beat 1.5

            BarQuantizedStart start;
            start.request();
            expectEquals (start.startOffset (t.getPosition(), sampleRate, 48000), 36000, "beat 3, not beat 4");
        }

        beginTest ("a one-bar switch grid crosses at every real bar line");
        {
            TransportState t;
            makeTransport (t);
            t.setTempoMap ({}, 3, {});

            const auto crossing = findGridCrossing (&t, 2.5, 3.5, 4.0);
            expect (crossing.crossed);
            expectEquals (crossing.boundaryBeat, 3.0);
            expectEquals (crossing.count, 1);

            expect (! findGridCrossing (&t, 3.0, 5.9, 4.0).crossed, "a block starting on a line does not count it again");
        }

        beginTest ("a two-bar grid crosses at every other bar line, through meter changes");
        {
            TransportState t;
            makeTransport (t);
            t.setTempoMap ({}, 4, { { 1, 3 } });   // bar 0: 4 beats, then 3/4: lines at 0, 4, 7, 10, 13

            expect (! findGridCrossing (&t, 3.5, 4.5, 8.0).crossed, "bar 1 is odd");
            const auto crossing = findGridCrossing (&t, 6.5, 7.5, 8.0);
            expect (crossing.crossed);
            expectEquals (crossing.boundaryBeat, 7.0);

            const auto many = findGridCrossing (&t, 0.5, 13.5, 8.0);
            expectEquals (many.count, 2, "bars 2 and 4");
            expectEquals (many.boundaryAt (1), 13.0);
        }

    }
};

static MeterAwareNodeTests meterAwareNodeTests;

} // namespace loom
