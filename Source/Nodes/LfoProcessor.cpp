#include "LfoProcessor.h"
#include "ModRateLimits.h"

#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

LfoProcessor::LfoProcessor()
    : NodeProcessorBase (BusesProperties())   // no audio buses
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

    // No host position: free-run at 120 BPM.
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
    // Output stage, sampled once per block.
    const float amountNow = amount.load (std::memory_order_relaxed);
    const float offsetNow = offset.load (std::memory_order_relaxed);

    // Stopped pins phase to 0. Play locks onto the transport.
    const bool transportStopped = havePosition && ! isPlayingNow;

    // Rate or Sync edits re-lock, see SyncRelock.h.
    const bool rateEdited = syncRelock.update (synced, lengthBeats);
    const bool relockForEdit = rateEdited && havePosition && ! transportStopped && phaseLockedToTransport && ! jumped;

    if (transportStopped)
    {
        phase = 0.0;
        phaseLockedToTransport = false;
    }
    // DESIGN NOTE: a jump re-locks like Play.
    // Integrated phase would otherwise run on.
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

    // Every sample's value is published, see SourceValueBlock.
    const int cellCapacity = outputCell != nullptr ? SourceValueBlock::maxSamples : 0;

    // effectivePhase adds the Phase offset.
    double effectivePhase = 0.0;

    for (int i = 0; i < numSamples; ++i)
    {
        // Sample-accurate retrigger.
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            if ((*midiIt).getMessage().isNoteOn())
                phase = 0.0;
            ++midiIt;
        }

        // Frozen at 0 while stopped.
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

        // Amount and Offset, clamped to [-1, 1].
        value = relockDeclick.process (juce::jlimit (-1.0f, 1.0f, value * amountNow + offsetNow));

        if (i < cellCapacity)
            outputCell->samples[(size_t) i] = value;
    }

    if (outputCell != nullptr)
        outputCell->numSamples = juce::jmin (numSamples, SourceValueBlock::maxSamples);
    // Raw phase, so the playhead ignores Phase.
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
        case rateHzParamId:       rateHz.store (juce::jlimit (minModRateHz, 20.0f, value)); break;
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
