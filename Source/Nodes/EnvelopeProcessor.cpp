#include "EnvelopeProcessor.h"

#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

// Curve [-1, 1] to progress exponent.
// 0 is linear, +1 is 0.25, -1 is 4.
static float curveExponent (float curve) noexcept
{
    return std::pow (2.0f, -2.0f * juce::jlimit (-1.0f, 1.0f, curve));
}

// Fixed Sustain plateau share in the playhead layout.
// Duplicated in EnvelopeNode.tsx.
static constexpr double kSustainPlateauFraction = 0.15;

EnvelopeProcessor::EnvelopeProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses
{
}

void EnvelopeProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    stage = EnvelopeStage::Idle;
    stagePhase = 0.0;
    envelopeLevel = 0.0f;
    releaseStartLevel = 0.0f;
    notePeak = 1.0f;
    heldPitches.reset();
}

void EnvelopeProcessor::releaseResources() {}

void EnvelopeProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0 || currentSampleRate <= 0.0)
        return;

    // Host position is read for BPM only: MIDI gated.
    double bpm = 120.0;

    if (auto* playHead = getPlayHead())
    {
        if (const auto position = playHead->getPosition(); position.hasValue())
        {
            if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                bpm = *bpmOpt;
        }
    }

    // Copy of LfoProcessor.cpp's table.
    static constexpr double beatsPerDivision[10] =
    {
        0.125, 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0, 32.0, 64.0
    };
    // Matches DelayProcessor::NoteMod.
    static constexpr double noteModMultiplier[3] = { 1.0, 1.5, 2.0 / 3.0 };

    const bool synced = syncEnabled.load (std::memory_order_relaxed) != 0;

    // One stage's seconds. Floor 0 allows instant Attack.
    const auto resolveStageSeconds = [synced, bpm] (float ms, int division, int noteMod) -> double
    {
        if (! synced)
            return juce::jlimit (0.0, 5.0, (double) ms / 1000.0);

        const int div = juce::jlimit (0, 9, division);
        const int mod = juce::jlimit (0, 2, noteMod);
        const double beatSeconds = 60.0 / juce::jmax (1.0, bpm);
        return juce::jlimit (0.0, 5.0, beatsPerDivision[(size_t) div] * noteModMultiplier[(size_t) mod] * beatSeconds);
    };

    const double attackSec = resolveStageSeconds (attackMs.load (std::memory_order_relaxed),
                                                    attackDivision.load (std::memory_order_relaxed),
                                                    attackNoteMod.load (std::memory_order_relaxed));
    const double decaySec = resolveStageSeconds (decayMs.load (std::memory_order_relaxed),
                                                   decayDivision.load (std::memory_order_relaxed),
                                                   decayNoteMod.load (std::memory_order_relaxed));
    const double releaseSec = resolveStageSeconds (releaseMs.load (std::memory_order_relaxed),
                                                     releaseDivision.load (std::memory_order_relaxed),
                                                     releaseNoteMod.load (std::memory_order_relaxed));

    // A ~0s stage gets increment >= 1, finishing at once.
    const double attackInc = attackSec > 1.0e-9 ? 1.0 / (attackSec * currentSampleRate) : 2.0;
    const double decayInc = decaySec > 1.0e-9 ? 1.0 / (decaySec * currentSampleRate) : 2.0;
    const double releaseInc = releaseSec > 1.0e-9 ? 1.0 / (releaseSec * currentSampleRate) : 2.0;

    const float sustainLevelNow = juce::jlimit (0.0f, 1.0f, sustainLevel.load (std::memory_order_relaxed));
    const float velocityAmountNow = juce::jlimit (0.0f, 1.0f, velocityAmount.load (std::memory_order_relaxed));

    // Once per block.
    const float attackExponent = curveExponent (attackCurve.load (std::memory_order_relaxed));
    const float decayExponent = curveExponent (decayCurve.load (std::memory_order_relaxed));
    const float releaseExponent = curveExponent (releaseCurve.load (std::memory_order_relaxed));

    // Playhead breakpoints, mirroring adsrBreakpoints() in EnvelopeNode.tsx.
    const double totalADR = juce::jmax (1.0e-9, attackSec + decaySec + releaseSec);
    const double drawableFrac = 1.0 - kSustainPlateauFraction;
    const double visualAttackEnd = (attackSec / totalADR) * drawableFrac;
    const double visualDecayFrac = (decaySec / totalADR) * drawableFrac;
    const double visualDecayEnd = visualAttackEnd + visualDecayFrac;
    const double visualReleaseStart = visualDecayEnd + kSustainPlateauFraction;
    const double visualReleaseFrac = (releaseSec / totalADR) * drawableFrac;

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();

    // Publishes every sample, as LfoProcessor does.
    const int cellCapacity = outputCell != nullptr ? SourceValueBlock::maxSamples : 0;

    // DESIGN NOTE: snapshot before this block's MIDI.
    // Wiring flushes All Notes Off, possibly alongside a Note On.
    // Live heldPitches would let it kill the note.
    const bool anyHeldAtBlockStart = heldPitches.any();

    for (int i = 0; i < numSamples; ++i)
    {
        // Note On restarts Attack at its sample.
        // Release starts once no pitch is held.
        // All Notes Off acts as the last Note Off.
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            const auto msg = (*midiIt).getMessage();
            if (msg.isNoteOn())
            {
                heldPitches.set ((size_t) juce::jlimit (0, 127, msg.getNoteNumber()));
                notePeak = 1.0f - velocityAmountNow * (1.0f - msg.getFloatVelocity());
                stage = EnvelopeStage::Attack;
                stagePhase = 0.0;
            }
            else if (msg.isNoteOff())
            {
                heldPitches.reset ((size_t) juce::jlimit (0, 127, msg.getNoteNumber()));
                if (heldPitches.none() && stage != EnvelopeStage::Idle && stage != EnvelopeStage::Release)
                {
                    releaseStartLevel = envelopeLevel;
                    stage = EnvelopeStage::Release;
                    stagePhase = 0.0;
                }
            }
            else if (msg.isAllNotesOff())
            {
                heldPitches.reset();
                if (anyHeldAtBlockStart && stage != EnvelopeStage::Idle && stage != EnvelopeStage::Release)
                {
                    releaseStartLevel = envelopeLevel;
                    stage = EnvelopeStage::Release;
                    stagePhase = 0.0;
                }
            }
            ++midiIt;
        }

        // Unipolar [0, 1], progress raised to curveExponent.
        float value = 0.0f;

        switch (stage)
        {
            case EnvelopeStage::Idle:
                break;

            case EnvelopeStage::Attack:
                stagePhase += attackInc;
                if (stagePhase >= 1.0)
                {
                    stagePhase = 0.0;
                    stage = EnvelopeStage::Decay;
                    value = notePeak;
                }
                else
                {
                    value = notePeak * (float) std::pow (stagePhase, (double) attackExponent);
                }
                envelopeLevel = value;
                break;

            case EnvelopeStage::Decay:
                stagePhase += decayInc;
                if (stagePhase >= 1.0)
                {
                    stagePhase = 0.0;
                    stage = EnvelopeStage::Sustain;
                    value = notePeak * sustainLevelNow;
                }
                else
                {
                    value = notePeak
                            * (1.0f + (float) std::pow (stagePhase, (double) decayExponent) * (sustainLevelNow - 1.0f));
                }
                envelopeLevel = value;
                break;

            case EnvelopeStage::Sustain:
                // Tracks the live Sustain knob.
                value = notePeak * sustainLevelNow;
                envelopeLevel = value;
                break;

            case EnvelopeStage::Release:
                stagePhase += releaseInc;
                if (stagePhase >= 1.0)
                {
                    stagePhase = 0.0;
                    stage = EnvelopeStage::Idle;
                    value = 0.0f;
                }
                else
                {
                    value = releaseStartLevel * (1.0f - (float) std::pow (stagePhase, (double) releaseExponent));
                }
                envelopeLevel = value;
                break;
        }

        if (i < cellCapacity)
            outputCell->samples[(size_t) i] = value;
    }

    double visualPhase = 0.0;
    switch (stage)
    {
        case EnvelopeStage::Idle: visualPhase = 0.0; break;
        case EnvelopeStage::Attack: visualPhase = visualAttackEnd * juce::jlimit (0.0, 1.0, stagePhase); break;
        case EnvelopeStage::Decay:
            visualPhase = visualAttackEnd + visualDecayFrac * juce::jlimit (0.0, 1.0, stagePhase);
            break;
        case EnvelopeStage::Sustain: visualPhase = visualDecayEnd + kSustainPlateauFraction * 0.5; break;
        case EnvelopeStage::Release:
            visualPhase = visualReleaseStart + visualReleaseFrac * juce::jlimit (0.0, 1.0, stagePhase);
            break;
    }

    if (outputCell != nullptr)
        outputCell->numSamples = juce::jmin (numSamples, SourceValueBlock::maxSamples);
    currentPhase.store ((float) visualPhase, std::memory_order_relaxed);
}

void EnvelopeProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case syncEnabledParamId:     syncEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case attackMsParamId:        attackMs.store (juce::jlimit (0.0f, 5000.0f, value)); break;
        case attackDivisionParamId:  attackDivision.store (juce::jlimit (0, 9, (int) std::round (value))); break;
        case attackNoteModParamId:   attackNoteMod.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case decayMsParamId:         decayMs.store (juce::jlimit (1.0f, 5000.0f, value)); break;
        case decayDivisionParamId:   decayDivision.store (juce::jlimit (0, 9, (int) std::round (value))); break;
        case decayNoteModParamId:    decayNoteMod.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case sustainLevelParamId:    sustainLevel.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case releaseMsParamId:       releaseMs.store (juce::jlimit (1.0f, 5000.0f, value)); break;
        case releaseDivisionParamId: releaseDivision.store (juce::jlimit (0, 9, (int) std::round (value))); break;
        case releaseNoteModParamId:  releaseNoteMod.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case attackCurveParamId:     attackCurve.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case decayCurveParamId:      decayCurve.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case releaseCurveParamId:    releaseCurve.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case velocityParamId:        velocityAmount.store (juce::jlimit (0.0f, 1.0f, value)); break;
        default: break;
    }
}

} // namespace loom
