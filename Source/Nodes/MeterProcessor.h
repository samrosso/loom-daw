#pragma once

#include "Analysis/LoudnessMeter.h"
#include "Analysis/ScopeCapture.h"
#include "Analysis/SpectrumAnalyzer.h"
#include "Analysis/StereoAnalyzer.h"
#include "Analysis/TruePeakDetector.h"
#include "ParameterizedNode.h"

#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <vector>

namespace loom
{

/**
    Live processor for NodeKind::Meter (NodeKindTraits::createProcessor) —
    Phase 2 of the removed spec 2026-08-30-meter-node-views-design (git history)
    replaces the Phase 1 PassthroughProcessor reuse with a real, dedicated
    processor that owns its OWN analysis rather than reading the edge tap
    feeding its input. Audio in equals audio out, bit for bit — a spy, never
    a transform, same "extra graph node as an observer" shape
    LevelTapProcessor already establishes; the difference is ownership, not
    behaviour: one MeterProcessor exists per Meter node (rather than one tap
    per edge), so it can afford to allocate every view's buffers once in
    prepareToPlay and never again, which is the whole reason a view switch
    can never allocate (see the design spec's own "Backend: MeterProcessor"
    section).

    Fixed 2-channel (stereo) bus in and out, matching ProjectController::
    buildDescriptor's NodeKind::Meter ports exactly (one stereo Audio In,
    one stereo Audio Out) — unlike LevelTapProcessor, whose channel count is
    a constructor argument because it's instantiated once per live edge of
    any width, this node's channel count is always 2.

    Peak/RMS/true-peak/clip-count use the EXACT same ballistics
    LevelTapProcessor's own Audio-mode processBlock already establishes
    (instant-attack/~300ms-release peak, symmetric ~300ms RMS EMA,
    monotonic clip counter) — duplicated here rather than shared, the same
    "two independent implementations must still agree on the CONSTANTS, not
    the code" tradeoff TruePeakDetector's own class comment already accepts
    for true peak specifically (see MeterProcessor.cpp's own decayExponentFor).

    `activeView` (View param, kMeterViewParamId) selects which of the seven
    tab-strip views is live. Written message-thread-only via setParamValue,
    read audio-thread-side — same plain-atomic single-writer/single-reader
    contract TransportState/LevelTapProcessor already establish
    project-wide.

    Phase 3 ("Spectrum family") adds a SpectrumAnalyzer (Source/Nodes/
    Analysis/SpectrumAnalyzer.h — the same class FilterProcessor's own
    overlay was extracted to use) at order 11 (2048-point) / 96 bands
    (kMeterSpectrumBandCount) — finer than FilterProcessor's 512-point/24
    bands, since these bars are the main event here rather than a
    background overlay. Gated on `activeView`: spectrum analysis (one FFT
    per fftSize accumulated samples) only runs while the Spectrum view is
    active, whatever its shape: the spectrogram is the view's "Sono" shape
    and draws the same `bands` array, so one analyzer backs both. The
    FFT engine, window and scratch buffer are owned here (not inside
    SpectrumAnalyzer, which stays caller-owned/shared — see its own class
    comment) since this processor has exactly one measurement point, unlike
    FilterProcessor's two.

    Meter node polish round 2 adds a SECOND SpectrumAnalyzer/FFT/window/
    scratch set at order 13 (8192-point) alongside the Phase-3 order-11 one
    — SpectrumQuality (kMeterSpectrumQualityParamId) picks which pair
    processBlock feeds and copySpectrumBands reads. Both are always
    prepared in prepareToPlay (never constructed/destroyed off it — that
    would be an audio-thread allocation), so switching quality live is just
    an atomic flip between two already-warm analyzers, not a reconstruction.
    Both publish exactly kMeterSpectrumBandCount bands, so the pushed
    payload shape never changes with quality.

    Phase 4 ("Remaining views") adds the final three analysis units, each
    following the design spec's own "Backend: MeterProcessor" gating table
    exactly:
      - LoudnessMeter (Source/Nodes/Analysis/LoudnessMeter.h) — Momentary/
        Short-term/Integrated LUFS and Loudness Range, ALWAYS processed
        regardless of `activeView` (unlike every other Phase-3/4 unit) —
        integration is meaningless if it restarts on a tab change (see that
        class's own comment).
      - StereoAnalyzer (Source/Nodes/Analysis/StereoAnalyzer.h) — its own
        correlation/width are also always processed (cheap, two MACs per
        sample, and shown on the Level view's footer as well as their own
        Stereo view); only its goniometer point ring is gated, on the
        Stereo view specifically.
      - ScopeCapture (Source/Nodes/Analysis/ScopeCapture.h) — gated on the
        Scope (Oscilloscope) view alone, the same "only this view's analysis
        is genuinely wasted work elsewhere" reasoning Spectrum already
        established for SpectrumAnalyzer.
    ScopeWindow (kMeterScopeWindowParamId) is the one Phase-4 param with
    real backend behaviour — setParamValue forwards it straight to
    ScopeCapture::setWindowMs. LoudnessTarget (kMeterLoudnessTargetParamId)
    stays a display-only no-op here, same as Scale/Ballistics/Target/
    SpectrumSlope/SpectrumHold — it's purely a reference line LoudnessView.tsx
    draws over the already-published LUFS readings.

    Meter node polish round 2 (user-reported) adds four more params, all
    NodeKind::Meter only:
      - ScopeSync/ScopeDivision/ScopeMod (kMeterScopeSyncParamId/
        kMeterScopeDivisionParamId/kMeterScopeModParamId) — real backend
        behaviour, the same "processor owns sync resolution" shape
        DelayProcessor::processBlock already uses (see that file's own
        resolveDelayMs/beatsPerDivision/noteModMultiplier). While ScopeSync
        is On, processBlock reads the live playhead BPM (120 fallback, same
        as DelayProcessor) each block and resolves Division/Mod into a
        window length, forwarding it to ScopeCapture::setWindowMs — ahead of
        ScopeWindow itself, which stays live but only takes effect while
        ScopeSync is Off.
      - ScopeQuality (kMeterScopeQualityParamId) — forwarded straight to
        ScopeCapture::setResolution (Low/High -> 128/512 min/max pairs, see
        that class's own comment).
      - SpectrumQuality (kMeterSpectrumQualityParamId) — selects which of
        the two SpectrumAnalyzer instances below is fed/read each block. No
        analyzer is ever reconstructed at runtime (RT-unsafe); both are
        always prepared, only one is ever touched per block.
      - SpectrumShape (kMeterSpectrumShapeParamId) is display-only, same
        no-op contract as SpectrumSlope/SpectrumHold — purely a frontend
        redraw of the already-published `bands` array.
*/
class MeterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Matches kMeterViewParamId's stepped order exactly (GraphTypes.h) and
    // ui/src/nodes/meter/MeterViewTabs.tsx's METER_VIEWS array — hand-synced,
    // see AGENTS.md gotcha #8.
    // Spectrogram is Spectrum's "Sono" shape, and Correlation and Gonio are
    // one Stereo view, so both are fed by one view each.
    enum class View { Level = 0, Spectrum = 1, Loudness = 2, Stereo = 3, Scope = 4 };

    MeterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message-thread reads of the audio thread's latest published readings —
    // same single-writer/single-reader atomic contract LevelTapProcessor's
    // own getters already establish.
    [[nodiscard]] float getPeakLeft() const noexcept { return peakLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getPeakRight() const noexcept { return peakRight.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsLeft() const noexcept { return rmsLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsRight() const noexcept { return rmsRight.load (std::memory_order_relaxed); }
    [[nodiscard]] float getTruePeakLeft() const noexcept { return truePeakDetector.getTruePeakLeft(); }
    [[nodiscard]] float getTruePeakRight() const noexcept { return truePeakDetector.getTruePeakRight(); }
    [[nodiscard]] uint32_t getClipCount() const noexcept { return clipCount.load (std::memory_order_relaxed); }
    // Linear true peak, the highest since the last loudness reset. Latched
    // here rather than in the UI so it keeps counting while the node is off
    // screen (no pushes then, see setLiveVisibility).
    [[nodiscard]] float getTruePeakMax() const noexcept { return truePeakMax.load (std::memory_order_relaxed); }
    // The gauge level after Ballistics: the peak itself in Digital, the
    // per-sample integrator in VU and PPM. L/R, or Mid/Side in that mode.
    [[nodiscard]] float getLevelLeft() const noexcept { return levelLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getLevelRight() const noexcept { return levelRight.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isMidSide() const noexcept { return channelMode.load (std::memory_order_relaxed) != 0; }

    // Message-thread only. Asks the next processBlock to clear integrated
    // loudness, LRA and the true-peak max. A flag, not a direct reset:
    // LoudnessMeter's state belongs to the audio thread.
    void requestLoudnessReset() noexcept { loudnessResetRequested.store (true, std::memory_order_release); }
    [[nodiscard]] int getActiveView() const noexcept { return activeView.load (std::memory_order_relaxed); }

    // Message-thread only. Fills `dest` with exactly kMeterSpectrumBandCount
    // values, read from whichever of the two analyzers SpectrumQuality
    // currently selects — meaningful only while the Spectrum view is active (processBlock only feeds the active analyzer then);
    // reads back whatever was last published otherwise; still safe to call
    // any time since SpectrumAnalyzer::prepare zeroes both.
    void copySpectrumBands (float* dest) const noexcept
    {
        (spectrumQuality.load (std::memory_order_relaxed) != 0 ? spectrumAnalyzerHigh : spectrumAnalyzer).copyBands (dest);
    }

    // Message-thread only. Side's bands, meaningful only in Mid/Side mode
    // with the Spectrum view active; `copySpectrumBands` is then Mid.
    void copySpectrumBandsSide (float* dest) const noexcept
    {
        (spectrumQuality.load (std::memory_order_relaxed) != 0 ? spectrumAnalyzerSideHigh : spectrumAnalyzerSide).copyBands (dest);
    }

    // Phase 4 — LoudnessMeter's own readings, always meaningful (processBlock
    // feeds it unconditionally regardless of `activeView` — see this class's
    // own comment).
    [[nodiscard]] float getMomentaryLufs() const noexcept { return loudnessMeter.getMomentaryLufs(); }
    [[nodiscard]] float getShortTermLufs() const noexcept { return loudnessMeter.getShortTermLufs(); }
    [[nodiscard]] float getIntegratedLufs() const noexcept { return loudnessMeter.getIntegratedLufs(); }
    [[nodiscard]] float getLoudnessRange() const noexcept { return loudnessMeter.getLoudnessRange(); }

    // Phase 4 — StereoAnalyzer's correlation/width, always meaningful (same
    // "always processed" reasoning as loudness above).
    [[nodiscard]] float getCorrelation() const noexcept { return stereoAnalyzer.getCorrelation(); }
    [[nodiscard]] float getWidth() const noexcept { return stereoAnalyzer.getWidth(); }

    // Message-thread only. Fills `minDest`/`maxDest` with exactly
    // getScopeFrameCount() values each — meaningful only while the Scope
    // (Oscilloscope) view is active; reads back whatever was last published
    // otherwise.
    void copyScopeFrame (float* minDest, float* maxDest) const noexcept { scopeCapture.copyFrame (minDest, maxDest); }

    // Message-thread only. ScopeQuality's own Low/High -> 128/512 selection
    // — see ScopeCapture::getFrameCount's own comment.
    [[nodiscard]] int getScopeFrameCount() const noexcept { return scopeCapture.getFrameCount(); }

    // Message-thread only. Fills `xDest`/`yDest` with exactly
    // kMeterGoniometerPointCount values each — meaningful only while the
    // Stereo view is active; reads back whatever was last published
    // otherwise.
    void copyGoniometerPoints (float* xDest, float* yDest) const noexcept
    { stereoAnalyzer.copyGoniometerPoints (xDest, yDest); }

    const juce::String getName() const override { return "Meter"; }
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
    std::atomic<float> peakLeft { 0.0f };
    std::atomic<float> peakRight { 0.0f };
    std::atomic<float> rmsLeft { 0.0f };
    std::atomic<float> rmsRight { 0.0f };
    std::atomic<uint32_t> clipCount { 0 };
    std::atomic<int> activeView { 0 };
    std::atomic<float> truePeakMax { 0.0f };
    std::atomic<bool> loudnessResetRequested { false };
    // ResetOnPlay (kMeterResetOnPlayParamId), and the transport state seen
    // by the previous block, for the stop-to-play edge. wasPlaying is
    // audio-thread only.
    std::atomic<int> resetOnPlay { 0 };
    bool wasPlaying = false;

    // Ballistics (kMeterBallisticsParamId): 0 Digital, 1 VU, 2 PPM. The
    // integrators' state is audio-thread only; levelLeft/Right publish it.
    std::atomic<int> ballisticsMode { 2 };
    std::atomic<int> channelMode { 0 };   // kMeterChannelModeParamId: 0 Stereo, 1 Mid/Side
    std::atomic<float> levelLeft { 0.0f };
    std::atomic<float> levelRight { 0.0f };
    float ballisticA = 0.0f;
    float ballisticB = 0.0f;
    float vuCoeff = 0.0f;
    float ppmAttackCoeff = 0.0f;
    float ppmReleaseCoeff = 0.0f;
    // Side, for the Side analyzers, built per block in Mid/Side mode. Sized
    // in prepareToPlay; a longer block skips the Side spectrum.
    juce::AudioBuffer<float> sideScratch;

    // Scope tempo sync (kMeterScopeSyncParamId/kMeterScopeDivisionParamId/
    // kMeterScopeModParamId) — resolved against the live playhead BPM each
    // block in processBlock, same "processor owns sync resolution" shape
    // DelayProcessor::processBlock already uses. scopeSyncEnabled defaults
    // to 1 (On) so a freshly-dropped Meter node's Scope view opens already
    // tempo-synced at the param's own 1/4 default (kMeterScopeDivisionParamId).
    std::atomic<int> scopeSyncEnabled { 1 };
    std::atomic<int> scopeDivision { 3 };   // index into NOTE_DIVISIONS_BEATS — 3 == "1/4"
    std::atomic<int> scopeMod { 0 };        // Straight/Dotted/Triplet
    // The ScopeWindow knob's own value. Sync writes ScopeCapture's window
    // every block, so this is what puts the knob's length back once Sync
    // turns off.
    std::atomic<float> scopeWindowMs { 30.0f };

    // Always constructed/prepared, always processed — unlike
    // LevelTapProcessor's opt-in truePeakEnabled (most edges never feed a
    // Meter/Output node), every Meter node's own true peak is genuinely
    // always wanted, so there is nothing to gate here.
    TruePeakDetector truePeakDetector { 2 };

    // Per-sample decay/smoothing exponents, computed once in prepareToPlay
    // from the sample rate alone — see MeterProcessor.cpp's decayExponentFor
    // and LevelTapProcessor.cpp's identical wall-clock-not-block-count
    // reasoning.
    float peakDecayExponent = 0.0f;
    float rmsSmoothingExponent = 0.0f;

    // Spectrum view (Phase 3) — see this class's own comment
    // for why the FFT engine/window/scratch live here rather than inside
    // SpectrumAnalyzer, and why 2048-point/96 bands rather than
    // FilterProcessor's 512-point/24.
    static constexpr int spectrumFftOrder = 11;
    static constexpr int spectrumFftSize = 1 << spectrumFftOrder;

    juce::dsp::FFT spectrumFft { spectrumFftOrder };
    juce::dsp::WindowingFunction<float> spectrumWindow { (size_t) spectrumFftSize, juce::dsp::WindowingFunction<float>::hann };
    std::vector<float> spectrumScratch;   // 2*spectrumFftSize - shared in-place FFT work buffer
    SpectrumAnalyzer spectrumAnalyzer { spectrumFftOrder, kMeterSpectrumBandCount };

    // SpectrumQuality "High" (kMeterSpectrumQualityParamId) - a second,
    // independent FFT/window/scratch/analyzer set at order 13 (8192-point),
    // the low-frequency resolution fix (~5Hz bins vs the order-11 set's
    // ~21Hz). Always prepared alongside the order-11 set above; processBlock
    // feeds only whichever `spectrumQuality` currently selects, so there is
    // never a live reconstruction (RT-unsafe) on a quality change, just an
    // atomic flip between two already-warm analyzers.
    static constexpr int spectrumFftOrderHigh = 13;
    static constexpr int spectrumFftSizeHigh = 1 << spectrumFftOrderHigh;

    juce::dsp::FFT spectrumFftHigh { spectrumFftOrderHigh };
    juce::dsp::WindowingFunction<float> spectrumWindowHigh { (size_t) spectrumFftSizeHigh, juce::dsp::WindowingFunction<float>::hann };
    std::vector<float> spectrumScratchHigh;   // 2*spectrumFftSizeHigh
    SpectrumAnalyzer spectrumAnalyzerHigh { spectrumFftOrderHigh, kMeterSpectrumBandCount };
    std::atomic<int> spectrumQuality { 0 };   // 0 = Low (order 11), 1 = High (order 13)

    // Mid/Side mode's Side spectrum, one per quality. They share the FFT,
    // window and scratch of their quality with the analyzers above: each
    // feedBlock uses the scratch only while it runs.
    SpectrumAnalyzer spectrumAnalyzerSide { spectrumFftOrder, kMeterSpectrumBandCount };
    SpectrumAnalyzer spectrumAnalyzerSideHigh { spectrumFftOrderHigh, kMeterSpectrumBandCount };

    // Phase 4 ("Remaining views") — see this class's own comment for each
    // unit's own gating (LoudnessMeter/StereoAnalyzer's correlation+width
    // always process; ScopeCapture and StereoAnalyzer's goniometer ring are
    // gated on their own view).
    LoudnessMeter loudnessMeter;
    StereoAnalyzer stereoAnalyzer;
    ScopeCapture scopeCapture;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MeterProcessor)
};

} // namespace loom
