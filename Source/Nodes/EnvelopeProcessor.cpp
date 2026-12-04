#include "EnvelopeProcessor.h"

#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

// Maps a Curve param, [-1, 1], to the exponent a stage's linear progress
// fraction is raised to before use (see EnvelopeProcessor.h's "per-stage
// curve shape" DESIGN NOTE). 0 -> exponent 1 (unchanged linear ramp);
// +1 -> 0.25 (fast rise/fall that eases into the target); -1 -> 4 (slow
// start, sudden finish). Smooth/continuous in curve, no piecewise branch,
// same "pow-based knob shaping" idiom the rest of this codebase already
// uses for logarithmic-aware scaling.
static float curveExponent (float curve) noexcept
{
    return std::pow (2.0f, -2.0f * juce::jlimit (-1.0f, 1.0f, curve));
}

// Fixed share of the UI playhead's [0, 1] visual layout reserved for the
// Sustain plateau - Sustain has no real duration to derive a fraction from
// (it holds for as long as a note is held), so the visualizer draws it as a
// fixed-width flat segment between Decay and Release, same convention most
// synth-plugin ADSR displays use. Identical constant duplicated in
// ui/src/nodes/EnvelopeNode.tsx's own adsrBreakpoints() - see this class's
// header "held-note counting and phase readout" DESIGN NOTE, same
// duplicated-table precedent beatsPerDivision already sets in
// processBlock() below.
static constexpr double kSustainPlateauFraction = 0.15;

EnvelopeProcessor::EnvelopeProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - see LfoProcessor.cpp's identical constructor
{
}

void EnvelopeProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    stage = EnvelopeStage::Idle;
    stagePhase = 0.0;
    envelopeLevel = 0.0f;
    releaseStartLevel = 0.0f;
    heldPitches.reset();
}

void EnvelopeProcessor::releaseResources() {}

void EnvelopeProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0 || currentSampleRate <= 0.0)
        return;

    // Unlike LfoProcessor.cpp, the host position is read ONLY for Sync
    // mode's BPM - never for play/stop state or absolute position. This
    // node no longer free-runs or phase-locks onto the transport at all;
    // starting, holding, and stopping the shape is entirely MIDI-gated -
    // see this class's header "why gated rather than free-running" DESIGN
    // NOTE. Falls back to 120 BPM with no host position, same default every
    // other Control source here uses.
    double bpm = 120.0;

    if (auto* playHead = getPlayHead())
    {
        if (const auto position = playHead->getPosition(); position.hasValue())
        {
            if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                bpm = *bpmOpt;
        }
    }

    // Identical table to LfoProcessor.cpp's own beatsPerDivision - see that
    // file's comment for why this exact order/values. Kept as a separate
    // copy rather than a shared constant since the processors have no
    // other coupling and this table is small/stable.
    static constexpr double beatsPerDivision[10] =
    {
        0.125, 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0, 32.0, 64.0
    };
    // Matches DelayProcessor::NoteMod's own multiplier table exactly
    // (Straight/Dotted/Triplet).
    static constexpr double noteModMultiplier[3] = { 1.0, 1.5, 2.0 / 3.0 };

    const bool synced = syncEnabled.load (std::memory_order_relaxed) != 0;

    // Resolves one stage's own duration in seconds - Free mode reads its
    // literal ms value, Sync mode resolves its own division+mod against the
    // current BPM, exactly DelayProcessor::resolveDelayMs's sync/free split,
    // just returning seconds rather than a clamped absolute-ms delay time.
    // Each of Attack/Decay/Release calls this independently - see this
    // class's header "stage timing" DESIGN NOTE for why there is no longer
    // a single shared period the three are carved out of.
    // Floor dropped from 0.001s (1ms) to 0.0s so Attack can genuinely reach
    // instant-on (its own param range now allows ms == 0 - see
    // EnvelopeProcessor.h's "per-stage curve shape and a 0ms Attack" DESIGN
    // NOTE). Decay/Release's own ms range still bottoms out at 1ms and Sync
    // mode's division/mod table can never resolve to 0 either, so this is a
    // no-op for every other caller of this lambda.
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

    // Per-stage progress increments - each stage now resolves its own
    // independent duration (see this class's header "stage timing" DESIGN
    // NOTE), rather than a shared fraction of one overall period. A
    // near-zero stage (Attack's own floor was opened to 0, see the header's
    // "per-stage curve shape and a 0ms Attack" DESIGN NOTE) gets a >=1.0
    // increment so it overflows its own [0, 1] progress on the very first
    // sample rather than dividing by ~0.
    const double attackInc = attackSec > 1.0e-9 ? 1.0 / (attackSec * currentSampleRate) : 2.0;
    const double decayInc = decaySec > 1.0e-9 ? 1.0 / (decaySec * currentSampleRate) : 2.0;
    const double releaseInc = releaseSec > 1.0e-9 ? 1.0 / (releaseSec * currentSampleRate) : 2.0;

    const float sustainLevelNow = juce::jlimit (0.0f, 1.0f, sustainLevel.load (std::memory_order_relaxed));

    // Per-stage curve shape - see EnvelopeProcessor.h's "per-stage curve
    // shape" DESIGN NOTE and curveExponent()'s own comment above. Resolved
    // once per block, not per sample, same rationale as the increments
    // above.
    const float attackExponent = curveExponent (attackCurve.load (std::memory_order_relaxed));
    const float decayExponent = curveExponent (decayCurve.load (std::memory_order_relaxed));
    const float releaseExponent = curveExponent (releaseCurve.load (std::memory_order_relaxed));

    // Visual-layout breakpoints for the UI playhead - mirrors
    // EnvelopeNode.tsx's own adsrBreakpoints() exactly, including the
    // fixed-width Sustain plateau (kSustainPlateauFraction is an identical
    // constant duplicated in both files, same "identical table" precedent
    // beatsPerDivision above already sets). Needed because the playhead is
    // a single [0, 1] fraction of the drawn curve, and Sustain has no real
    // duration of its own to derive a fraction from - see this class's
    // header "held-note counting and phase readout" DESIGN NOTE.
    const double totalADR = juce::jmax (1.0e-9, attackSec + decaySec + releaseSec);
    const double drawableFrac = 1.0 - kSustainPlateauFraction;
    const double visualAttackEnd = (attackSec / totalADR) * drawableFrac;
    const double visualDecayFrac = (decaySec / totalADR) * drawableFrac;
    const double visualDecayEnd = visualAttackEnd + visualDecayFrac;
    const double visualReleaseStart = visualDecayEnd + kSustainPlateauFraction;
    const double visualReleaseFrac = (releaseSec / totalADR) * drawableFrac;

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();

    // Every sample's value is published, not just the block's final one -
    // see LfoProcessor.cpp's identical comment/rationale.
    const int cellCapacity = outputCell != nullptr ? SourceValueBlock::maxSamples : 0;

    // Snapshot, before this block's own MIDI is processed, of whether
    // anything was genuinely held already - see this class's header
    // "held-pitch tracking" DESIGN NOTE. GraphModel::wireLiveConnection
    // unconditionally flushes a real MIDI All Notes Off through a MIDI
    // edge's tap the instant it's wired, even a brand new one with nothing
    // sounding yet - deliberately meant to be a no-op then
    // (LevelTapProcessor.cpp's own comment: "harmless... CC 123 is a no-op
    // for a receiver with nothing held"). That flush and a genuine Note On
    // for the same freshly-wired connection can land in the SAME block; by
    // the time the flush is examined below, a Note On processed earlier in
    // this same loop would already have set heldPitches, making the flush
    // wrongly look like "something IS held" and killing the note that just
    // started. Gating All Notes Off on this snapshot instead of the live,
    // same-block-mutating heldPitches keeps a genuine stuck-note cleanup
    // (the note was held from an EARLIER block) working exactly as
    // intended, while a same-block coincidence is correctly a no-op.
    const bool anyHeldAtBlockStart = heldPitches.any();

    for (int i = 0; i < numSamples; ++i)
    {
        // Sample-accurate gate handling, identical merge-loop shape to
        // LfoProcessor::processBlock's own. A Note On always (re)starts the
        // shape from Attack at its own sample offset, whatever the current
        // stage - matches SamplerProcessor::handleNoteOn's own "retrigger
        // resets envelopeLevel to 0" contract. A Note Off only matters once
        // the LAST held pitch lifts (heldPitches empty) - see this class's
        // header "held-pitch tracking" DESIGN NOTE for why a set, keyed by
        // pitch, rather than a plain count. All Notes Off is treated the
        // same as the last Note Off - an emergency stop, not per-note
        // phrasing, matching SamplerProcessor::processBlock's own
        // isAllNotesOff handling.
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            const auto msg = (*midiIt).getMessage();
            if (msg.isNoteOn())
            {
                heldPitches.set ((size_t) juce::jlimit (0, 127, msg.getNoteNumber()));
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

        // Native [0, 1] envelope shape - see this class's header "output
        // range" DESIGN NOTE for why this is published as-is, with no
        // bipolar remap, unlike Lfo/NoiseModulator/Macro. Each stage's own
        // linear progress fraction (0 at the stage's start, 1 at its end)
        // is raised to that stage's own curveExponent before use - see this
        // class's "per-stage curve shape" header DESIGN NOTE. An exponent
        // of exactly 1 (Curve == 0) reduces this back to plain linear.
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
                    value = 1.0f;
                }
                else
                {
                    value = (float) std::pow (stagePhase, (double) attackExponent);
                }
                envelopeLevel = value;
                break;

            case EnvelopeStage::Decay:
                stagePhase += decayInc;
                if (stagePhase >= 1.0)
                {
                    stagePhase = 0.0;
                    stage = EnvelopeStage::Sustain;
                    value = sustainLevelNow;
                }
                else
                {
                    value = 1.0f + (float) std::pow (stagePhase, (double) decayExponent) * (sustainLevelNow - 1.0f);
                }
                envelopeLevel = value;
                break;

            case EnvelopeStage::Sustain:
                // A level, not a ramp - tracks the live Sustain knob
                // directly, same as SamplerProcessor::EnvelopePhase::Sustain.
                value = sustainLevelNow;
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
        default: break;
    }
}

} // namespace loom
