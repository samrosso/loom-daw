#include "LevelTapProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
    // Release times; MIDI decays faster, like a flash.
    constexpr float audioReleaseSeconds = 0.3f;
    constexpr float midiReleaseSeconds = 0.25f;
    // ~300ms, like real RMS meters.
    constexpr float rmsSmoothingSeconds = 0.3f;

    // Per-sample exponent reaching ~0.1% after `seconds`.
    // Wall-clock, so any block length works.
    float decayExponentFor (double sampleRate, float seconds)
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return -1.0e30f;   // exp underflows to 0: instant decay

        return static_cast<float> (std::log (0.001) / (static_cast<double> (seconds) * sampleRate));
    }

    // Below this block RMS, the tilt estimate freezes.
    constexpr float tiltSilenceFloor = 1.0e-4f;   // ~-80 dBFS
    constexpr float tiltFreqMinHz = 60.0f;
    constexpr float tiltFreqMaxHz = 12000.0f;

    // Evaluated once at load.
    const float tiltLogRange = std::log (tiltFreqMaxHz / tiltFreqMinHz);
}

LevelTapProcessor::LevelTapProcessor (Mode modeIn, int numChannels, bool truePeakEnabledIn)
    : NodeProcessorBase (busesFor (modeIn, numChannels)), mode (modeIn), truePeakEnabled (truePeakEnabledIn)
{
    if (mode == Mode::Audio)
        truePeakDetector.emplace (numChannels);
    else
        heldNotes = std::make_shared<MidiHeldNotes>();
}

void LevelTapProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    // Ballistics derive per block from per-sample exponents.
    juce::ignoreUnused (samplesPerBlock);

    peakDecayExponent = decayExponentFor (sampleRate,
                                          mode == Mode::Midi ? midiReleaseSeconds : audioReleaseSeconds);
    rmsSmoothingExponent = decayExponentFor (sampleRate, rmsSmoothingSeconds);
    level.store (0.0f, std::memory_order_relaxed);
    rmsLevel.store (0.0f, std::memory_order_relaxed);
    rmsLeft.store (0.0f, std::memory_order_relaxed);
    rmsRight.store (0.0f, std::memory_order_relaxed);
    cachedBallisticsSamples = -1;   // the exponents above changed, so any cached coefficient is stale
    lastNoteNumber.store (-1, std::memory_order_relaxed);
    dominantTone.store (0.0f, std::memory_order_relaxed);
    lastSampleForTilt = 0.0f;
    tiltSampleRate = static_cast<float> (sampleRate);

    peakLeft.store (0.0f, std::memory_order_relaxed);
    peakRight.store (0.0f, std::memory_order_relaxed);
    // clipCount deliberately survives reconfiguration.

    if (truePeakDetector.has_value())
        truePeakDetector->prepare (sampleRate, samplesPerBlock);
}

void LevelTapProcessor::releaseResources() {}

void LevelTapProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    // Pass-through: never transforms.
    const float current = level.load (std::memory_order_relaxed);

    // Recompute coefficients only when block length changes.
    const int ballisticsSamples = juce::jmax (1, buffer.getNumSamples());
    if (ballisticsSamples != cachedBallisticsSamples)
    {
        cachedBallisticsSamples = ballisticsSamples;
        cachedDecayCoeff = std::exp (peakDecayExponent * static_cast<float> (ballisticsSamples));
        cachedRmsSmoothingCoeff = 1.0f - std::exp (rmsSmoothingExponent * static_cast<float> (ballisticsSamples));
    }
    const float decayCoeff = cachedDecayCoeff;
    const float rmsSmoothingCoeff = cachedRmsSmoothingCoeff;

    if (mode == Mode::Midi)
    {
        // heldNotes tracks notes for the release on edge removal.
        //
        // DESIGN NOTE: no connect-time All Notes Off.
        // It cut other cables' notes and reached takes.
        // The torn-down edge's release covers splices.

        float triggered = -1.0f;
        int triggeredNote = -1;

        for (const auto metadata : midi)
        {
            const auto message = metadata.getMessage();
            heldNotes->observe (message);
            if (message.isNoteOn() && message.getFloatVelocity() >= triggered)
            {
                triggered = message.getFloatVelocity();
                triggeredNote = message.getNoteNumber();
            }
        }

        const auto next = triggered >= 0.0f ? triggered : current * decayCoeff;
        level.store (next, std::memory_order_relaxed);
        rmsLevel.store (next, std::memory_order_relaxed);
        if (triggeredNote >= 0)
            lastNoteNumber.store (triggeredNote, std::memory_order_relaxed);
        return;
    }

    // One magnitude and RMS read per channel.
    const auto numChannels = buffer.getNumChannels();
    const auto numSamples = buffer.getNumSamples();

    float peak = 0.0f;
    float blockRms = 0.0f;
    float leftPeakBlock = 0.0f, leftRmsBlock = 0.0f;
    float rightPeakBlock = 0.0f, rightRmsBlock = 0.0f;

    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float channelPeak = buffer.getMagnitude (ch, 0, numSamples);
        const float channelRms = buffer.getRMSLevel (ch, 0, numSamples);

        // Skip non-finite blocks, else NaN sticks forever.
        if (! std::isfinite (channelRms))
            return;

        peak = juce::jmax (peak, channelPeak);
        blockRms = juce::jmax (blockRms, channelRms);

        if (ch == 0) { leftPeakBlock = channelPeak; leftRmsBlock = channelRms; }
        if (ch == 1) { rightPeakBlock = channelPeak; rightRmsBlock = channelRms; }
    }

    if (numChannels == 1)   // mono mirrors channel 0 into the right-hand figures
    {
        rightPeakBlock = leftPeakBlock;
        rightRmsBlock = leftRmsBlock;
    }

    // >= not >: a constant peak must hold.
    // Strict > flickers every other block.
    level.store (peak >= current ? peak : current * decayCoeff, std::memory_order_relaxed);

    const auto currentRms = rmsLevel.load (std::memory_order_relaxed);
    rmsLevel.store (currentRms + (blockRms - currentRms) * rmsSmoothingCoeff, std::memory_order_relaxed);

    // Same EMA, per channel.
    const auto currentRmsLeft = rmsLeft.load (std::memory_order_relaxed);
    rmsLeft.store (currentRmsLeft + (leftRmsBlock - currentRmsLeft) * rmsSmoothingCoeff, std::memory_order_relaxed);

    const auto currentRmsRight = rmsRight.load (std::memory_order_relaxed);
    rmsRight.store (currentRmsRight + (rightRmsBlock - currentRmsRight) * rmsSmoothingCoeff, std::memory_order_relaxed);

    // Same >= hold as `level`.
    const auto currentPeakLeft = peakLeft.load (std::memory_order_relaxed);
    peakLeft.store (leftPeakBlock >= currentPeakLeft ? leftPeakBlock : currentPeakLeft * decayCoeff,
                     std::memory_order_relaxed);

    const auto currentPeakRight = peakRight.load (std::memory_order_relaxed);
    peakRight.store (rightPeakBlock >= currentPeakRight ? rightPeakBlock : currentPeakRight * decayCoeff,
                      std::memory_order_relaxed);

    if (leftPeakBlock >= 1.0f || rightPeakBlock >= 1.0f)
        clipCount.fetch_add (1, std::memory_order_relaxed);

    if (truePeakEnabled && truePeakDetector.has_value())
        truePeakDetector->process (buffer);

    // Spectral tilt on channel 0: brightness, no FFT.
    if (numChannels > 0 && leftPeakBlock == 0.0f)
    {
        // All zeros: only the seam sample changes.
        lastSampleForTilt = 0.0f;
    }
    else if (numChannels > 0)
    {
        const float* ch0 = buffer.getReadPointer (0);

        float sumSq = 0.0f, sumSqDiff = 0.0f;
        float prev = lastSampleForTilt;
        for (int n = 0; n < numSamples; ++n)
        {
            const float x = ch0[n];
            const float dx = x - prev;
            sumSq     += x * x;
            sumSqDiff += dx * dx;
            prev = x;
        }
        lastSampleForTilt = prev;

        const float blockRmsForTilt = std::sqrt (sumSq / static_cast<float> (juce::jmax (numSamples, 1)));

        // Near silence, dominantTone stays frozen.
        if (tiltSampleRate > 0.0f && blockRmsForTilt >= tiltSilenceFloor)
        {
            // For a pure tone: 2*sin(pi*f/fs).
            const float tiltRatio = std::sqrt (sumSqDiff / juce::jmax (sumSq, 1.0e-12f));
            const float sinArg = juce::jmin (tiltRatio * 0.5f, 1.0f);
            const float freqHz = (tiltSampleRate / juce::MathConstants<float>::pi)
                                   * std::asin (sinArg);

            const float norm = juce::jlimit (
                0.0f, 1.0f,
                std::log (juce::jmax (freqHz, tiltFreqMinHz) / tiltFreqMinHz)
                    / tiltLogRange);

            const float currentTone = dominantTone.load (std::memory_order_relaxed);
            dominantTone.store (currentTone + (norm - currentTone) * rmsSmoothingCoeff,
                                std::memory_order_relaxed);
        }
    }
}

} // namespace loom
