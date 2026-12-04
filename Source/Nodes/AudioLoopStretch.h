#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <cstdint>

namespace loom
{

/**
    A fixed-capacity overlap-add accumulation buffer shared by WsolaEngine
    and PhaseVocoderEngine below — both synthesize stretched output in
    grain-sized chunks spaced by a fixed hop, but AudioLoopProcessor::
    renderWindow needs to consume it in whatever arbitrary sample count one
    RenderWindow's audible span happens to be. This is the bridge between
    the two. Stereo (L+R) together since every caller here always wants both
    channels at once.

    Audio-thread-only scratch state, entirely private to one StretchVoice
    slot — never touched by any other thread, so it needs none of
    ModulationRouter's cross-thread exchange machinery. See
    AudioLoopProcessor.h's own "time-stretch state" DESIGN NOTE for why.

    Implementation note: positions are tracked in a coordinate frame local
    to "samples ahead of the current front" rather than a true circular
    index — consume() shifts the whole buffer down with a plain memmove/
    memset instead. At this class's modest capacity (a few thousand floats)
    that's cheap enough to be simplicity-first rather than a real cost
    concern, and it sidesteps every off-by-one hazard a wrapping index
    invites.
*/
class OlaAccumulator
{
public:
    // Generous versus any realistic audio buffer size (real-world ASIO/WASAPI
    // buffers run well under this), with margin for one grain/FFT frame's
    // worth of overhang - see WsolaEngine::render/PhaseVocoderEngine::
    // render's own iteration-guard comment for what happens on the rare
    // pathological block size that actually exceeds it (a graceful
    // zero-padded fallback, not a crash).
    static constexpr int capacity = 4096;

    void reset();

    // Adds one already-windowed grain, summed (not overwritten) into the
    // buffer starting `hopPosition` samples ahead of the current front.
    // Callers must call this with non-decreasing `hopPosition` across
    // successive calls (true by construction — see WsolaEngine::
    // synthesizeGrain/PhaseVocoderEngine::synthesizeGrain's own
    // nextHopLocal bookkeeping) — that ordering is what lets this class
    // know a position is "finished" the instant a later grain starts past
    // it, with no separate bookkeeping of which grains overlap which
    // samples.
    void addGrain (const float* l, const float* r, int grainLen, int hopPosition);

    // How many samples at the front are guaranteed finished — no
    // in-flight or future grain (given the non-decreasing hopPosition
    // contract above) will ever add to them again.
    int completeAvailable() const { return completeLocal; }

    // Copies `count` samples out (silently short/zero-padded if fewer than
    // `count` are actually available — see the caller's own iteration-guard
    // comment), then slides the remainder down to index 0 and zero-fills
    // the newly exposed tail.
    void consume (float* outL, float* outR, int count);

private:
    std::array<float, (size_t) capacity> bufferL {};
    std::array<float, (size_t) capacity> bufferR {};
    int completeLocal = 0;
};

/**
    Time-domain, pitch-independent time-stretcher (WSOLA — Waveform
    Similarity Overlap-Add). Reads fixed-length grains from a clip's source
    buffer, cross-correlates each candidate grain (left channel only —
    halves search cost, and stereo content is essentially always
    well-correlated between channels for the kind of phase alignment this
    search corrects, see synthesizeGrain's own comment) against what's
    already been written to find the offset that overlaps most smoothly,
    then windows and overlap-adds it into the output at a fixed synthesis
    hop. Analysis reads the source slower or faster than synthesis writes,
    by exactly `lengthRatio`, which is the entire mechanism of the stretch.

    See AudioLoopProcessor.h's own "time-stretch continuity" DESIGN NOTE for
    the adjacency-check/auto-reseek contract render() implements — every
    engine in this file shares the same one.
*/
class WsolaEngine
{
public:
    WsolaEngine();

    void reset();

    // pitchRatio transposes without touching timing: each grain is read
    // pitchRatio times faster, while the read cursor still advances at the
    // stretched rate alone. 1.0 = no transpose.
    void render (const juce::AudioBuffer<float>& source, int sourceChannelR,
                double idealNaturalSourceStart, double naturalRatio, double lengthRatio,
                float* outL, float* outR, int numSamples, double pitchRatio = 1.0);

private:
    static constexpr int grainLength = 1024;
    static constexpr int hop = grainLength / 2;
    static constexpr int searchRadius = 128;
    static constexpr int correlationWindow = 128;
    static constexpr double continuityToleranceSamples = 2.0;

    void synthesizeGrain (const juce::AudioBuffer<float>& source, int sourceChannelR,
                          double naturalRatio, double lengthRatio, double pitchRatio);

    OlaAccumulator accum;
    std::array<float, (size_t) grainLength> windowTable {};
    std::array<float, (size_t) (grainLength + 2 * searchRadius)> candidateL {}, candidateR {};
    std::array<float, (size_t) correlationWindow> templateL {}, templateR {};   // R only feeds extractResampledFrame's stereo signature

    // Two cursors, kept apart on purpose. idealReadCursor advances by
    // exactly the analysis hop per grain and never sees the search's
    // offset, so the source is consumed at exactly the stretched rate and
    // the audio ends where the clip's cut does. chosenGrainStart is where
    // the last grain really read from, and only seeds the next search's
    // template. Folding the offset into the advancing cursor instead let
    // the offsets add up across grains: noise drifted forward and ran out
    // early, flat or silent material drifted backward and ran out late.
    double idealReadCursor = 0.0;
    double chosenGrainStart = 0.0;
    bool hasPrevGrain = false;
    double expectedNextIdealNaturalSource = 0.0;
    bool hasPrior = false;
    int nextHopLocal = 0;
};

/**
    FFT-based, pitch-independent time-stretcher (phase vocoder). Analyzes
    fixed-size windowed frames via a real-only FFT, re-estimates each bin's
    true instantaneous frequency from the phase drift between successive
    frames (the standard phase-vocoder trick — see synthesizeGrain's own
    comment for the exact formula), accumulates a synthesis phase advancing
    at that estimated frequency but spaced by the (differently-sized)
    synthesis hop, then inverse-transforms and overlap-adds. Magnitude is
    carried straight through unmodified; only phase is re-timed — this is
    what keeps pitch independent of the stretch ratio.

    The FFT plan and analysis/synthesis window table are stateless/read-only
    once built, so they're owned once by AudioLoopProcessor and shared
    across every voice's PhaseVocoderEngine (passed into render() by
    reference) rather than duplicated per voice — everything in this class
    that genuinely differs per clip (phase history, the OLA accumulator) is
    still fully private per instance.
*/
class PhaseVocoderEngine
{
public:
    static constexpr int fftOrder = 11;
    static constexpr int fftSize = 1 << fftOrder;
    static constexpr int hop = fftSize / 4;   // 75% overlap - standard phase-vocoder quality/cost tradeoff
    static constexpr int numBins = fftSize / 2 + 1;

    void reset();

    // pitchRatio: same contract as WsolaEngine::render.
    void render (const juce::dsp::FFT& fft, const std::array<float, (size_t) fftSize>& window,
                const juce::AudioBuffer<float>& source, int sourceChannelR,
                double idealNaturalSourceStart, double naturalRatio, double lengthRatio,
                float* outL, float* outR, int numSamples, double pitchRatio = 1.0);

private:
    static constexpr double continuityToleranceSamples = 2.0;

    void synthesizeGrain (const juce::dsp::FFT& fft, const std::array<float, (size_t) fftSize>& window,
                          const juce::AudioBuffer<float>& source, int sourceChannelR,
                          double naturalRatio, double lengthRatio, double pitchRatio);

    OlaAccumulator accum;
    std::array<float, (size_t) (2 * fftSize)> fftScratchL {}, fftScratchR {};
    std::array<float, (size_t) numBins> prevPhaseL {}, prevPhaseR {}, synPhaseL {}, synPhaseR {};

    double sourceReadCursor = 0.0;
    double expectedNextIdealNaturalSource = 0.0;
    bool hasPrior = false;
    int nextHopLocal = 0;
};

// One (trackIndex, clipIndex)-keyed slot of persistent stretch DSP state —
// see AudioLoopProcessor.h's own "time-stretch state" DESIGN NOTE for why
// keying by array position (rather than a stable clip id, which doesn't
// exist) is both correct and consistent with every other AudioLoop
// identity convention. `sampleTag` additionally guards the case where a
// clip at the same position is later replaced by a genuinely different one
// (different file) — the position matches but the content doesn't, so this
// still forces a reset rather than corrupting the new clip's audio with the
// old one's grain history.
struct StretchVoice
{
    int trackIndex = -1;
    int clipIndex = -1;
    const juce::AudioBuffer<float>* sampleTag = nullptr;
    uint64_t lastTouchedTick = 0;
    WsolaEngine wsola;
    PhaseVocoderEngine phaseVocoder;
};

/**
    A small, bounded pool of StretchVoice slots, reused across blocks for
    whichever (trackIndex, clipIndex) positions currently need Wsola/
    PhaseVocoder rendering. This is deliberately audio-thread-only, private
    to AudioLoopProcessor, and touches NO cross-thread hand-off machinery —
    see AudioLoopProcessor.h's own "time-stretch state" DESIGN NOTE for why
    the mode/ratio data reaching this pool through the existing
    triple-buffered LoopSnapshot is already sufficient, with nothing new to
    publish for the DSP state itself.

    Garbage collection is entirely implicit: a slot that stops being
    acquired (its track/clip removed, or simply not currently stretching)
    is never touched again and is eventually stolen by acquire()'s
    least-recently-used eviction — no explicit invalidation call is needed
    anywhere else in this codebase (setTracks()/addTrackSlot()/
    removeTrackSlot() need no changes beyond carrying the new stretchMode
    field through).
*/
class StretchVoicePool
{
public:
    void prepare();

    StretchVoice& acquire (int trackIndex, int clipIndex, const juce::AudioBuffer<float>* sampleTag);

private:
    // Each StretchVoice is on the order of 100KB (two OlaAccumulators plus
    // FFT/window scratch) - generous but bounded on purpose, matching this
    // codebase's other modest polyphony-style caps (OscillatorProcessor's
    // 8-voice steal, MidiSwitch's 8-input cap) rather than sized to
    // maxTracks*maxClipsPerTrack. Voices beyond this simply get evicted by
    // acquire()'s LRU stealing, not refused - see this class's own doc
    // comment.
    static constexpr int maxVoices = 16;

    std::array<StretchVoice, (size_t) maxVoices> voices;
    uint64_t tick = 0;
};

} // namespace loom
