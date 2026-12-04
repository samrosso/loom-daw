#include "ArrangementFlatten.h"
#include "ArrangementJson.h"
#include "../Persistence/ProjectState.h"

#include <juce_core/juce_core.h>

namespace loom
{

/**
    The arrangement's tempo lane and time signature changes: normalization,
    the bar helpers every bar-measured default goes through, the bridge
    shape and the saved shape.
*/
class ArrangementTempoTests final : public juce::UnitTest
{
public:
    ArrangementTempoTests() : juce::UnitTest ("Arrangement tempo and meter", "Loom") {}

    void runTest() override
    {
        beginTest ("meter changes are clamped, sorted, one per bar, never at bar 1");
        {
            ArrangementState a;
            a.beatsPerBar = 40;
            a.meterChanges = { { 0, 5, 3 }, { 0, 0, 7 }, { 0, 2, 0 }, { 0, 5, 6 } };
            normalizeArrangement (a, ArrangementSwitchInputs {});

            expectEquals (a.beatsPerBar, tempoMapLimits::maxNumerator);
            expectEquals ((int) a.meterChanges.size(), 2);
            expectEquals (a.meterChanges[0].bar, 2);
            expectEquals (a.meterChanges[0].numerator, tempoMapLimits::minNumerator);
            expectEquals (a.meterChanges[1].bar, 5);
            expectEquals (a.meterChanges[1].numerator, 3, "the first change at a bar wins");
            expect (a.meterChanges[0].id != 0 && a.meterChanges[1].id != a.meterChanges[0].id, "ids minted");
        }

        beginTest ("tempo points are clamped, sorted, unique, and never at beat 0");
        {
            ArrangementState a;
            a.tempoPoints = { { 0, 16.0, 500.0, false }, { 0, 0.0, 90.0, false }, { 0, 8.0, 5.0, true }, { 0, 16.0, 70.0, false } };
            normalizeArrangement (a, ArrangementSwitchInputs {});

            expectEquals ((int) a.tempoPoints.size(), 2);
            expectEquals (a.tempoPoints[0].startBeats, 8.0);
            expectEquals (a.tempoPoints[0].bpm, tempoMapLimits::minBpm);
            expect (a.tempoPoints[0].ramp);
            expectEquals (a.tempoPoints[1].bpm, tempoMapLimits::maxBpm);
        }

        beginTest ("bar helpers walk the meter map");
        {
            ArrangementState a;
            a.beatsPerBar = 4;
            a.meterChanges = { { 1, 2, 3 } };   // lines at 0, 4, 8, 11, 14

            expectEquals (arrangementBeatOfBar (a, 3), 11.0);
            expectEquals (arrangementBarAt (a, 12.0).bar, 3);
            expectEquals (arrangementBarAt (a, 12.0).beats, 3.0);
            expectEquals (arrangementBarCeilBeats (a, 9.0), 11.0);
            expectEquals (arrangementBarCeilBeats (a, 11.0), 11.0);

            a.snap = 1;
            expectEquals (arrangementSnapBeats (a, 9.0), 1.5, "half a 3/4 bar");
        }

        beginTest ("the saved shape round-trips, and a lone meter change still saves an arrangement");
        {
            ProjectState state;
            ProjectState::PersistedArrangement p;
            p.beatsPerBar = 6;
            p.tempoPoints.push_back ({ 3, 4.0, 100.0, true });
            p.meters.push_back ({ 5, 2, 7 });
            state.setArrangement (p);

            const auto back = state.getArrangement();
            expectEquals (back.beatsPerBar, 6);
            expectEquals ((int) back.tempoPoints.size(), 1);
            expectEquals (back.tempoPoints[0].start, 4.0);
            expect (back.tempoPoints[0].ramp);
            expectEquals ((int) back.meters.size(), 1);
            expectEquals (back.meters[0].numerator, 7);
            expectEquals (back.meters[0].denominator, 4, "a project saved before odd meters reads as N/4");
            expectEquals (back.beatUnit, 4);
        }

        beginTest ("odd meters: denominators snap to 2, 4, 8 or 16, and bars are measured in quarter notes");
        {
            ArrangementState a;
            a.beatsPerBar = 7;
            a.beatUnit = 7;
            a.meterChanges = { { 0, 1, 5, 32 }, { 0, 2, 3, 2 }, { 0, 3, 13, 16 } };
            normalizeArrangement (a, ArrangementSwitchInputs {});

            expectEquals (a.beatUnit, 8);
            expectEquals (a.meterChanges[0].denominator, 16);
            expectEquals (a.meterChanges[1].denominator, 2);

            // 7/8, 5/16, 3/2, 13/16: lines at 0, 3.5, 4.75, 10.75, 14.
            expectEquals (arrangementBeatOfBar (a, 1), 3.5);
            expectEquals (arrangementBeatOfBar (a, 2), 4.75);
            expectEquals (arrangementBeatOfBar (a, 3), 10.75);
            expectEquals (arrangementBeatOfBar (a, 4), 14.0);
            expectEquals (arrangementBarAt (a, 2.0).beats, 3.5);
            expectEquals (arrangementBarAt (a, 2.0).denominator, 8);
            expectEquals (arrangementBarCeilBeats (a, 4.0), 4.75);

            a.snap = 2;
            expectEquals (arrangementSnapBeats (a, 1.0), 0.5, "a count of 7/8 is an eighth");
            expectEquals (arrangementSnapBeats (a, 6.0), 2.0, "a count of 3/2 is a half");
            a.snap = 3;
            expectEquals (arrangementSnapBeats (a, 12.0), 0.125, "half a count of 13/16");
        }

        beginTest ("odd meters survive the bridge shape and the saved shape");
        {
            ArrangementState a;
            a.beatsPerBar = 7;
            a.beatUnit = 8;
            a.meterChanges = { { 4, 2, 13, 16 } };
            const auto json = arrangementToVar (a);
            const auto fromJson = arrangementFromVar (json);
            expectEquals (fromJson.beatUnit, 8);
            expectEquals ((int) fromJson.meterChanges.size(), 1);
            expectEquals (fromJson.meterChanges[0].numerator, 13);
            expectEquals (fromJson.meterChanges[0].denominator, 16);

            ProjectState state;
            ProjectState::PersistedArrangement p;
            p.beatsPerBar = 7;
            p.beatUnit = 8;
            p.meters.push_back ({ 5, 2, 13, 16 });
            state.setArrangement (p);
            const auto back = state.getArrangement();
            expectEquals (back.beatsPerBar, 7);
            expectEquals (back.beatUnit, 8);
            expectEquals (back.meters[0].denominator, 16);

            ProjectState onlyUnit;
            ProjectState::PersistedArrangement q;
            q.beatUnit = 8;
            onlyUnit.setArrangement (q);
            expectEquals (onlyUnit.getArrangement().beatUnit, 8, "4/8 alone still saves an arrangement");
        }
    }
};

static ArrangementTempoTests arrangementTempoTests;

} // namespace loom
