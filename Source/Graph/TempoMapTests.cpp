#include "TempoMap.h"
#include "TransportState.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace loom
{

/**
    The tempo/meter map (TempoMap.h) and TransportState on top of it: beat
    and time conversion through held tempos and ramps, bar lines through
    meter changes, the clock keeping its beat when the map changes, and
    passes stopping at tempo points.
*/
class TempoMapTests final : public juce::UnitTest
{
public:
    TempoMapTests() : juce::UnitTest ("TempoMap", "Loom") {}

    void runTest() override
    {
        constexpr double tol = 1.0e-9;

        beginTest ("a map with no tempo points is the old single-tempo formula, bit for bit");
        {
            TempoMap map;
            map.build (128.0, nullptr, 0, 4, nullptr, 0);
            expect (map.hasConstantTempo());

            for (const double seconds : { 0.0, 0.0123, 1.0 / 3.0, 7.77, 1234.5678 })
                expect (map.beatAtSeconds (seconds) == seconds * 128.0 / 60.0, "beats from seconds");
            for (const double beats : { 0.0, 0.25, 3.0 / 7.0, 99.125 })
                expect (map.secondsAtBeat (beats) == beats * 60.0 / 128.0, "seconds from beats");
            expectEquals (map.bpmAtBeat (50.0), 128.0);
        }

        beginTest ("a held tempo point jumps the tempo at its beat");
        {
            const TempoPoint points[] = { { 8.0, 60.0, false } };
            TempoMap map;
            map.build (120.0, points, 1, 4, nullptr, 0);

            expectWithinAbsoluteError (map.secondsAtBeat (8.0), 4.0, tol);
            expectWithinAbsoluteError (map.secondsAtBeat (10.0), 6.0, tol);
            expectWithinAbsoluteError (map.beatAtSeconds (6.0), 10.0, tol);
            expectEquals (map.bpmAtBeat (7.9), 120.0);
            expectEquals (map.bpmAtBeat (8.0), 60.0);
            expect (! map.isRampAtBeat (4.0));
            expectEquals (map.nextTempoPointAfter (0.0), 8.0);
            expect (! std::isfinite (map.nextTempoPointAfter (8.0)), "no point after the last one");
        }

        beginTest ("a ramp glides linearly in beats, with exact time both ways");
        {
            // 60 -> 120 BPM over 4 beats: slope 15 BPM per beat, so the
            // ramp takes 60/15 * ln(2) seconds.
            const TempoPoint points[] = { { 4.0, 120.0, true } };
            TempoMap map;
            map.build (60.0, points, 1, 4, nullptr, 0);

            expect (map.isRampAtBeat (2.0));
            expectWithinAbsoluteError (map.bpmAtBeat (2.0), 90.0, tol);
            expectWithinAbsoluteError (map.secondsAtBeat (4.0), 4.0 * std::log (2.0), tol);
            expectWithinAbsoluteError (map.secondsAtBeat (6.0), 4.0 * std::log (2.0) + 1.0, tol);

            for (double beat = 0.0; beat < 10.0; beat += 0.37)
                expectWithinAbsoluteError (map.beatAtSeconds (map.secondsAtBeat (beat)), beat, 1.0e-9, "round trip");
        }

        beginTest ("meter changes start whole bars; bar lines follow every change");
        {
            const MeterChange meters[] = { { 2, 3 }, { 4, 7 } };
            TempoMap map;
            map.build (120.0, nullptr, 0, 4, meters, 2);

            expectEquals (map.beatOfBar (0), 0.0);
            expectEquals (map.beatOfBar (1), 4.0);
            expectEquals (map.beatOfBar (2), 8.0);
            expectEquals (map.beatOfBar (3), 11.0);
            expectEquals (map.beatOfBar (4), 14.0);
            expectEquals (map.beatOfBar (5), 21.0);

            const auto inThree = map.barAt (10.5);
            expectEquals (inThree.bar, 2);
            expectEquals (inThree.startBeat, 8.0);
            expectEquals (inThree.numerator, 3);

            const auto inSeven = map.barAt (14.0);
            expectEquals (inSeven.bar, 4);
            expectEquals (inSeven.numerator, 7);

            expectEquals (map.barAt (14.0 - 1.0e-12).bar, 4, "a hair short of the line reads as the bar");
            expectEquals (map.barAt (14.0 - 1.0e-12, 0.0).bar, 3, "no tolerance: still the bar before");

            expect (! map.hasUniformBars (4.0));
            TempoMap flat;
            flat.build (120.0, nullptr, 0, 3, nullptr, 0);
            expect (flat.hasUniformBars (3.0));
        }

        beginTest ("odd meters: bars in quarter notes, clicks in the meter's own unit");
        {
            // 7/8, then 3/2 from bar 2, then 13/16 from bar 3: lines at 0, 3.5, 7, 13, 16.25.
            const MeterChange meters[] = { { 2, 3, 2 }, { 3, 13, 16 } };
            TempoMap map;
            map.build (120.0, nullptr, 0, 7, 8, meters, 2);

            expectEquals (map.getBaseDenominator(), 8);
            expectEquals (map.beatOfBar (1), 3.5);
            expectEquals (map.beatOfBar (2), 7.0);
            expectEquals (map.beatOfBar (3), 13.0);
            expectEquals (map.beatOfBar (4), 16.25);

            const auto bar = map.barAt (5.0);
            expectEquals (bar.bar, 1);
            expectEquals (bar.startBeat, 3.5);
            expectEquals (bar.numerator, 7);
            expectEquals (bar.denominator, 8);
            expectEquals (bar.lengthBeats, 3.5);
            expectEquals (map.barAt (7.0).denominator, 2);

            auto c = map.clickAtOrAfter (0.0);
            expect (c.downbeat);
            expectEquals (c.beat, 0.0);
            c = map.clickAtOrAfter (0.2);
            expectEquals (c.beat, 0.5, "the next eighth");
            expect (! c.downbeat);
            c = map.clickAfter (3.0);
            expectEquals (c.beat, 3.5, "the 7th eighth rolls over to the bar line");
            expect (c.downbeat);
            c = map.clickAfter (7.0);
            expectEquals (c.beat, 9.0, "3/2 counts halves");
            c = map.clickAfter (13.0);
            expectEquals (c.beat, 13.25, "13/16 counts sixteenths");
            c = map.clickAfter (16.0);
            expectEquals (c.beat, 16.25);
            expect (c.downbeat);

            int counts = 0;
            for (auto k = map.clickAtOrAfter (0.0); k.beat < 3.5 - 1.0e-9; k = map.clickAfter (k.beat))
                ++counts;
            expectEquals (counts, 7);

            TempoMap clamped;
            clamped.build (120.0, nullptr, 0, 99, 5, nullptr, 0);
            expectEquals (clamped.getBaseNumerator(), tempoMapLimits::maxNumerator);
            expectEquals (clamped.getBaseDenominator(), 4, "5 snaps to the nearest of 2, 4, 8, 16");
            expect (! map.hasUniformBars (4.0));
            TempoMap eightEight;
            eightEight.build (120.0, nullptr, 0, 8, 8, nullptr, 0);
            expect (eightEight.hasUniformBars (4.0), "8/8 bars are 4 beats");
        }

        // --- TransportState over the map --------------------------------

        // 48kHz at 120 BPM: one beat is exactly 24000 samples.
        constexpr double sampleRate = 48000.0;

        auto makeTransport = [&] (TransportState& t)
        {
            t.setSampleRate (sampleRate);
            t.setTempo (120.0);
            t.play();
        };

        beginTest ("a pass never spans a tempo point, and a seek converts through the map");
        {
            TransportState t;
            makeTransport (t);
            t.setTempoMap ({ { 2.0, 60.0, false } }, 4, {});

            expectEquals (t.samplesUntilBoundary (100000), 48000, "stops at beat 2, one second in");

            t.requestSeekBeats (4.0);
            t.applyPendingSeek();
            expectEquals (t.getSamplePosition(), (int64_t) (3 * 48000), "1s to beat 2, then 2s at 60 BPM");
            expectWithinAbsoluteError (*t.getPosition()->getBpm(), 60.0, tol);
        }

    }
};

static TempoMapTests tempoMapTests;

} // namespace loom
