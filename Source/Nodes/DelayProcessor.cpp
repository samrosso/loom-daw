#include "DelayProcessor.h"
#include "NonFiniteGuard.h"

#include <cmath>

namespace
{
// Matches LfoProcessor.cpp's own beatsPerDivision table exactly (values and
// order) - see DelayProcessor.h's own "Sync divisions" DESIGN NOTE for why
// this is duplicated rather than shared (no header currently exposes it).
constexpr float beatsPerDivision[10] =
{
    0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f
    // 1/32   1/16   1/8  1/4  1/2  1/1  2/1  4/1   8/1    16/1
};

constexpr float noteModMultiplier[3] = { 1.0f, 1.5f, 2.0f / 3.0f };   // Straight, Dotted, Triplet

// Smoothing time for a delay-time change - see DelayProcessor.h's own header
// comment for why this must ramp rather than jump (DelayLine::setDelay's own
// doc warning) and why the resulting glide is a deliberate, Repitch-style
// scope decision rather than an accident.
constexpr double delayTimeRampSeconds = 0.05;
}

namespace loom
{

DelayProcessor::DelayProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void DelayProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;

    // A little headroom over the [1, maxDelayMs] range every resolved delay
    // time is clamped to (see resolveDelayMs) - never actually asked for by
    // setDelay, purely a safety margin against float rounding right at the
    // top of the range.
    const auto maxSamples = (int) std::ceil ((maxDelayMs + 10.0f) * 0.001f * (float) sampleRate);

    for (auto& line : delayLine)
    {
        // Each instance holds exactly one channel's own buffer/read-write
        // position (see this class's header comment for why L/R can't share
        // one DelayLine the way ReverbProcessor's pre-delay does) - prepared
        // with numChannels=1, always addressed as channel 0 below.
        line.setMaximumDelayInSamples (maxSamples);
        line.prepare ({ sampleRate, (juce::uint32) samplesPerBlock, 1 });
        line.reset();
    }

    // One band-pass coefficient set shared by both channels, built here at
    // its final order so processBlock only ever overwrites it in place
    // (Coefficients::make* allocates, and a filter whose order changes
    // reallocates its state on the next sample - neither on the audio
    // thread).
    juce::dsp::IIR::Coefficients<float>::Ptr coeffs = new juce::dsp::IIR::Coefficients<float> (
        juce::dsp::IIR::ArrayCoefficients<float>::makeBandPass (sampleRate, (float) juce::jmin (2000.0, sampleRate * 0.45), 1.0f));
    for (auto& f : feedbackFilter)
    {
        f.coefficients = coeffs;
        f.prepare ({ sampleRate, (juce::uint32) samplesPerBlock, 1 });
        f.reset();
    }

    appliedFilterFreqHz = -1.0f;   // force a (re-)apply on the first block
    appliedFilterWidth = -1.0f;
    filterWasOn = false;

    for (auto& s : delayTimeSamples)
        s.reset (sampleRate, delayTimeRampSeconds);

    // Seeds both smoothed targets from a real pushParameters() resolution
    // (rather than a rough guess) so the very first block doesn't glide in
    // from an arbitrary starting point - getPlayHead() may not be attached
    // yet at this point, but resolveDelayMs's own 120bpm fallback (same
    // fallback LfoProcessor/PianoRollProcessor already use) covers that.
    pushParameters();
    delayTimeSamples[0].setCurrentAndTargetValue (delayTimeSamples[0].getTargetValue());
    delayTimeSamples[1].setCurrentAndTargetValue (delayTimeSamples[1].getTargetValue());
}

void DelayProcessor::releaseResources() {}

float DelayProcessor::resolveDelayMs (bool synced, float freeMs, int division, int noteMod, float offsetMs, double bpm) noexcept
{
    float baseMs;
    if (synced)
    {
        const auto div = juce::jlimit (0, 9, division);
        const auto mod = juce::jlimit (0, 2, noteMod);
        const auto beats = beatsPerDivision[(size_t) div] * noteModMultiplier[(size_t) mod];
        baseMs = (float) (beats * (60000.0 / juce::jmax (1.0, bpm)));
    }
    else
    {
        baseMs = freeMs;
    }

    return juce::jlimit (1.0f, maxDelayMs, baseMs + offsetMs);
}

void DelayProcessor::pushParameters()
{
    // Falls back to 120 BPM with no host position - same fallback
    // LfoProcessor/PianoRollProcessor already use for a control source with
    // no listener yet.
    double bpm = 120.0;
    if (auto* playHead = getPlayHead())
    {
        if (const auto position = playHead->getPosition(); position.hasValue())
            if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                bpm = *bpmOpt;
    }

    const bool synced = syncEnabled.load (std::memory_order_relaxed) != 0;
    const bool linked = linkEnabled.load (std::memory_order_relaxed) != 0;

    const auto leftMs = resolveDelayMs (synced, leftTimeMs.load (std::memory_order_relaxed),
                                         leftDivision.load (std::memory_order_relaxed),
                                         leftNoteMod.load (std::memory_order_relaxed),
                                         leftOffsetMs.load (std::memory_order_relaxed), bpm);

    // Link: Right's own Time/Division/Mod/Offset params are ignored entirely
    // (the frontend hides their row) - Right's resolved time is always
    // exactly Left's.
    const auto rightMs = linked ? leftMs
                                 : resolveDelayMs (synced, rightTimeMs.load (std::memory_order_relaxed),
                                                    rightDivision.load (std::memory_order_relaxed),
                                                    rightNoteMod.load (std::memory_order_relaxed),
                                                    rightOffsetMs.load (std::memory_order_relaxed), bpm);

    delayTimeSamples[0].setTargetValue ((float) (leftMs * 0.001 * currentSampleRate));
    delayTimeSamples[1].setTargetValue ((float) (rightMs * 0.001 * currentSampleRate));

    const auto freq = filterFreqHz.load (std::memory_order_relaxed);
    const auto width = filterWidth.load (std::memory_order_relaxed);
    if (freq != appliedFilterFreqHz || width != appliedFilterWidth)
    {
        // In place, no allocation: both filters share this object (see
        // prepareToPlay). 20 kHz is past Nyquist below 40 kHz rates.
        const auto safeFreq = juce::jmin (freq, (float) (currentSampleRate * 0.45));
        *feedbackFilter[0].coefficients = juce::dsp::IIR::ArrayCoefficients<float>::makeBandPass (currentSampleRate, safeFreq, width);

        appliedFilterFreqHz = freq;
        appliedFilterWidth = width;
    }
}

void DelayProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    pushParameters();

    // BusesProperties fixes this node to a stereo in/out bus - see the
    // constructor - so both write pointers are always valid.
    auto* left = buffer.getWritePointer (0);
    auto* right = buffer.getWritePointer (1);
    const auto numSamples = buffer.getNumSamples();

    const auto fb = juce::jlimit (0.0f, 0.95f, feedback.load (std::memory_order_relaxed) * 0.01f);
    const bool pingPong = pingPongEnabled.load (std::memory_order_relaxed) != 0;
    const bool filterOn = filterOnEnabled.load (std::memory_order_relaxed) != 0;
    const bool frozen = freezeEnabled.load (std::memory_order_relaxed) != 0;
    const auto wet = juce::jlimit (0.0f, 1.0f, dryWet.load (std::memory_order_relaxed));

    // The filter only runs while on, so its state is from whenever it was
    // last switched off. Start clean instead of replaying that.
    if (filterOn && ! filterWasOn)
        for (auto& f : feedbackFilter)
            f.reset();
    filterWasOn = filterOn;

    for (int i = 0; i < numSamples; ++i)
    {
        const auto dryL = left[i];
        const auto dryR = right[i];

        // Ramped read position, not a hard jump - see this class's header
        // comment. Each delayLine[] entry is its own single-channel
        // instance, always addressed as channel 0 (see prepareToPlay).
        delayLine[0].setDelay (delayTimeSamples[0].getNextValue());
        delayLine[1].setDelay (delayTimeSamples[1].getNextValue());

        const auto readL = delayLine[0].popSample (0);
        const auto readR = delayLine[1].popSample (0);

        const auto fbSigL = filterOn ? feedbackFilter[0].processSample (readL) : readL;
        const auto fbSigR = filterOn ? feedbackFilter[1].processSample (readR) : readR;

        float writeL, writeR;
        if (frozen)
        {
            // "Endlessly cycle the audio in the device's buffer" - each
            // channel loops its own (optionally filtered) read back into
            // itself undamped, no new input mixed in at all. See this
            // class's header DESIGN NOTE.
            writeL = fbSigL;
            writeR = fbSigR;
        }
        else if (pingPong)
        {
            // Standard ping-pong topology - input enters the Left line
            // only; each line's feedback crosses into the *other* line, so
            // the audible bounce genuinely alternates L/R/L/R. See this
            // class's header DESIGN NOTE.
            const auto monoIn = 0.5f * (dryL + dryR);
            writeL = monoIn + fb * fbSigR;
            writeR = fb * fbSigL;
        }
        else
        {
            writeL = dryL + fb * fbSigL;
            writeR = dryR + fb * fbSigR;
        }

        delayLine[0].pushSample (0, writeL);
        delayLine[1].pushSample (0, writeR);

        left[i]  = dryL * (1.0f - wet) + readL * wet;
        right[i] = dryR * (1.0f - wet) + readR * wet;
    }

    // See NonFiniteGuard.h. The feedback lines, and Freeze above all,
    // would otherwise circulate a NaN until the next prepare.
    if (! bufferIsFinite (buffer))
    {
        for (auto& line : delayLine)
            line.reset();
        for (auto& f : feedbackFilter)
            f.reset();
        buffer.clear();
    }
}

void DelayProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case syncParamId:          syncEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case linkParamId:          linkEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case leftTimeMsParamId:    leftTimeMs.store (juce::jlimit (1.0f, maxDelayMs, value)); break;
        case leftDivisionParamId:  leftDivision.store (juce::jlimit (0, 9, (int) std::round (value))); break;
        case leftNoteModParamId:   leftNoteMod.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case leftOffsetParamId:    leftOffsetMs.store (juce::jlimit (-50.0f, 50.0f, value)); break;
        case rightTimeMsParamId:   rightTimeMs.store (juce::jlimit (1.0f, maxDelayMs, value)); break;
        case rightDivisionParamId: rightDivision.store (juce::jlimit (0, 9, (int) std::round (value))); break;
        case rightNoteModParamId:  rightNoteMod.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case rightOffsetParamId:   rightOffsetMs.store (juce::jlimit (-50.0f, 50.0f, value)); break;
        case feedbackParamId:      feedback.store (juce::jlimit (0.0f, 95.0f, value)); break;
        case pingPongParamId:      pingPongEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case filterOnParamId:      filterOnEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case filterFreqParamId:    filterFreqHz.store (juce::jlimit (20.0f, 20000.0f, value)); break;
        case filterWidthParamId:   filterWidth.store (juce::jlimit (0.1f, 10.0f, value)); break;
        case freezeParamId:        freezeEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case dryWetParamId:        dryWet.store (juce::jlimit (0.0f, 1.0f, value)); break;
        default: break;
    }
}

} // namespace loom
