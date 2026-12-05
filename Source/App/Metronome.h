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
    Click on every beat while playing, accented downbeats.
    Clicks meter counts, via TempoMap::clickAtOrAfter.

    DESIGN NOTE: not a node. Mixed into device output,
    so never recorded, exported or frozen.

    DESIGN NOTE: runs per pass. So loop wraps
    and tempo points hit exact samples.

    DESIGN NOTE: passes own `[start - eps, end - eps)`.
    Fired beats are skipped until a jump or restart.

    RT-safe. Audio thread only, except setEnabled/isEnabled.
*/
class Metronome
{
public:
    static constexpr double clickFrequency = 1000.0;
    static constexpr double accentFrequency = 1600.0;
    static constexpr float clickGain = 0.35f;      // about -9 dBFS peak.
    static constexpr float accentGain = 0.5f;      // about -6 dBFS peak.
    static constexpr double decaySeconds = 0.008;  // exponential time constant.
    static constexpr double lengthSeconds = 0.06;  // tail ends at about -66 dB.

    // Any thread. A sounding click finishes its tail.
    void setEnabled (bool shouldBeEnabled) noexcept { enabled.store (shouldBeEnabled, std::memory_order_relaxed); }
    [[nodiscard]] bool isEnabled() const noexcept { return enabled.load (std::memory_order_relaxed); }

    // Audio thread, after rendering, before advance().
    // `channels` is the whole callback; `offset` selects the pass.
    void renderPass (const TransportState& transport, int64_t passStart,
                     float* const* channels, int numChannels, int offset, int numSamples) noexcept
    {
        if (numSamples <= 0)
            return;

        const double sampleRate = transport.getSampleRate();
        // Held view during phased post, else live state.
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
