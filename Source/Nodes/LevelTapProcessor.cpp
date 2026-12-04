#include "LevelTapProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
    // Time-to-effectively-silent for the release ballistics below (audio and
    // MIDI use the same shape, MIDI just decays a touch faster so a note
    // hit reads as a flash rather than a sustained level).
    constexpr float audioReleaseSeconds = 0.3f;
    constexpr float midiReleaseSeconds = 0.25f;
    // Same ~300ms integration time real VU/RMS meters use — see rmsLevel's
    // own doc comment in the header for why this is a symmetric smoothing
    // constant rather than a one-directional release like the two above.
    constexpr float rmsSmoothingSeconds = 0.3f;

    // The per-sample exponent whose accumulation over `seconds` reaches
    // ~0.1% of the starting level - wall-clock time, not sample or block
    // count. processBlock turns this into a real per-block multiplier via
    // std::exp(exponent * numSamples), so the block length it is evaluated
    // against no longer has to match the one prepareToPlay saw. Same
    // "wall-clock, not block count" reasoning SandboxedPluginNode's own
    // spin-wait budget already uses elsewhere in this codebase.
    float decayExponentFor (double sampleRate, float seconds)
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return -1.0e30f;   // std::exp of this underflows to 0 -> instant decay, matching the old sampleRate<=0 guard

        return static_cast<float> (std::log (0.001) / (static_cast<double> (seconds) * sampleRate));
    }

    // Spectral-tilt (brightness) dominant-frequency estimator - see
    // LevelTapProcessor.h's getDominantTone() and the fluid-dye design doc.
    // Below tiltSilenceFloor block RMS the estimate is frozen rather than
    // updated: the ratio math is meaningless at the noise floor and the dye
    // is gated invisible there anyway.
    constexpr float tiltSilenceFloor = 1.0e-4f;   // ~-80 dBFS
    constexpr float tiltFreqMinHz = 60.0f;
    constexpr float tiltFreqMaxHz = 12000.0f;

    // The denominator of the tilt-to-[0,1] log mapping never changes, so it
    // is evaluated once at load instead of once per non-silent block. Same
    // expression as before, so the value is bit-identical.
    const float tiltLogRange = std::log (tiltFreqMaxHz / tiltFreqMinHz);
}

LevelTapProcessor::LevelTapProcessor (Mode modeIn, int numChannels, bool truePeakEnabledIn)
    : AudioProcessor (busesFor (modeIn, numChannels)), mode (modeIn), truePeakEnabled (truePeakEnabledIn)
{
    if (mode == Mode::Audio)
        truePeakDetector.emplace (numChannels);
    else
        heldNotes = std::make_shared<MidiHeldNotes>();
}

void LevelTapProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    // samplesPerBlock no longer feeds the ballistics - processBlock resolves
    // each block's own multiplier from these per-sample exponents. Kept in
    // the signature because it is part of the AudioProcessor override.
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
    // clipCount is deliberately NOT reset here - see its own getter comment;
    // it survives a device reconfigure the same way a session-long counter
    // should.

    if (truePeakDetector.has_value())
        truePeakDetector->prepare (sampleRate, samplesPerBlock);
}

void LevelTapProcessor::releaseResources() {}

void LevelTapProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    // Never transforms the signal - buffer/midi pass through completely
    // unchanged, exactly like FeedbackDelayTapProcessor's own precedent for
    // an observation-only graph node.
    const float current = level.load (std::memory_order_relaxed);

    // Resolve this block's real ballistics from the cached per-sample
    // exponents - see prepareToPlay. numSamples here is whatever this call
    // was handed: a full device buffer, a sub-block, or the remainder.
    // The two std::exp calls depend only on the block length, which is
    // constant block after block, so they are recomputed only when it
    // changes. Same inputs, same function: bit-identical coefficients.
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
        // heldNotes records every note and pedal passing through, for the
        // MidiReleaseProcessor GraphModel adds when this edge goes.
        //
        // DESIGN NOTE, MIDI routing pass: a new MIDI edge used to send its
        // receiver an All Notes Off (CC 123, channel 1) on its first block.
        // That was the splice fix from before exact teardown releases
        // existed. It cut every channel 1 note other cables held at the
        // same receiver, reached MIDI Recorder takes and hardware MIDI
        // Output, and fired again on every rewire (plugin reload, freeze,
        // renumbering). The torn-down edge's own release now covers the
        // splice exactly, so the connect-time flush is gone.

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

    // One magnitude and one RMS read per channel, shared by the worst-channel
    // figures (level/rmsLevel) and the L/R figures below. These used to be
    // computed twice each (an all-channel getMagnitude plus a per-channel
    // one, and a worst-channel RMS loop plus a second RMS read for channels
    // 0/1); the values are the same, so the results are bit-identical. A
    // silent or cleared buffer makes both reads return early inside JUCE.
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

        // A NaN or Inf sample (a plugin blowing up) makes the RMS non-finite.
        // Skip the whole block: the EMAs below and the true-peak filter
        // would otherwise hold NaN for the rest of the session.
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

    // >= , not > : a sustained, exactly-unchanging peak (e.g. a held
    // constant-level tone) must hold, not oscillate. With a strict >, a
    // block whose peak merely equals (not exceeds) `current` fell into the
    // decay branch, decayed by one step, then jumped straight back up next
    // block since the still-constant peak was now once again > the just-
    // decayed current — an every-other-block flicker between the true peak
    // and one decay step below it, forever, on any perfectly sustained
    // level. NodeProcessorTests.cpp/GraphModelTests.cpp's constant-source
    // tests would catch a regression here.
    level.store (peak >= current ? peak : current * decayCoeff, std::memory_order_relaxed);

    const auto currentRms = rmsLevel.load (std::memory_order_relaxed);
    rmsLevel.store (currentRms + (blockRms - currentRms) * rmsSmoothingCoeff, std::memory_order_relaxed);

    // Same EMA as blockRms above, applied per-channel instead of collapsed
    // to a single worst-channel figure - see this class's own doc comment.
    const auto currentRmsLeft = rmsLeft.load (std::memory_order_relaxed);
    rmsLeft.store (currentRmsLeft + (leftRmsBlock - currentRmsLeft) * rmsSmoothingCoeff, std::memory_order_relaxed);

    const auto currentRmsRight = rmsRight.load (std::memory_order_relaxed);
    rmsRight.store (currentRmsRight + (rightRmsBlock - currentRmsRight) * rmsSmoothingCoeff, std::memory_order_relaxed);

    // Same ">=, not >" hold-then-decay shape `level` uses just above - see
    // that field's own comment for why a sustained constant peak must hold
    // rather than flicker every other block.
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

    // Spectral-tilt dominant-frequency estimate (channel 0 only) - a
    // brightness measure, not a literal peak pick. ~3 ops/sample, no FFT,
    // no allocation. See LevelTapProcessor.h's getDominantTone().
    if (numChannels > 0 && leftPeakBlock == 0.0f)
    {
        // Channel 0 is all zeros: the loop below would leave sumSq at 0, so
        // blockRmsForTilt stays under tiltSilenceFloor and dominantTone is
        // not touched. The only effect left is the seam sample, which is 0.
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

        // Silence guard: hold dominantTone frozen at its last value when the
        // edge is near-silent (and before prepareToPlay has run at all).
        if (tiltSampleRate > 0.0f && blockRmsForTilt >= tiltSilenceFloor)
        {
            // For a pure tone at f/fs this ratio equals 2*sin(pi*f/fs).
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
