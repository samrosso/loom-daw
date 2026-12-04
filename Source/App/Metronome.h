#pragma once

#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>

namespace loom
{

/**
    The transport's click track: a short synthesized blip on every beat while
    the transport plays, higher and louder on each bar's downbeat. Toggled
    from the toolbar, persisted in AppSettings (a per-machine preference, like
    the minimap toggle, not a project setting).

    DESIGN NOTE, outside the graph: the click is not a node. It is mixed
    straight into the device output by LoomAudioEngine, after each render
    pass, the same additive post-graph path SamplePreviewPlayer takes. So it
    never reaches a Meter, a Resampler or a recording, and it is never in a
    song export or a freeze: SongExporter and FreezeRenderer call
    renderGraphPasses with no metronome at all.

    DESIGN NOTE, per pass, not per callback: renderPass runs once per render
    pass inside renderGraphPasses, with that pass's start sample, before the
    transport advances. Passes already stop exactly on loop end, song end and
    tempo points, so a click lands on its exact sample across a loop wrap and
    every pass sits inside one tempo segment. Inside a ramp, beat positions
    are interpolated linearly across the pass, off by far less than a sample
    at any real buffer size.

    DESIGN NOTE, no beat fires twice: a pass owns the beats in
    [start - eps, end - eps), so consecutive passes tile the timeline. On
    top of that, a beat at or before the last fired one is skipped until the
    clock jumps (seek, loop wrap, song end: TransportState::getJumpCount) or
    play restarts.

    It clicks the meter's own counts, not quarter notes: seven eighths in
    7/8, three halves in 3/2 (TempoMap::clickAtOrAfter). Bar lines and
    counts come from the live tempo map, so meter changes accent correctly.

    RT-safe: renderPass touches only plain members and relaxed atomics, and
    the voice is computed per sample with no table and no allocation.
    Audio thread only, apart from setEnabled/isEnabled.
*/
class Metronome
{
public:
    static constexpr double clickFrequency = 1000.0;
    static constexpr double accentFrequency = 1600.0;
    static constexpr float clickGain = 0.35f;      // about -9 dBFS peak
    static constexpr float accentGain = 0.5f;      // about -6 dBFS peak
    static constexpr double decaySeconds = 0.008;  // exponential time constant
    static constexpr double lengthSeconds = 0.06;  // tail ends at about -66 dB

    // Any thread. Turning it off lets a click already sounding finish its
    // 60 ms tail instead of cutting it mid-cycle.
    void setEnabled (bool shouldBeEnabled) noexcept { enabled.store (shouldBeEnabled, std::memory_order_relaxed); }
    [[nodiscard]] bool isEnabled() const noexcept { return enabled.load (std::memory_order_relaxed); }

    // Audio thread, once per render pass, after the graph rendered it and
    // before transport.advance(). `passStart` is the clock sample the pass
    // started at; `channels` points at the WHOLE callback's output and
    // [offset, offset + numSamples) is this pass's slice of it.
    void renderPass (const TransportState& transport, int64_t passStart,
                     float* const* channels, int numChannels, int offset, int numSamples) noexcept
    {
        if (numSamples <= 0)
            return;

        const double sampleRate = transport.getSampleRate();
        // The held segment view during a phased segment's post phase, see
        // TransportState::holdPassView. The live state otherwise.
        const auto view = transport.getReaderView();
        const bool playing = view.playing;
        const auto jumps = view.jumpCount;

        if (! playing || ! wasPlaying || jumps != lastJumpCount)
            lastFiredBeat = -std::numeric_limits<double>::infinity();
        wasPlaying = playing;
        lastJumpCount = jumps;

        int cursor = 0;
        if (playing && isEnabled() && sampleRate > 0.0 && transport.getTempo() > 0.0)
        {
            const double ppqStart = transport.ppqAtSample (passStart);
            const double ppqEnd = transport.ppqAtSample (passStart + numSamples);
            const double span = ppqEnd - ppqStart;

            if (span > 0.0)
            {
                const auto& map = transport.getActiveTempoMap();
                for (auto click = map.clickAtOrAfter (ppqStart - beatEpsilon, beatEpsilon);
                     click.beat < ppqEnd - beatEpsilon;
                     click = map.clickAfter (click.beat, beatEpsilon))
                {
                    if (click.beat <= lastFiredBeat + beatEpsilon)
                        continue;

                    const double t = (click.beat - ppqStart) / span * (double) numSamples;
                    const int at = juce::jlimit (0, numSamples - 1, (int) std::ceil (t - sampleEpsilon));

                    renderVoice (channels, numChannels, offset + cursor, at - cursor);
                    cursor = at;

                    trigger (click.downbeat, sampleRate);
                    lastFiredBeat = click.beat;
                }
            }
        }

        renderVoice (channels, numChannels, offset + cursor, numSamples - cursor);
    }

private:
    static constexpr double beatEpsilon = 1.0e-9;
    static constexpr double sampleEpsilon = 1.0e-6;

    void trigger (bool accent, double sampleRate) noexcept
    {
        phase = 0.0;
        phaseIncrement = juce::MathConstants<double>::twoPi * (accent ? accentFrequency : clickFrequency) / sampleRate;
        level = accent ? accentGain : clickGain;
        decay = std::exp (-1.0 / (decaySeconds * sampleRate));
        remaining = (int) std::lround (lengthSeconds * sampleRate);
    }

    void renderVoice (float* const* channels, int numChannels, int start, int count) noexcept
    {
        const int n = juce::jmin (count, remaining);
        for (int i = 0; i < n; ++i)
        {
            const auto sample = (float) (level * std::sin (phase));
            for (int ch = 0; ch < numChannels; ++ch)
                if (channels[ch] != nullptr)
                    channels[ch][start + i] += sample;

            phase += phaseIncrement;
            level *= decay;
        }
        remaining -= juce::jmax (0, n);
    }

    std::atomic<bool> enabled { false };

    // --- audio thread only ----------------------------------------------
    bool wasPlaying = false;
    uint32_t lastJumpCount = 0;
    double lastFiredBeat = -std::numeric_limits<double>::infinity();

    double phase = 0.0;
    double phaseIncrement = 0.0;
    double level = 0.0;
    double decay = 0.0;
    int remaining = 0;
};

} // namespace loom
