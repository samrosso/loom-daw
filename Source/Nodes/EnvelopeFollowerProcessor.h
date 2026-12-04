#pragma once

#include "NodeDisplayTypes.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

struct SourceValueBlock;

/**
    Envelope follower, backing NodeKind::EnvelopeFollower. Audio in,
    Control out: the input's level, smoothed by Attack/Release ballistics,
    published as a unipolar [0, 1] modulation value. No audio output; the
    input is only analysed, like PitchTracker.

    DESIGN NOTE, detector: the channels are combined per sample, either as
    the largest absolute value (Peak) or the mean of squares (RMS). One
    one-pole smoother runs on that value: the Attack coefficient while the
    input is above the current envelope, the Release coefficient while it
    is below. RMS mode smooths the mean square and takes the square root
    after, so Attack/Release mean the same time constants in both modes.
    A time of 0 ms is a coefficient of 0, so the envelope jumps straight to
    the input.

    DESIGN NOTE, output scale: the envelope is converted to dB, Gain is
    added, and the result is mapped linearly from Floor (0) to 0 dBFS (1),
    clamped. A dB scale keeps quiet material usable as a modulation source;
    a linear amplitude barely moves below -20 dB. Gain is applied at this
    stage rather than to the samples, so a Gain change never disturbs the
    ballistics.

    DESIGN NOTE, output range: unipolar [0, 1], like Envelope, declared
    through this kind's NodeKindTraits::controlRange. Silence is exactly 0.

    DESIGN NOTE, latency: the output reaches its targets the way every
    Control source does, through ModulationRouter::deliverBlock after the
    graph pass. A target can therefore sit anywhere in the graph, even
    upstream of this node's own input, with no cycle: a Control edge is
    never an AudioProcessorGraph connection.

    DESIGN NOTE, output cell ownership: identical to LfoProcessor.h's.

    DESIGN NOTE, display history: the node's scrolling level view
    (ui/src/nodes/EnvelopeFollowerNode.tsx) needs the input level and the
    output at a finer step than the 30Hz tick, or a 10 ms Attack would never
    show. Every displayHopSeconds the audio thread writes one frame into a
    ring of plain atomics: the largest detector input and the largest
    envelope of that hop, the output as Mod Out maps it. The message thread
    reads the frames new since its last poll, the Pitch Tracker's scheme.
    A torn frame draws one stale point; no frame is ever a lock or an
    allocation. The display reads the envelope, never feeds it.
*/
class EnvelopeFollowerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t audioInPortId = 1;
    static constexpr uint32_t modOutPortId = 2;

    static constexpr uint32_t rmsParamId = 1;   // the "RMS" toggle, a Mode: 0 Peak, 1 RMS
    static constexpr uint32_t gainParamId = 2;
    static constexpr uint32_t attackParamId = 3;
    static constexpr uint32_t releaseParamId = 4;
    static constexpr uint32_t floorParamId = 5;

    enum class Mode { Peak = 0, Rms = 1 };

    static constexpr float minGainDb = -24.0f;
    static constexpr float maxGainDb = 24.0f;
    static constexpr float maxAttackMs = 1000.0f;
    static constexpr float defaultAttackMs = 10.0f;
    static constexpr float minReleaseMs = 1.0f;
    static constexpr float maxReleaseMs = 5000.0f;
    static constexpr float defaultReleaseMs = 150.0f;
    static constexpr float minFloorDb = -96.0f;
    static constexpr float maxFloorDb = -6.0f;
    static constexpr float defaultFloorDb = -60.0f;

    // One-pole coefficient for a time constant, 0 for a time of 0.
    [[nodiscard]] static float coefficientFor (float ms, double sampleRate) noexcept;

    // The output mapping: envelope amplitude to [0, 1].
    [[nodiscard]] static float mapToOutput (float envelope, float gainDb, float floorDb) noexcept;

    EnvelopeFollowerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread only, called once by GraphModel::addLiveNode. May be
    // null, guarded in processBlock().
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // --- UI display (audio thread writes, message thread reads) -----------
    // Defined in NodeDisplayTypes.h, so NodeStateSnapshot.h needs no processor.
    static constexpr double displayHopSeconds = 0.005;
    static constexpr int displayFrames = kEnvelopeFollowerDisplayFrames;
    using DisplayState = EnvelopeFollowerDisplayState;

    // Message thread only, one reader: returns the hops written since the
    // previous call, at most displayFrames of them.
    [[nodiscard]] DisplayState readDisplayState() noexcept;

    const juce::String getName() const override { return "Envelope Follower"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    std::atomic<int> mode { (int) Mode::Peak };
    std::atomic<float> gainDb { 0.0f };
    std::atomic<float> attackMs { defaultAttackMs };
    std::atomic<float> releaseMs { defaultReleaseMs };
    std::atomic<float> floorDb { defaultFloorDb };

    SourceValueBlock* outputCell = nullptr;   // never owned, see LfoProcessor.h

    // Audio thread only. In RMS mode `detector` holds the smoothed mean
    // square, flagged by detectorIsPower.
    double hostRate = 44100.0;
    float detector = 0.0f;
    bool detectorIsPower = false;

    // --- UI display -------------------------------------------------------
    void publishFrame (float input, float output) noexcept;

    // Audio thread only. The hop maxima live in the detector's domain
    // (amplitude in Peak mode, power in RMS mode), like `detector`.
    int displayHopSize = 1;
    int displayHopPhase = 0;
    float hopInputMax = 0.0f;
    float hopEnvelopeMax = 0.0f;

    std::atomic<float> displayFps { 0.0f };
    std::array<std::atomic<float>, (size_t) displayFrames> frameInputRing {};
    std::array<std::atomic<float>, (size_t) displayFrames> frameOutputRing {};
    std::atomic<uint64_t> framesWritten { 0 };
    uint64_t framesRead = 0;   // message thread only

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EnvelopeFollowerProcessor)
};

} // namespace loom
