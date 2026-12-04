#include "MeterProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
    // Same ~300ms peak-release/RMS-integration ballistics LevelTapProcessor
    // uses for its own Audio-mode readings — see MeterProcessor.h's own
    // class comment for why the constants are duplicated rather than shared.
    constexpr float peakReleaseSeconds = 0.3f;

    // Ballistics, approximately the standards' meters as one-pole
    // integrators on the rectified signal, per sample:
    //  - VU: an average-responding meter reaching 99% of a step in 300 ms
    //    (time constant 0.3 / ln 100), read RMS-calibrated for a sine
    //    (x pi / (2 sqrt 2)), as a VU meter's scale is.
    //  - PPM: a quasi-peak meter after DIN 45406 / IEC 60268-10 Type I,
    //    5 ms integration (a 5 ms burst reads within 1 dB, time constant
    //    2.26 ms) and a 20 dB fall in 1.5 s (time constant 1.5 / ln 10).
    constexpr int ballisticsDigital = 0;
    constexpr int ballisticsVu = 1;
    constexpr int ballisticsPpm = 2;
    constexpr double vuTimeConstant = 0.3 / 4.60517;
    constexpr float vuSineScale = 1.11072f;
    constexpr double ppmAttackTimeConstant = 0.00226;
    constexpr double ppmReleaseTimeConstant = 1.5 / 2.302585;

    float onePoleCoeff (double sampleRate, double timeConstant)
    {
        return (float) (1.0 - std::exp (-1.0 / (juce::jmax (1.0, sampleRate) * timeConstant)));
    }

    // SpectrumSpeed's release times, seconds to fall 60 dB.
    constexpr double spectrumReleaseSeconds[3] = { 0.35, 1.0, 3.0 };
    constexpr float rmsSmoothingSeconds = 0.3f;

    // Matches ui/src/lib/length/lengthUnits.ts's NOTE_DIVISIONS_BEATS/
    // NOTE_MOD_MULTIPLIER exactly (values and order) — same duplication-
    // across-processors DESIGN NOTE DelayProcessor.cpp's own copy already
    // carries (no header currently exposes either table).
    constexpr float beatsPerDivision[10] =
    {
        0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f
    };
    constexpr float noteModMultiplier[3] = { 1.0f, 1.5f, 2.0f / 3.0f };   // Straight, Dotted, Triplet

    // Wall-clock, not block-count — identical shape to LevelTapProcessor.cpp's
    // own decayExponentFor (and TruePeakDetector's), duplicated per this
    // file's own "constants must stay independently correct" note.
    float decayExponentFor (double sampleRate, float seconds)
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return -1.0e30f;

        return static_cast<float> (std::log (0.001) / (static_cast<double> (seconds) * sampleRate));
    }
}

MeterProcessor::MeterProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void MeterProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    peakDecayExponent = decayExponentFor (sampleRate, peakReleaseSeconds);
    rmsSmoothingExponent = decayExponentFor (sampleRate, rmsSmoothingSeconds);

    peakLeft.store (0.0f, std::memory_order_relaxed);
    peakRight.store (0.0f, std::memory_order_relaxed);
    rmsLeft.store (0.0f, std::memory_order_relaxed);
    rmsRight.store (0.0f, std::memory_order_relaxed);
    // clipCount is deliberately NOT reset here - same session-long counter
    // contract LevelTapProcessor::clipCount's own getter comment establishes.

    truePeakDetector.prepare (sampleRate, samplesPerBlock);
    truePeakMax.store (0.0f, std::memory_order_relaxed);
    wasPlaying = false;

    vuCoeff = onePoleCoeff (sampleRate, vuTimeConstant);
    ppmAttackCoeff = onePoleCoeff (sampleRate, ppmAttackTimeConstant);
    ppmReleaseCoeff = onePoleCoeff (sampleRate, ppmReleaseTimeConstant);
    ballisticA = ballisticB = 0.0f;
    levelLeft.store (0.0f, std::memory_order_relaxed);
    levelRight.store (0.0f, std::memory_order_relaxed);
    sideScratch.setSize (1, juce::jmax (1, samplesPerBlock));

    spectrumScratch.assign ((size_t) spectrumFftSize * 2, 0.0f);
    spectrumAnalyzer.prepare (sampleRate);

    spectrumScratchHigh.assign ((size_t) spectrumFftSizeHigh * 2, 0.0f);
    spectrumAnalyzerHigh.prepare (sampleRate);
    spectrumAnalyzerSide.prepare (sampleRate);
    spectrumAnalyzerSideHigh.prepare (sampleRate);

    loudnessMeter.prepare (sampleRate);
    stereoAnalyzer.prepare (sampleRate);
    scopeCapture.prepare (sampleRate, samplesPerBlock);
}

void MeterProcessor::releaseResources() {}

void MeterProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == kMeterViewParamId)
        activeView.store (static_cast<int> (value), std::memory_order_relaxed);
    else if (paramId == kMeterScopeWindowParamId)
    {
        scopeWindowMs.store (value, std::memory_order_relaxed);
        scopeCapture.setWindowMs (value);
    }
    else if (paramId == kMeterScopeSyncParamId)
        scopeSyncEnabled.store (juce::jlimit (0, 1, (int) std::round (value)), std::memory_order_relaxed);
    else if (paramId == kMeterScopeDivisionParamId)
        scopeDivision.store (juce::jlimit (0, 9, (int) std::round (value)), std::memory_order_relaxed);
    else if (paramId == kMeterScopeModParamId)
        scopeMod.store (juce::jlimit (0, 2, (int) std::round (value)), std::memory_order_relaxed);
    else if (paramId == kMeterScopeQualityParamId)
        scopeCapture.setResolution (value >= 0.5f);
    else if (paramId == kMeterSpectrumQualityParamId)
        spectrumQuality.store (value >= 0.5f ? 1 : 0, std::memory_order_relaxed);
    else if (paramId == kMeterResetOnPlayParamId)
        resetOnPlay.store (value >= 0.5f ? 1 : 0, std::memory_order_relaxed);
    else if (paramId == kMeterBallisticsParamId)
        ballisticsMode.store (juce::jlimit (0, 2, (int) std::round (value)), std::memory_order_relaxed);
    else if (paramId == kMeterChannelModeParamId)
        channelMode.store (value >= 0.5f ? 1 : 0, std::memory_order_relaxed);
    else if (paramId == kMeterSpectrumSpeedParamId)
    {
        const auto seconds = spectrumReleaseSeconds[juce::jlimit (0, 2, (int) std::round (value))];
        for (auto* analyzer : { &spectrumAnalyzer, &spectrumAnalyzerHigh, &spectrumAnalyzerSide, &spectrumAnalyzerSideHigh })
            analyzer->setReleaseSeconds (seconds);
    }

    // Scale/Ballistics/Target/SpectrumSlope/SpectrumHold/LoudnessTarget/
    // SpectrumShape (kMeterScaleParamId/kMeterBallisticsParamId/
    // kMeterTargetParamId/kMeterSpectrumSlopeParamId/
    // kMeterSpectrumHoldParamId/kMeterLoudnessTargetParamId/
    // kMeterSpectrumShapeParamId) are all display-only, reshaped entirely
    // frontend-side on the already-pushed peak/band/LUFS values (see
    // meterShared.tsx/SpectrumView.tsx/LoudnessView.tsx) - no backend DSP
    // reads any of them, same "known id, deliberately no-op here" contract
    // every other purely-cosmetic param in this codebase already uses.
}

void MeterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    // Never transforms the signal - audio in equals audio out, bit for bit.
    // Nothing below writes to `buffer`.

    // A loudness reset, asked from the UI or by the stop-to-play edge while
    // ResetOnPlay is on. Only the edge counts: a loop wrap or a seek keeps
    // the transport playing. LoudnessMeter::reset only clears fixed-size
    // arrays and atomics, so it is safe here.
    bool playing = false;
    if (auto* playHead = getPlayHead())
        if (const auto position = playHead->getPosition(); position.hasValue())
            playing = position->getIsPlaying();
    const bool playEdge = playing && ! wasPlaying;
    wasPlaying = playing;
    if (loudnessResetRequested.exchange (false, std::memory_order_acq_rel)
        || (playEdge && resetOnPlay.load (std::memory_order_relaxed) != 0))
    {
        loudnessMeter.reset();
        truePeakMax.store (0.0f, std::memory_order_relaxed);
    }

    const auto numChannels = buffer.getNumChannels();
    const auto numSamples = buffer.getNumSamples();

    // Resolve this block's real ballistics from the cached per-sample
    // exponents - see prepareToPlay. Same "whatever numSamples this call
    // was actually handed" reasoning LevelTapProcessor::processBlock uses.
    const int ballisticsSamples = juce::jmax (1, numSamples);
    const float peakDecayCoeff = std::exp (peakDecayExponent * static_cast<float> (ballisticsSamples));
    const float rmsSmoothingCoeff = 1.0f - std::exp (rmsSmoothingExponent * static_cast<float> (ballisticsSamples));

    // The two metered channels: L and R, or Mid (L+R)/2 and Side (L-R)/2 in
    // Mid/Side mode. One pass gives each one's peak, its RMS and the
    // Ballistics integrator. "left"/"right" below mean these two channels.
    const bool midSide = channelMode.load (std::memory_order_relaxed) != 0;
    const int ballistics = ballisticsMode.load (std::memory_order_relaxed);
    const float* inL = numChannels > 0 ? buffer.getReadPointer (0) : nullptr;
    const float* inR = numChannels > 1 ? buffer.getReadPointer (1) : inL;

    float leftPeakBlock = 0.0f, rightPeakBlock = 0.0f;
    double leftSquares = 0.0, rightSquares = 0.0;
    float levelA = ballisticA, levelB = ballisticB;
    if (inL != nullptr)
    {
        for (int i = 0; i < numSamples; ++i)
        {
            const float a = midSide ? 0.5f * (inL[i] + inR[i]) : inL[i];
            const float b = midSide ? 0.5f * (inL[i] - inR[i]) : inR[i];
            const float absA = std::abs (a);
            const float absB = std::abs (b);
            leftPeakBlock = std::max (leftPeakBlock, absA);
            rightPeakBlock = std::max (rightPeakBlock, absB);
            leftSquares += (double) a * (double) a;
            rightSquares += (double) b * (double) b;
            if (ballistics == ballisticsVu)
            {
                levelA += (absA - levelA) * vuCoeff;
                levelB += (absB - levelB) * vuCoeff;
            }
            else if (ballistics == ballisticsPpm)
            {
                levelA += (absA - levelA) * (absA > levelA ? ppmAttackCoeff : ppmReleaseCoeff);
                levelB += (absB - levelB) * (absB > levelB ? ppmAttackCoeff : ppmReleaseCoeff);
            }
        }
    }
    const float leftRmsBlock = numSamples > 0 ? (float) std::sqrt (leftSquares / numSamples) : 0.0f;
    const float rightRmsBlock = numSamples > 0 ? (float) std::sqrt (rightSquares / numSamples) : 0.0f;

    // A NaN or Inf sample (a plugin blowing up) makes the RMS non-finite.
    // Skip every reading this block: the EMAs, the integrators and the
    // loudness, true-peak and spectrum filters would otherwise hold NaN
    // until the next prepare.
    if (! std::isfinite (leftRmsBlock) || ! std::isfinite (rightRmsBlock))
        return;
    ballisticA = levelA;
    ballisticB = levelB;

    // Same ">=, not >" hold-then-decay shape LevelTapProcessor::peakLeft/
    // peakRight already use - see that field's own comment for why a
    // sustained constant peak must hold rather than flicker every other
    // block.
    const auto currentPeakLeft = peakLeft.load (std::memory_order_relaxed);
    peakLeft.store (leftPeakBlock >= currentPeakLeft ? leftPeakBlock : currentPeakLeft * peakDecayCoeff,
                     std::memory_order_relaxed);
    const auto currentPeakRight = peakRight.load (std::memory_order_relaxed);
    peakRight.store (rightPeakBlock >= currentPeakRight ? rightPeakBlock : currentPeakRight * peakDecayCoeff,
                      std::memory_order_relaxed);

    const auto currentRmsLeft = rmsLeft.load (std::memory_order_relaxed);
    rmsLeft.store (currentRmsLeft + (leftRmsBlock - currentRmsLeft) * rmsSmoothingCoeff, std::memory_order_relaxed);
    const auto currentRmsRight = rmsRight.load (std::memory_order_relaxed);
    rmsRight.store (currentRmsRight + (rightRmsBlock - currentRmsRight) * rmsSmoothingCoeff, std::memory_order_relaxed);

    // The gauge level: Digital is the peak with its 300 ms release, VU and
    // PPM the integrators.
    if (ballistics == ballisticsVu)
    {
        levelLeft.store (ballisticA * vuSineScale, std::memory_order_relaxed);
        levelRight.store (ballisticB * vuSineScale, std::memory_order_relaxed);
    }
    else if (ballistics == ballisticsPpm)
    {
        levelLeft.store (ballisticA, std::memory_order_relaxed);
        levelRight.store (ballisticB, std::memory_order_relaxed);
    }
    else
    {
        levelLeft.store (peakLeft.load (std::memory_order_relaxed), std::memory_order_relaxed);
        levelRight.store (peakRight.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }

    // Clips are counted on L/R, the samples that leave the node, whatever
    // the metered channels are.
    const float clipL = midSide ? buffer.getMagnitude (0, 0, numSamples) : leftPeakBlock;
    const float clipR = midSide ? (numChannels > 1 ? buffer.getMagnitude (1, 0, numSamples) : clipL) : rightPeakBlock;
    if (clipL >= 1.0f || clipR >= 1.0f)
        clipCount.fetch_add (1, std::memory_order_relaxed);

    truePeakDetector.process (buffer);
    // This block's own true peak, not the readouts' decaying hold: right
    // after a reset that hold still carries the old peak for ~300ms.
    if (const auto tp = truePeakDetector.getLastBlockPeak(); tp > truePeakMax.load (std::memory_order_relaxed))
        truePeakMax.store (tp, std::memory_order_relaxed);

    // Loudness and correlation/width run unconditionally regardless of
    // `activeView` - see this class's own comment (and LoudnessMeter's own)
    // for why integration/the Level-footer values can't be gated on a tab.
    loudnessMeter.process (buffer);

    const auto view = activeView.load (std::memory_order_relaxed);

    stereoAnalyzer.process (buffer, view == (int) View::Stereo);

    // Spectrum bands: the most expensive analysis here (one FFT per
    // fftSize accumulated samples), so it only runs while the Spectrum
    // view (any shape, Sono included) is actually the active tab - see this class's own
    // comment and the design spec's "Backend: MeterProcessor" table. Feeds
    // exactly one of the two analyzers, chosen by SpectrumQuality - never
    // both, so cost never doubles regardless of quality.
    if (view == (int) View::Spectrum)
    {
        const bool high = spectrumQuality.load (std::memory_order_relaxed) != 0;
        // The analyzer sums the channels, so `buffer` reads as Mid.
        if (high)
            spectrumAnalyzerHigh.feedBlock (buffer, spectrumFftHigh, spectrumWindowHigh, spectrumScratchHigh);
        else
            spectrumAnalyzer.feedBlock (buffer, spectrumFft, spectrumWindow, spectrumScratch);

        if (midSide && inL != nullptr && numSamples <= sideScratch.getNumSamples())
        {
            // A view of the preallocated scratch, sized to this block: no
            // allocation.
            juce::AudioBuffer<float> side (sideScratch.getArrayOfWritePointers(), 1, numSamples);
            auto* out = side.getWritePointer (0);
            for (int i = 0; i < numSamples; ++i)
                out[i] = 0.5f * (inL[i] - inR[i]);
            if (high)
                spectrumAnalyzerSideHigh.feedBlock (side, spectrumFftHigh, spectrumWindowHigh, spectrumScratchHigh);
            else
                spectrumAnalyzerSide.feedBlock (side, spectrumFft, spectrumWindow, spectrumScratch);
        }
    }

    if (view == (int) View::Scope)
    {
        // Tempo-synced window: resolve Division/Mod against the live
        // playhead BPM each block, same "processor owns sync resolution"
        // shape DelayProcessor::processBlock already uses (120bpm fallback
        // when no playhead/position is available yet). ScopeWindow
        // (kMeterScopeWindowParamId) stays live but is only actually
        // applied while ScopeSync is Off.
        if (scopeSyncEnabled.load (std::memory_order_relaxed) != 0)
        {
            double bpm = 120.0;
            if (auto* playHead = getPlayHead())
                if (const auto position = playHead->getPosition(); position.hasValue())
                    if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                        bpm = *bpmOpt;

            const auto div = juce::jlimit (0, 9, scopeDivision.load (std::memory_order_relaxed));
            const auto mod = juce::jlimit (0, 2, scopeMod.load (std::memory_order_relaxed));
            const auto beats = beatsPerDivision[(size_t) div] * noteModMultiplier[(size_t) mod];
            scopeCapture.setWindowMs ((float) (beats * (60000.0 / juce::jmax (1.0, bpm))));
        }
        else
        {
            // Sync overwrote the capture's window; the knob owns it again.
            scopeCapture.setWindowMs (scopeWindowMs.load (std::memory_order_relaxed));
        }

        scopeCapture.process (buffer);
    }
}

} // namespace loom
