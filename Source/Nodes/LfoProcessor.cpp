#include "LfoProcessor.h"

#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

LfoProcessor::LfoProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - see this class's header comment
{
}

void LfoProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    phase = 0.0;
    phaseLockedToTransport = false;
    syncRelock.reset();
    relockDeclick.prepare (currentSampleRate);
}

void LfoProcessor::releaseResources() {}

void LfoProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0 || currentSampleRate <= 0.0)
        return;

    // Falls back to 120 BPM / unconditional free-running with no host
    // position rather than staying silent - see this class's header DESIGN
    // NOTE. A real host position additionally drives the stop-resets/
    // placed-nodes-start-in-phase behaviour that same DESIGN NOTE describes.
    double bpm = 120.0;
    bool havePosition = false;
    bool isPlayingNow = true;
    bool jumped = false;
    double ppqPosition = 0.0;
    double timeInSeconds = 0.0;

    if (auto* playHead = getPlayHead())
    {
        if (const auto position = playHead->getPosition(); position.hasValue())
        {
            if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                bpm = *bpmOpt;

            const auto ppqOpt = position->getPpqPosition();
            const auto timeOpt = position->getTimeInSeconds();
            if (ppqOpt.hasValue() && timeOpt.hasValue())
            {
                havePosition = true;
                isPlayingNow = position->getIsPlaying();
                jumped = jumpDetector.update (position, numSamples);
                ppqPosition = *ppqOpt;
                timeInSeconds = *timeOpt;
            }
        }
    }

    const bool synced = syncEnabled.load (std::memory_order_relaxed) != 0;
    double hz;
    double lengthBeats = 1.0;

    if (synced)
    {
        lengthBeats = juce::jmax (0.0625, (double) syncLengthBeats.load (std::memory_order_relaxed));
        hz = (bpm / 60.0) / lengthBeats;
    }
    else
    {
        hz = rateHz.load (std::memory_order_relaxed);
    }

    hz = juce::jlimit (0.001, 100.0, hz);
    const double increment = hz / currentSampleRate;

    const auto wave = static_cast<Waveform> (juce::jlimit (0, 3, waveform.load (std::memory_order_relaxed)));
    const double phaseOffsetNow = (double) phaseOffset.load (std::memory_order_relaxed);
    // Output-stage transform, sampled once per block like everything above -
    // see this class's "output amount/offset" DESIGN NOTE.
    const float amountNow = amount.load (std::memory_order_relaxed);
    const float offsetNow = offset.load (std::memory_order_relaxed);

    // See this class's "tempo sync" DESIGN NOTE: stopped pins phase to 0
    // (mirroring TransportState::stop()'s own reset-to-zero, not just
    // freeze); the first block back from Stop, or the first block for a
    // freshly-placed node, locks phase onto the transport's own absolute
    // position instead of this processor's own construction moment.
    const bool transportStopped = havePosition && ! isPlayingNow;

    // A user edit of the synced Rate or Sync re-locks onto the grid like a
    // jump, with a short crossfade. See SyncRelock.h.
    const bool rateEdited = syncRelock.update (synced, lengthBeats);
    const bool relockForEdit = rateEdited && havePosition && ! transportStopped && phaseLockedToTransport && ! jumped;

    if (transportStopped)
    {
        phase = 0.0;
        phaseLockedToTransport = false;
    }
    // DESIGN NOTE, arrangement panel held-state audit: phase integrates
    // per sample once locked, so after a seek or loop wrap it kept running
    // from where it was instead of matching the new position. A jump now
    // re-locks onto the transport exactly like the first block after Play.
    else if (havePosition && (! phaseLockedToTransport || jumped || relockForEdit))
    {
        const double basePhase = synced ? (ppqPosition / lengthBeats)
                                         : (timeInSeconds * hz);
        phase = basePhase - std::floor (basePhase);
        phaseLockedToTransport = true;
        if (relockForEdit)
            relockDeclick.trigger();
    }

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();

    // Phase integrates every sample regardless of block size, for accurate
    // low-frequency waveform shape - and, as of the per-sample modulation
    // work, every sample's value is now actually published too (see the
    // cellCapacity-guarded store inside the loop below), not just the
    // block's final one - see ModulationRouter::SourceValueBlock's own
    // comment for why a fast LFO needs its real per-sample shape, not a
    // single collapsed scalar.
    const int cellCapacity = outputCell != nullptr ? SourceValueBlock::maxSamples : 0;

    // effectivePhase (raw `phase` plus the Phase param's constant offset,
    // wrapped) is what every waveform formula below actually reads, and
    // what's published at the end of the block - see this class's "phase
    // offset" DESIGN NOTE. Declared outside the loop so the last sample's
    // value survives to the publish step after it.
    double effectivePhase = 0.0;

    for (int i = 0; i < numSamples; ++i)
    {
        // Sample-accurate retrigger: reset phase right at a Note On's own
        // offset within the block rather than batching every event to
        // sample 0 - same reason SamplerProcessor::processBlock's identical
        // merge loop gives.
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            if ((*midiIt).getMessage().isNoteOn())
                phase = 0.0;
            ++midiIt;
        }

        // Frozen at 0 while genuinely stopped (transportStopped) - see this
        // class's "tempo sync" DESIGN NOTE - rather than continuing to
        // integrate underneath a position the transport itself isn't
        // advancing either.
        if (! transportStopped)
        {
            phase += increment;
            if (phase >= 1.0)
                phase -= std::floor (phase);
        }

        effectivePhase = phase + phaseOffsetNow;
        effectivePhase -= std::floor (effectivePhase);

        float value;
        switch (wave)
        {
            case Waveform::Triangle:
                value = effectivePhase < 0.25 ? (float) (4.0 * effectivePhase)
                      : effectivePhase < 0.75 ? (float) (2.0 - 4.0 * effectivePhase)
                                               : (float) (4.0 * effectivePhase - 4.0);
                break;

            case Waveform::Square:
                value = effectivePhase < 0.5 ? 1.0f : -1.0f;
                break;

            case Waveform::Saw:
                value = (float) (2.0 * effectivePhase - 1.0);
                break;

            case Waveform::Sine:
            default:
                value = (float) std::sin (2.0 * juce::MathConstants<double>::pi * effectivePhase);
                break;
        }

        // Output-stage attenuverter + DC bias, clamped back into the Mod Out
        // port's declared bipolar range - see the "output amount/offset"
        // DESIGN NOTE.
        value = relockDeclick.process (juce::jlimit (-1.0f, 1.0f, value * amountNow + offsetNow));

        if (i < cellCapacity)
            outputCell->samples[(size_t) i] = value;
    }

    if (outputCell != nullptr)
        outputCell->numSamples = juce::jmin (numSamples, SourceValueBlock::maxSamples);
    // Published as raw phase, NOT effectivePhase - see this class's "phase
    // offset" DESIGN NOTE. currentPhase is the visualizer's playhead
    // position, meant to keep tracking the LFO's underlying running cycle
    // regardless of Phase - it's the drawn WAVEFORM that translates to show
    // the offset, not this readout.
    currentPhase.store ((float) phase, std::memory_order_relaxed);
}

void LfoProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == syncDivisionParamId)
        syncRelock.setRateModulated (mode);
}

void LfoProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case rateHzParamId:       rateHz.store (juce::jlimit (0.01f, 20.0f, value)); break;
        case waveformParamId:     waveform.store (juce::jlimit (0, 3, (int) std::round (value))); break;
        case syncEnabledParamId:  syncEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case syncDivisionParamId: syncLengthBeats.store (juce::jmax (0.0625f, value)); break;
        case phaseOffsetParamId:  phaseOffset.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case amountParamId:       amount.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case offsetParamId:       offset.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        default: break;
    }
}

} // namespace loom
