#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "SyncRelock.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

struct SourceValueBlock;

// CurveLfoPoint lives in GraphTypes.h: it is persisted.

// Curve value at `phase`. Points sorted by x, count >= 1.
// CurveLfoNode.tsx duplicates this formula.
float evaluateCurve (const CurveLfoPoint* points, int count, float phase) noexcept;

// O(1) table lookup. `tableSize` must be a power of two.
float sampleCurveTable (const float* table, int tableSize, float phase) noexcept;

// Tension matching an old Bezier's midpoint. Flat returns 0.
float legacyCurveToTension (float y0, float y1, float legacyCurve) noexcept;

// Converts a legacy Bezier curve in place.
void migrateLegacyCurve (std::vector<CurveLfoPoint>& points);

// One Shot's curve: no closing segment.
// Duplicated in curveLfoShared.ts.
float evaluateOneShotCurve (const CurveLfoPoint* points, int count, float phase) noexcept;

// Clamped lookup over `tableSize + 1` entries.
float sampleOneShotTable (const float* table, int tableSize, float phase) noexcept;

/**
    LFO with a drawn curve, NodeKind::CurveLfo.

    DESIGN NOTE: curves rasterize into TripleBuffer tables.
    DESIGN NOTE: the closing segment is real.
    DESIGN NOTE: Note On, Play and jumps trigger.
    DESIGN NOTE: One Shot skips the closing segment.
    DESIGN NOTE: Slew is last. 0 is bit-exact.
*/
class CurveLfoProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // See LfoProcessor.h's named port id.
    static constexpr uint32_t modOutPortId = 1;

    static constexpr uint32_t rateHzParamId = 1;
    static constexpr uint32_t syncEnabledParamId = 2;
    // Synced cycle in beats. Name and id are legacy.
    static constexpr uint32_t syncDivisionParamId = 3;
    static constexpr uint32_t phaseOffsetParamId = 4;
    // See the "One Shot" and "Delay/Rise" DESIGN NOTEs above.
    static constexpr uint32_t oneShotParamId = 5;
    static constexpr uint32_t delayMsParamId = 6;
    static constexpr uint32_t riseMsParamId = 7;
    static constexpr uint32_t delayBeatsParamId = 8;
    static constexpr uint32_t riseBeatsParamId = 9;
    // See the "output stage" DESIGN NOTE above.
    static constexpr uint32_t amountParamId = 10;
    static constexpr uint32_t offsetParamId = 11;
    static constexpr uint32_t slewMsParamId = 12;
    static constexpr uint32_t unipolarParamId = 13;
    static constexpr float maxTimeMs = 5000.0f;     // same as Envelope's Attack
    static constexpr float maxTimeBeats = 64.0f;    // same as the synced Rate
    static constexpr float maxSlewMs = 1000.0f;

    // In descriptor order.
    static std::vector<ParamDescriptor> makeOneShotParams();

    // In descriptor order, resetValue set.
    static std::vector<ParamDescriptor> makeOutputParams();

    // All later params, for descriptors and load backfill.
    static std::vector<ParamDescriptor> makeAddedParams();

    // Message thread only. Fits two points per 64 cells.
    static constexpr int maxPoints = 256;

    // Power of two, for masking. 32 entries per 64th step.
    static constexpr int tableSize = 2048;

    CurveLfoProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. See SyncRelock.h.
    void setRateBaseCell (const std::atomic<float>* cell) noexcept { syncRelock.setRateBaseCell (cell); }

    // Message thread. `points` sorted by x.
    // Clamped to maxPoints; ignored if empty.
    void setCurve (const std::vector<CurveLfoPoint>& points);

    // Set once. May be null.
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // Cycle position [0, 1), for the UI.
    float getCurrentPhase() const noexcept { return currentPhase.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Custom Curve"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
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
    std::atomic<float> rateHz { 1.0f };
    std::atomic<int> syncEnabled { 0 };    // stepped 0/1.
    std::atomic<float> syncLengthBeats { 1.0f };   // beats per cycle.
    std::atomic<float> phaseOffset { 0.0f };   // turns.
    std::atomic<int> oneShot { 0 };            // stepped 0/1.
    std::atomic<float> delayMs { 0.0f };
    std::atomic<float> riseMs { 0.0f };
    std::atomic<float> delayBeats { 0.0f };
    std::atomic<float> riseBeats { 0.0f };
    std::atomic<float> amount { 1.0f };
    std::atomic<float> offset { 0.0f };
    std::atomic<float> slewMs { 0.0f };
    std::atomic<int> unipolar { 0 };           // 0/1, stepped

    // Both tables built per edit, so toggling is instant.
    struct CurveSnapshot
    {
        std::array<float, (size_t) tableSize> table {};
        std::array<float, (size_t) tableSize + 1> oneShotTable {};   // phase [0, 1] inclusive
    };
    TripleBuffer<CurveSnapshot> curves;   // message thread writes, audio thread reads

    SourceValueBlock* outputCell = nullptr;   // not owned
    std::atomic<float> currentPhase { 0.0f };   // [0, 1)

    // Audio-thread only.
    double phase = 0.0;         // [0, 1], 1 in One Shot.
    double samplesSinceTrigger = 0.0;   // Delay/Rise clock.
    bool phaseLockedToTransport = false;   // armed since Play.
    PlayheadJumpDetector jumpDetector;   // re-lock after jumps.
    SyncRelockDetector syncRelock;       // see SyncRelock.h.
    RelockDeclick relockDeclick;
    double currentSampleRate = 44100.0;
    float slewState = 0.0f;       // the one-pole's last output
    bool slewPrimed = false;      // false: the next sample seeds slewState instead of gliding to it

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CurveLfoProcessor)
};

} // namespace loom
