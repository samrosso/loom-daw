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
    Pass-through stereo analyzer, NodeKind::Meter.
    prepareToPlay allocates everything.

    Loudness and correlation always run.
    Spectrum, goniometer and scope run when shown.
    ScopeSync overrides ScopeWindow from tempo.
*/
class MeterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Must match kMeterViewParamId and METER_VIEWS.
    // Spectrogram is Spectrum's "Sono" shape.
    enum class View { Level = 0, Spectrum = 1, Loudness = 2, Stereo = 3, Scope = 4 };

    MeterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message-thread reads of atomics.
    [[nodiscard]] float getPeakLeft() const noexcept { return peakLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getPeakRight() const noexcept { return peakRight.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsLeft() const noexcept { return rmsLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsRight() const noexcept { return rmsRight.load (std::memory_order_relaxed); }
    [[nodiscard]] float getTruePeakLeft() const noexcept { return truePeakDetector.getTruePeakLeft(); }
    [[nodiscard]] float getTruePeakRight() const noexcept { return truePeakDetector.getTruePeakRight(); }
    [[nodiscard]] uint32_t getClipCount() const noexcept { return clipCount.load (std::memory_order_relaxed); }
    // Highest since reset. Latched here: off-screen gets no pushes.
    [[nodiscard]] float getTruePeakMax() const noexcept { return truePeakMax.load (std::memory_order_relaxed); }
    // Level after Ballistics, L/R or Mid/Side.
    [[nodiscard]] float getLevelLeft() const noexcept { return levelLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getLevelRight() const noexcept { return levelRight.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isMidSide() const noexcept { return channelMode.load (std::memory_order_relaxed) != 0; }

    // Message thread. A flag: audio owns the loudness state.
    void requestLoudnessReset() noexcept { loudnessResetRequested.store (true, std::memory_order_release); }
    [[nodiscard]] int getActiveView() const noexcept { return activeView.load (std::memory_order_relaxed); }

    // Message thread. Fills kMeterSpectrumBandCount values
    // from the selected analyzer. Stale unless Spectrum is shown.
    void copySpectrumBands (float* dest) const noexcept
    {
        (spectrumQuality.load (std::memory_order_relaxed) != 0 ? spectrumAnalyzerHigh : spectrumAnalyzer).copyBands (dest);
    }

    // Side bands, Mid/Side mode only.
    void copySpectrumBandsSide (float* dest) const noexcept
    {
        (spectrumQuality.load (std::memory_order_relaxed) != 0 ? spectrumAnalyzerSideHigh : spectrumAnalyzerSide).copyBands (dest);
    }

    // Always meaningful.
    [[nodiscard]] float getMomentaryLufs() const noexcept { return loudnessMeter.getMomentaryLufs(); }
    [[nodiscard]] float getShortTermLufs() const noexcept { return loudnessMeter.getShortTermLufs(); }
    [[nodiscard]] float getIntegratedLufs() const noexcept { return loudnessMeter.getIntegratedLufs(); }
    [[nodiscard]] float getLoudnessRange() const noexcept { return loudnessMeter.getLoudnessRange(); }

    // Always meaningful.
    [[nodiscard]] float getCorrelation() const noexcept { return stereoAnalyzer.getCorrelation(); }
    [[nodiscard]] float getWidth() const noexcept { return stereoAnalyzer.getWidth(); }

    // Fills getScopeFrameCount() values. Scope view only.
    void copyScopeFrame (float* minDest, float* maxDest) const noexcept { scopeCapture.copyFrame (minDest, maxDest); }

    // 128 or 512, by ScopeQuality.
    [[nodiscard]] int getScopeFrameCount() const noexcept { return scopeCapture.getFrameCount(); }

    // Fills kMeterGoniometerPointCount values. Stereo view only.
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
    // wasPlaying is audio-thread only.
    std::atomic<int> resetOnPlay { 0 };
    bool wasPlaying = false;

    // 0 Digital, 1 VU, 2 PPM.
    std::atomic<int> ballisticsMode { 2 };
    std::atomic<int> channelMode { 0 };   // kMeterChannelModeParamId: 0 Stereo, 1 Mid/Side
    std::atomic<float> levelLeft { 0.0f };
    std::atomic<float> levelRight { 0.0f };
    float ballisticA = 0.0f;
    float ballisticB = 0.0f;
    float vuCoeff = 0.0f;
    float ppmAttackCoeff = 0.0f;
    float ppmReleaseCoeff = 0.0f;
    // Side signal scratch. Longer blocks skip Side.
    juce::AudioBuffer<float> sideScratch;

    // Defaults On, so new Scope views open synced.
    std::atomic<int> scopeSyncEnabled { 1 };
    std::atomic<int> scopeDivision { 3 };   // note division index.
    std::atomic<int> scopeMod { 0 };        // Straight, Dotted, Triplet.
    // Knob value, restored when Sync turns off.
    std::atomic<float> scopeWindowMs { 30.0f };

    // Always processed: every Meter wants true peak.
    TruePeakDetector truePeakDetector { 2 };

    // Per-sample exponents from prepareToPlay.
    float peakDecayExponent = 0.0f;
    float rmsSmoothingExponent = 0.0f;

    // Spectrum view: 2048 points, 96 bands.
    static constexpr int spectrumFftOrder = 11;
    static constexpr int spectrumFftSize = 1 << spectrumFftOrder;

    juce::dsp::FFT spectrumFft { spectrumFftOrder };
    juce::dsp::WindowingFunction<float> spectrumWindow { (size_t) spectrumFftSize, juce::dsp::WindowingFunction<float>::hann };
    std::vector<float> spectrumScratch;   // 2*spectrumFftSize FFT buffer
    SpectrumAnalyzer spectrumAnalyzer { spectrumFftOrder, kMeterSpectrumBandCount };

    // "High" quality: order 13, ~5Hz bins.
    // Always prepared, so switching is an atomic flip.
    static constexpr int spectrumFftOrderHigh = 13;
    static constexpr int spectrumFftSizeHigh = 1 << spectrumFftOrderHigh;

    juce::dsp::FFT spectrumFftHigh { spectrumFftOrderHigh };
    juce::dsp::WindowingFunction<float> spectrumWindowHigh { (size_t) spectrumFftSizeHigh, juce::dsp::WindowingFunction<float>::hann };
    std::vector<float> spectrumScratchHigh;   // 2*spectrumFftSizeHigh
    SpectrumAnalyzer spectrumAnalyzerHigh { spectrumFftOrderHigh, kMeterSpectrumBandCount };
    std::atomic<int> spectrumQuality { 0 };   // 0 Low, 1 High.

    // Side spectra, sharing their quality's FFT scratch.
    SpectrumAnalyzer spectrumAnalyzerSide { spectrumFftOrder, kMeterSpectrumBandCount };
    SpectrumAnalyzer spectrumAnalyzerSideHigh { spectrumFftOrderHigh, kMeterSpectrumBandCount };

    // Gating is described in the class comment.
    LoudnessMeter loudnessMeter;
    StereoAnalyzer stereoAnalyzer;
    ScopeCapture scopeCapture;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MeterProcessor)
};

} // namespace loom
