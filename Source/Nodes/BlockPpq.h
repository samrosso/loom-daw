#pragma once

#include "../Graph/TransportState.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <optional>

namespace loom
{

/**
    Block start and end beats through the tempo map.
    Boundary counters need exactly telescoping ends.

    DESIGN NOTE: empty with a single tempo.
    Callers keep their formula, bit for bit.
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
    Bar-aware grid boundaries for switch grids.
    Whole 4-beat multiples count REAL bars via the meter map.
    Other grids are plain beat multiples.
    Other play heads get the plain grid.
*/
struct GridCrossing
{
    bool crossed = false;
    double boundaryBeat = 0.0;   // first boundary in `(start, end]`.
    int count = 0;               // boundaries crossed.

    // Boundary `index`. Valid only for its block.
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
            // No epsilon: ends telescope, and tolerance loses boundaries.
            int bar = startPpq < 0.0 ? 0 : map.barAt (startPpq, 0.0).bar + 1;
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

    // Original floor formulas, so 4/4 matches bit for bit.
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
