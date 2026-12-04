#pragma once

#include "../Graph/TransportState.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <optional>

namespace loom
{

/**
    A block's start and end in song beats, through the arrangement's tempo
    map, for processors that need the exact END of their block: the
    switches, PianoRoll, Sequencer and Resampler all count grid or note
    boundaries between the two, and drop or double one if a block's end
    and the next block's start disagree by even an ulp.

    Each of them rebuilds both ends from the play head's absolute sample
    position with `samples / sampleRate * bpm / 60`, which only holds for
    one tempo from the song start. Under a tempo map this asks Loom's own
    TransportState instead: ppqAtSample() is the very function getPosition()
    computes the next block's ppq with, so the ends telescope exactly.

    DESIGN NOTE, empty while the song has one tempo: each caller then keeps
    its own formula untouched, so a project without tempo points renders
    bit for bit as before, including tests that prepare a processor at a
    different sample rate than the bare TransportState they bind to.
*/
struct BlockPpqRange
{
    double start = 0.0;
    double end = 0.0;
};

[[nodiscard]] inline std::optional<BlockPpqRange> tempoMapBlockPpq (const juce::AudioPlayHead* playHead,
                                                                   const juce::AudioPlayHead::PositionInfo& position,
                                                                   int numSamples) noexcept
{
    const auto* transport = dynamic_cast<const TransportState*> (playHead);
    if (transport == nullptr || transport->isPlainClock())
        return std::nullopt;

    const auto samples = position.getTimeInSamples();
    if (! samples.hasValue())
        return std::nullopt;

    return BlockPpqRange { transport->ppqAtSample (*samples), transport->ppqAtSample (*samples + numSamples) };
}

/**
    Bar-aware grid boundaries for the switches' Rotation/Trigger grid.

    A grid that is a whole number of 4-beat bars is read as that many REAL
    bars, counted through the meter map: "every bar" in 3/4 crosses every 3
    beats, and "every 2 bars" crosses at every other bar line however long
    the bars are. Any other grid stays a plain multiple of beats from the
    song start. In 4/4 both readings put every boundary on the same beat,
    so a project with no time signature changes switches exactly as before.

    Only Loom's own TransportState knows the meter map; any other play head
    gets the plain beat grid.
*/
struct GridCrossing
{
    bool crossed = false;
    double boundaryBeat = 0.0;   // the first boundary in (start, end], when crossed
    int count = 0;               // how many boundaries lie in (start, end]

    // The `index`-th boundary in (start, end], 0 being boundaryBeat. Valid
    // for the block it was found in (it reads the transport's live map).
    [[nodiscard]] double boundaryAt (int index) const noexcept
    {
        if (map != nullptr)
            return map->beatOfBar (firstBar + index * everyBars);
        return (startGrid + 1.0 + static_cast<double> (index)) * gridBeats;
    }

    const TempoMap* map = nullptr;   // set for a bar grid read through the meter map
    int firstBar = 0;
    int everyBars = 1;
    double gridBeats = 4.0;
    double startGrid = 0.0;          // plain grid only
};

[[nodiscard]] inline GridCrossing findGridCrossing (const juce::AudioPlayHead* playHead, double startPpq, double endPpq,
                                                    double gridBeats) noexcept
{
    constexpr double barBeats = 4.0;
    const double gridBars = gridBeats / barBeats;
    const bool barGrid = gridBars >= 1.0 - 1.0e-9 && std::abs (gridBars - std::round (gridBars)) < 1.0e-9;
    const auto* transport = dynamic_cast<const TransportState*> (playHead);

    if (barGrid && transport != nullptr)
    {
        const auto& map = transport->getActiveTempoMap();
        if (! map.hasUniformBars (4.0))
        {
            const int every = juce::jmax (1, (int) std::lround (gridBars));
            // Boundaries are bar lines whose index is a multiple of `every`,
            // from the first bar line strictly after the block start. No
            // epsilon in the bar lookup: block ends telescope exactly, and
            // a tolerance would let a boundary an ulp past one block's end
            // fall before the next block's start, lost to both.
            int bar = map.barAt (startPpq, 0.0).bar + 1;
            bar += (every - bar % every) % every;
            const double first = map.beatOfBar (bar);

            GridCrossing result;
            result.boundaryBeat = first;
            result.map = &map;
            result.firstBar = bar;
            result.everyBars = every;
            result.gridBeats = gridBeats;
            for (double beat = first; beat <= endPpq && result.count < 1024; beat = map.beatOfBar (bar))
            {
                ++result.count;
                bar += every;
            }
            result.crossed = result.count > 0;
            return result;
        }
    }

    // The plain grid: exactly the switches' original floor-index formulas,
    // so a 4/4 project counts the same boundaries to the bit.
    const double startGrid = std::floor (startPpq / gridBeats);
    const double endGrid = std::floor (endPpq / gridBeats);
    GridCrossing result;
    result.crossed = endGrid > startGrid;
    result.boundaryBeat = (startGrid + 1.0) * gridBeats;
    result.count = (int) (endGrid - startGrid);
    result.gridBeats = gridBeats;
    result.startGrid = startGrid;
    return result;
}

} // namespace loom
