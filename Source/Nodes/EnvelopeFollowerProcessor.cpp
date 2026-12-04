#include "EnvelopeFollowerProcessor.h"

#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

namespace
{
// Below this the envelope counts as silence: -200 dB, far under any Floor,
// and it keeps a long Release tail from crawling through denormals.
constexpr float silenceAmplitude = 1.0e-10f;

// Largest detector input taken as a level: a peak amplitude or a mean
// square, far past any real signal yet with room left before float overflow.
constexpr float maxDetectorInput = 1.0e30f;
} // namespace

float EnvelopeFollowerProcessor::coefficientFor (float ms, double sampleRate) noexcept
{
    if (ms <= 0.0f || sampleRate <= 0.0)
        return 0.0f;
    return (float) std::exp (-1.0 / ((double) ms * 0.001 * sampleRate));
}

float EnvelopeFollowerProcessor::mapToOutput (float envelope, float gainDb, float floorDb) noexcept
{
    if (envelope <= silenceAmplitude || floorDb >= 0.0f)
        return 0.0f;

    const float db = 20.0f * std::log10 (envelope) + gainDb;
    return juce::jlimit (0.0f, 1.0f, (db - floorDb) / -floorDb);
}

EnvelopeFollowerProcessor::EnvelopeFollowerProcessor()
    : juce::AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo()))
{
}

void EnvelopeFollowerProcessor::prepareToPlay (double sampleRate, int)
{
    hostRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    detector = 0.0f;

    displayHopSize = juce::jmax (1, (int) std::round (hostRate * displayHopSeconds));
    displayHopPhase = 0;
    hopInputMax = 0.0f;
    hopEnvelopeMax = 0.0f;
    displayFps.store ((float) (hostRate / displayHopSize), std::memory_order_relaxed);
}

void EnvelopeFollowerProcessor::releaseResources() {}

void EnvelopeFollowerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    midi.clear();

    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    const bool rms = mode.load (std::memory_order_relaxed) == (int) Mode::Rms;
    const float gain = gainDb.load (std::memory_order_relaxed);
    const float floor = floorDb.load (std::memory_order_relaxed);
    const float attackCoef = coefficientFor (attackMs.load (std::memory_order_relaxed), hostRate);
    const float releaseCoef = coefficientFor (releaseMs.load (std::memory_order_relaxed), hostRate);

    // A Mode switch carries the envelope across instead of restarting it:
    // the detector holds an amplitude in Peak mode, a power in RMS mode.
    if (rms != detectorIsPower)
    {
        detector = rms ? detector * detector : std::sqrt (detector);
        hopInputMax = rms ? hopInputMax * hopInputMax : std::sqrt (hopInputMax);
        hopEnvelopeMax = rms ? hopEnvelopeMax * hopEnvelopeMax : std::sqrt (hopEnvelopeMax);
        detectorIsPower = rms;
    }

    const int numChannels = juce::jmin (buffer.getNumChannels(), getTotalNumInputChannels());
    const float channelScale = numChannels > 0 ? 1.0f / (float) numChannels : 0.0f;
    const int cellCapacity = outputCell != nullptr ? SourceValueBlock::maxSamples : 0;

    float env = detector;
    for (int i = 0; i < numSamples; ++i)
    {
        float in = 0.0f;
        if (rms)
        {
            for (int ch = 0; ch < numChannels; ++ch)
            {
                const float s = buffer.getReadPointer (ch)[i];
                in += s * s;
            }
            in *= channelScale;
        }
        else
        {
            for (int ch = 0; ch < numChannels; ++ch)
                in = juce::jmax (in, std::abs (buffer.getReadPointer (ch)[i]));
        }

        // A NaN or infinity from a broken upstream counts as silence. The
        // one-pole state below would otherwise hold it for good, and the
        // router would pass it to every target.
        if (! (in <= maxDetectorInput))
            in = 0.0f;

        const float coef = in > env ? attackCoef : releaseCoef;
        env = in + coef * (env - in);
        if (env < silenceAmplitude * silenceAmplitude)
            env = 0.0f;

        if (i < cellCapacity)
            outputCell->samples[(size_t) i] = mapToOutput (rms ? std::sqrt (env) : env, gain, floor);

        // Display only, see the "display history" DESIGN NOTE. mapToOutput
        // rises with the envelope, so the hop's largest envelope maps to its
        // largest output.
        hopInputMax = juce::jmax (hopInputMax, in);
        hopEnvelopeMax = juce::jmax (hopEnvelopeMax, env);
        if (++displayHopPhase >= displayHopSize)
        {
            publishFrame (rms ? std::sqrt (hopInputMax) : hopInputMax,
                          mapToOutput (rms ? std::sqrt (hopEnvelopeMax) : hopEnvelopeMax, gain, floor));
            displayHopPhase = 0;
            hopInputMax = 0.0f;
            hopEnvelopeMax = 0.0f;
        }
    }
    detector = env;

    if (outputCell != nullptr)
        outputCell->numSamples = juce::jmin (numSamples, SourceValueBlock::maxSamples);
}

void EnvelopeFollowerProcessor::publishFrame (float input, float output) noexcept
{
    const uint64_t index = framesWritten.load (std::memory_order_relaxed);
    const auto slot = (size_t) (index % (uint64_t) displayFrames);
    frameInputRing[slot].store (input, std::memory_order_relaxed);
    frameOutputRing[slot].store (output, std::memory_order_relaxed);
    framesWritten.store (index + 1, std::memory_order_release);
}

EnvelopeFollowerProcessor::DisplayState EnvelopeFollowerProcessor::readDisplayState() noexcept
{
    DisplayState state;
    state.framesPerSecond = displayFps.load (std::memory_order_relaxed);

    const uint64_t written = framesWritten.load (std::memory_order_acquire);
    uint64_t from = framesRead;
    if (written - from > (uint64_t) displayFrames)
        from = written - (uint64_t) displayFrames;

    int count = 0;
    for (uint64_t f = from; f < written; ++f, ++count)
    {
        const auto slot = (size_t) (f % (uint64_t) displayFrames);
        state.frameInput[(size_t) count] = frameInputRing[slot].load (std::memory_order_relaxed);
        state.frameOutput[(size_t) count] = frameOutputRing[slot].load (std::memory_order_relaxed);
    }
    state.frameCount = count;
    state.framesTotal = written;
    framesRead = written;
    return state;
}

void EnvelopeFollowerProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case rmsParamId:     mode.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case gainParamId:    gainDb.store (juce::jlimit (minGainDb, maxGainDb, value)); break;
        case attackParamId:  attackMs.store (juce::jlimit (0.0f, maxAttackMs, value)); break;
        case releaseParamId: releaseMs.store (juce::jlimit (minReleaseMs, maxReleaseMs, value)); break;
        case floorParamId:   floorDb.store (juce::jlimit (minFloorDb, maxFloorDb, value)); break;
        default: break;
    }
}

} // namespace loom
