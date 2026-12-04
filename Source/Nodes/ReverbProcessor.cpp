#include "ReverbProcessor.h"
#include "NonFiniteGuard.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
constexpr float minLowCutHz = 20.0f;
constexpr float maxLowCutHz = 2000.0f;
constexpr float minHighCutHz = 500.0f;
constexpr float maxHighCutHz = 20000.0f;
constexpr float halfPi = 1.5707963267948966f;

// Same table and order as DelayProcessor's: 1/32 .. 16/1, in beats.
constexpr float beatsPerDivision[10] = { 0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f };
constexpr float noteModMultiplier[3] = { 1.0f, 1.5f, 2.0f / 3.0f };   // Straight, Dotted, Triplet

constexpr float minDuckReleaseMs = 20.0f;
constexpr float maxDuckReleaseMs = 1000.0f;
constexpr float duckAttackSeconds = 0.005f;
constexpr float duckFloorDb = -40.0f;
} // namespace

std::vector<ParamDescriptor> ReverbProcessor::makeParams()
{
    return {
        { roomSizeParamId, "Room Size", 0.5f, { 0.0f, 1.0f }, true },
        { dampingParamId, "Damping", 0.5f, { 0.0f, 1.0f }, true },
        { mixParamId, "Mix", 0.33f, { 0.0f, 1.0f }, true },
        { widthParamId, "Width", 1.0f, { 0.0f, 1.0f }, true },
        { preDelayMsParamId, "Pre-Delay", 0.0f, { 0.0f, maxPreDelayMs }, true },
        { freezeParamId, "Freeze", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true },
        { decayParamId, "Decay", 2.5f, { FdnReverb::minDecaySeconds, FdnReverb::maxDecaySeconds }, true },
        { lowCutParamId, "Low Cut Freq", 80.0f, { minLowCutHz, maxLowCutHz }, true },
        { highCutParamId, "High Cut Freq", 12000.0f, { minHighCutHz, maxHighCutHz }, true },
        { modulationParamId, "Modulation", 0.3f, { 0.0f, 1.0f }, true },
        { modeParamId, "Mode", (float) FdnReverb::legacyMode, { 0.0f, (float) (FdnReverb::numModes - 1) }, true, std::nullopt, true },
        { earlyParamId, "Early", 0.4f, { 0.0f, 1.0f }, true },
        { bassDecayParamId, "Bass Decay", 1.0f, { FdnReverb::minBassMultiplier, FdnReverb::maxBassMultiplier }, true },
        { crossoverParamId, "Crossover", 250.0f, { FdnReverb::minCrossoverHz, FdnReverb::maxCrossoverHz }, true },
        { diffusionParamId, "Diffusion", 1.0f, { 0.0f, 1.0f }, true },
        { syncParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true },
        { divisionParamId, "Division", 1.0f, { 0.0f, 9.0f }, true, std::nullopt, true },
        { noteModParamId, "Note Mod", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true },
        { duckParamId, "Duck", 0.0f, { 0.0f, maxDuckDb }, true },
        { duckReleaseParamId, "Duck Release", 250.0f, { minDuckReleaseMs, maxDuckReleaseMs }, true },
        { shimmerParamId, "Shimmer", 0.0f, { 0.0f, 1.0f }, true },
        { intervalParamId, "Interval", 0.0f, { 0.0f, 3.0f }, true, std::nullopt, true },
    };
}

float ReverbProcessor::legacyParamValue (uint32_t id, float freshDefault) noexcept
{
    // Before Early existed the tank was heard alone.
    return id == earlyParamId ? 0.0f : freshDefault;
}

float ReverbProcessor::resolveSyncedPreDelayMs (int div, int mod, double bpm) noexcept
{
    const auto beats = beatsPerDivision[(size_t) juce::jlimit (0, 9, div)] * noteModMultiplier[(size_t) juce::jlimit (0, 2, mod)];
    const auto ms = (float) (beats * (60000.0 / juce::jmax (1.0, bpm)));
    return juce::jlimit (0.0f, maxSyncedPreDelayMs, ms);
}

float ReverbProcessor::legacyRoomSizeToDecaySeconds (float roomSize) noexcept
{
    const float feedback = 0.7f + 0.28f * juce::jlimit (0.0f, 1.0f, roomSize);
    const float averageCombSeconds = 0.031f;
    const float rt60 = -3.0f * averageCombSeconds / std::log10 (feedback);
    return juce::jlimit (FdnReverb::minDecaySeconds, FdnReverb::maxDecaySeconds, rt60);
}

ReverbProcessor::ReverbProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withInput ("Sidechain", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo())
                           .withOutput ("Wet", juce::AudioChannelSet::stereo()))
{
    lowCutFilter.setType (juce::dsp::StateVariableTPTFilterType::highpass);
    highCutFilter.setType (juce::dsp::StateVariableTPTFilterType::lowpass);
}

void ReverbProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRateHz = sampleRate > 0.0 ? sampleRate : 44100.0;

    for (auto* param : { &roomSize, &damping, &mix, &width, &preDelayMs, &decaySeconds, &lowCutHz, &highCutHz, &modulation,
                         &earlyLevel, &bassDecay, &crossoverHz, &diffusion, &duckDb, &duckReleaseMs, &shimmer })
        param->prepare (currentSampleRateHz, samplesPerBlock);

    tank.prepare (currentSampleRateHz);
    early.prepare (currentSampleRateHz);
    earlyGain = 0.0f;
    earlyActive = false;

    syncedDelayMs.reset (currentSampleRateHz, 0.05);
    syncedDelayMs.setCurrentAndTargetValue (resolveSyncedPreDelayMs (division.load(), noteMod.load(), 120.0));
    wasSynced = false;
    leavingSync = false;

    duckEnvelope = 0.0f;
    duckGain = 1.0f;
    currentDuckDb.store (0.0f);

    juce::dsp::ProcessSpec spec { currentSampleRateHz, (juce::uint32) juce::jmax (1, samplesPerBlock), 2 };
    preDelayLine.setMaximumDelayInSamples ((int) std::ceil (maxSyncedPreDelayMs * 0.001 * currentSampleRateHz) + 2);
    preDelayLine.prepare (spec);
    preDelayLine.reset();

    lowCutFilter.prepare (spec);
    highCutFilter.prepare (spec);
    lowCutFilter.reset();
    highCutFilter.reset();

    cachedMix = -1.0f;
}

void ReverbProcessor::releaseResources() {}

double ReverbProcessor::getTailLengthSeconds() const
{
    if (freeze.load (std::memory_order_relaxed))
        return std::numeric_limits<double>::infinity();

    const auto preDelay = syncOn.load (std::memory_order_relaxed) ? (double) maxSyncedPreDelayMs
                                                                  : (double) tailPreDelayMs.load (std::memory_order_relaxed);
    return (double) tailDecaySeconds.load (std::memory_order_relaxed) + 0.001 * preDelay;
}

void ReverbProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numChannels = buffer.getNumChannels();
    if (numChannels < 2)
        return;

    auto* left = buffer.getWritePointer (0);
    auto* right = buffer.getWritePointer (1);
    const auto numSamples = buffer.getNumSamples();

    // Channels 2..3: the sidechain on entry, the wet signal on exit.
    const bool hasSecondBus = numChannels >= 4;
    float* busL = hasSecondBus ? buffer.getWritePointer (2) : nullptr;
    float* busR = hasSecondBus ? buffer.getWritePointer (3) : nullptr;
    const bool sidechainWired = hasSecondBus && isKeyInputWired();

    for (auto* param : { &roomSize, &damping, &mix, &width, &preDelayMs, &decaySeconds, &lowCutHz, &highCutHz, &modulation,
                         &earlyLevel, &bassDecay, &crossoverHz, &diffusion, &duckDb, &duckReleaseMs, &shimmer })
        param->beginBlock();

    const bool frozen = freeze.load (std::memory_order_relaxed);
    const float maxCutHz = (float) (0.45 * currentSampleRateHz);
    const float msToSamples = (float) (0.001 * currentSampleRateHz);
    const auto tankMode = static_cast<FdnReverb::Mode> (juce::jlimit (0, FdnReverb::numModes - 1, mode.load (std::memory_order_relaxed)));
    const float semitones = intervalSemitones[(size_t) juce::jlimit (0, 3, interval.load (std::memory_order_relaxed))];

    // Synced Pre-Delay: resolved from the host tempo once per block. A
    // switch into Sync glides from wherever the free Pre-Delay was.
    const bool synced = syncOn.load (std::memory_order_relaxed);
    if (synced)
    {
        double bpm = 120.0;
        if (auto* host = getPlayHead())
            if (const auto position = host->getPosition(); position.hasValue())
                if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                    bpm = *bpmOpt;

        // Mid glide out of Sync, the read position is already syncedDelayMs.
        if (! wasSynced && ! leavingSync)
            syncedDelayMs.setCurrentAndTargetValue (preDelayMs.getCurrentValue());
        const auto target = resolveSyncedPreDelayMs (division.load (std::memory_order_relaxed),
                                                     noteMod.load (std::memory_order_relaxed), bpm);
        syncedDelayMs.setTargetValue (target);
        tailSyncedPreDelayMs.store (target, std::memory_order_relaxed);
        leavingSync = false;
    }
    else if (wasSynced)
    {
        // The mirror of the switch in: glide from the synced time to the
        // free one rather than jumping the pre-delay read position.
        syncedDelayMs.setTargetValue (juce::jlimit (0.0f, maxPreDelayMs, preDelayMs.getTargetValue()));
        leavingSync = true;
    }
    wasSynced = synced;

    const float duckAttackCoeff = 1.0f - std::exp (-1.0f / (duckAttackSeconds * (float) currentSampleRateHz));
    float blockPeakDuckDb = 0.0f;

    float wetL[controlChunk];
    float wetR[controlChunk];
    float erL[controlChunk];
    float erR[controlChunk];

    for (int start = 0; start < numSamples; start += controlChunk)
    {
        const int len = juce::jmin (controlChunk, numSamples - start);

        // Control-rate params: one read per chunk, the cursor kept in step.
        auto readChunk = [len] (ModulatableParam& param)
        {
            const float v = param.getNextValue();
            param.skip (len - 1);
            return v;
        };

        FdnReverb::Settings settings;
        settings.size = readChunk (roomSize);
        settings.decaySeconds = readChunk (decaySeconds);
        settings.damping = readChunk (damping);
        settings.modulation = readChunk (modulation);
        settings.freeze = frozen;
        settings.mode = tankMode;
        settings.diffusion = juce::jlimit (0.0f, 1.0f, readChunk (diffusion));
        settings.bassMultiplier = readChunk (bassDecay);
        settings.crossoverHz = readChunk (crossoverHz);
        settings.shimmer = juce::jlimit (0.0f, 1.0f, readChunk (shimmer));
        settings.shimmerSemitones = semitones;
        tank.setSettings (settings);

        lowCutFilter.setCutoffFrequency (juce::jlimit (minLowCutHz, maxCutHz, readChunk (lowCutHz)));
        highCutFilter.setCutoffFrequency (juce::jlimit (minHighCutHz, maxCutHz, readChunk (highCutHz)));

        const float earlyTarget = juce::jlimit (0.0f, 1.0f, readChunk (earlyLevel));
        const float duckAmountDb = juce::jlimit (0.0f, maxDuckDb, readChunk (duckDb));
        const float releaseMs = juce::jlimit (minDuckReleaseMs, maxDuckReleaseMs, readChunk (duckReleaseMs));

        // Ducking: follow the detector across this chunk before the wet
        // signal overwrites the sidechain channels, then ramp the gain to
        // the level it implies.
        const bool duckOn = duckAmountDb > 0.0f || duckGain != 1.0f;
        float duckStep = 0.0f;
        float duckTarget = 1.0f;
        if (duckOn)
        {
            const float releaseCoeff = 1.0f - std::exp (-1.0f / (releaseMs * 0.001f * (float) currentSampleRateHz));
            const float* detL = sidechainWired ? busL : left;
            const float* detR = sidechainWired ? busR : right;
            for (int i = 0; i < len; ++i)
            {
                const auto n = start + i;
                const float x = juce::jmax (std::abs (detL[n]), std::abs (detR[n]));
                duckEnvelope += (x - duckEnvelope) * (x > duckEnvelope ? duckAttackCoeff : releaseCoeff);
            }

            const float levelDb = duckEnvelope > 1.0e-6f ? 20.0f * std::log10 (duckEnvelope) : -120.0f;
            const float amount = juce::jlimit (0.0f, 1.0f, (levelDb - duckFloorDb) / -duckFloorDb);
            const float reductionDb = duckAmountDb * amount;
            blockPeakDuckDb = juce::jmax (blockPeakDuckDb, reductionDb);
            duckTarget = reductionDb > 0.0f ? juce::Decibels::decibelsToGain (-reductionDb) : 1.0f;
            duckStep = (duckTarget - duckGain) / (float) len;
        }
        else
        {
            duckEnvelope = 0.0f;
        }

        // Pre-delay into the wet scratch. The dry input stays in `buffer`.
        for (int i = 0; i < len; ++i)
        {
            float delayMs = juce::jlimit (0.0f, maxPreDelayMs, preDelayMs.getNextValue());
            if (synced)
                delayMs = syncedDelayMs.getNextValue();
            else if (leavingSync)
            {
                delayMs = syncedDelayMs.getNextValue();
                leavingSync = syncedDelayMs.isSmoothing();
            }
            preDelayLine.setDelay (delayMs * msToSamples);
            preDelayLine.pushSample (0, left[start + i]);
            preDelayLine.pushSample (1, right[start + i]);
            wetL[i] = preDelayLine.popSample (0);
            wetR[i] = preDelayLine.popSample (1);
        }

        // Early reflections run parallel to the tank, from the same
        // pre-delayed input. Idle (and cleared on wake) while Early is 0.
        const bool earlyOn = earlyTarget > 0.0f || earlyGain > 0.0f;
        if (earlyOn)
        {
            if (! earlyActive)
                early.reset();
            early.process (wetL, wetR, erL, erR, len, tankMode, settings.size);
        }
        earlyActive = earlyOn;

        tank.process (wetL, wetR, wetL, wetR, len);

        if (earlyOn)
        {
            const float step = (earlyTarget - earlyGain) / (float) len;
            for (int i = 0; i < len; ++i)
            {
                earlyGain += step;
                wetL[i] += earlyGain * erL[i];
                wetR[i] += earlyGain * erR[i];
            }
            earlyGain = earlyTarget;
        }

        for (int i = 0; i < len; ++i)
        {
            float wl = highCutFilter.processSample (0, lowCutFilter.processSample (0, wetL[i]));
            float wr = highCutFilter.processSample (1, lowCutFilter.processSample (1, wetR[i]));

            const float w = juce::jlimit (0.0f, 1.0f, width.getNextValue());
            const float mid = (wl + wr) * 0.5f;
            const float side = (wl - wr) * 0.5f * w;
            wl = mid + side;
            wr = mid - side;

            if (duckOn)
            {
                duckGain += duckStep;
                wl *= duckGain;
                wr *= duckGain;
            }

            const float m = juce::jlimit (0.0f, 1.0f, mix.getNextValue());
            if (m != cachedMix)
            {
                cachedMix = m;
                cachedDryGain = std::cos (m * halfPi);
                cachedWetGain = std::sin (m * halfPi);
            }

            const auto n = start + i;
            if (hasSecondBus)
            {
                busL[n] = wl;
                busR[n] = wr;
            }
            left[n] = left[n] * cachedDryGain + wl * cachedWetGain;
            right[n] = right[n] * cachedDryGain + wr * cachedWetGain;
        }

        // Land exactly on the target, so a released duck is exactly unity.
        if (duckOn)
            duckGain = duckTarget;
    }

    currentDuckDb.store (blockPeakDuckDb, std::memory_order_relaxed);

    // A channel count above the two stereo buses never happens with this
    // layout, but any extra channel would otherwise carry garbage.
    for (int ch = 4; ch < numChannels; ++ch)
        buffer.clear (ch, 0, numSamples);

    // See NonFiniteGuard.h. Freeze would otherwise hold the NaN forever.
    if (! bufferIsFinite (buffer))
    {
        tank.reset();
        early.reset();
        preDelayLine.reset();
        lowCutFilter.reset();
        highCutFilter.reset();
        duckEnvelope = 0.0f;
        duckGain = 1.0f;
        buffer.clear();
    }
}

void ReverbProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case roomSizeParamId:   roomSize.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case dampingParamId:    damping.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case mixParamId:        mix.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case widthParamId:      width.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case modulationParamId: modulation.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case lowCutParamId:     lowCutHz.setTargetValue (juce::jlimit (minLowCutHz, maxLowCutHz, value)); break;
        case highCutParamId:    highCutHz.setTargetValue (juce::jlimit (minHighCutHz, maxHighCutHz, value)); break;
        case freezeParamId:     freeze.store (value >= 0.5f); break;
        case modeParamId:       mode.store (juce::jlimit (0, FdnReverb::numModes - 1, (int) std::round (value))); break;
        case earlyParamId:      earlyLevel.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case bassDecayParamId:  bassDecay.setTargetValue (juce::jlimit (FdnReverb::minBassMultiplier, FdnReverb::maxBassMultiplier, value)); break;
        case crossoverParamId:  crossoverHz.setTargetValue (juce::jlimit (FdnReverb::minCrossoverHz, FdnReverb::maxCrossoverHz, value)); break;
        case diffusionParamId:  diffusion.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case syncParamId:       syncOn.store (value >= 0.5f); break;
        case divisionParamId:   division.store (juce::jlimit (0, 9, (int) std::round (value))); break;
        case noteModParamId:    noteMod.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case duckParamId:       duckDb.setTargetValue (juce::jlimit (0.0f, maxDuckDb, value)); break;
        case duckReleaseParamId: duckReleaseMs.setTargetValue (juce::jlimit (minDuckReleaseMs, maxDuckReleaseMs, value)); break;
        case shimmerParamId:    shimmer.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case intervalParamId:   interval.store (juce::jlimit (0, 3, (int) std::round (value))); break;

        case preDelayMsParamId:
        {
            const auto v = juce::jlimit (0.0f, maxPreDelayMs, value);
            preDelayMs.setTargetValue (v);
            tailPreDelayMs.store (v);
            break;
        }

        case decayParamId:
        {
            const auto v = juce::jlimit (FdnReverb::minDecaySeconds, FdnReverb::maxDecaySeconds, value);
            decaySeconds.setTargetValue (v);
            tailDecaySeconds.store (v);
            break;
        }

        default: break;
    }
}

void ReverbProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    switch (paramId)
    {
        case roomSizeParamId:   roomSize.pushRamp (values, numSamples); break;
        case dampingParamId:    damping.pushRamp (values, numSamples); break;
        case mixParamId:        mix.pushRamp (values, numSamples); break;
        case widthParamId:      width.pushRamp (values, numSamples); break;
        case preDelayMsParamId: preDelayMs.pushRamp (values, numSamples); break;
        case decayParamId:      decaySeconds.pushRamp (values, numSamples); break;
        case lowCutParamId:     lowCutHz.pushRamp (values, numSamples); break;
        case highCutParamId:    highCutHz.pushRamp (values, numSamples); break;
        case modulationParamId: modulation.pushRamp (values, numSamples); break;
        case earlyParamId:      earlyLevel.pushRamp (values, numSamples); break;
        case bassDecayParamId:  bassDecay.pushRamp (values, numSamples); break;
        case crossoverParamId:  crossoverHz.pushRamp (values, numSamples); break;
        case diffusionParamId:  diffusion.pushRamp (values, numSamples); break;
        case duckParamId:       duckDb.pushRamp (values, numSamples); break;
        case duckReleaseParamId: duckReleaseMs.pushRamp (values, numSamples); break;
        case shimmerParamId:    shimmer.pushRamp (values, numSamples); break;
        default:                ParameterizedNode::setParamValueRamp (paramId, values, numSamples); break;
    }
}

void ReverbProcessor::setParamModulated (uint32_t paramId, int modulationMode)
{
    switch (paramId)
    {
        case roomSizeParamId:   roomSize.setModulationMode (modulationMode); break;
        case dampingParamId:    damping.setModulationMode (modulationMode); break;
        case mixParamId:        mix.setModulationMode (modulationMode); break;
        case widthParamId:      width.setModulationMode (modulationMode); break;
        case preDelayMsParamId: preDelayMs.setModulationMode (modulationMode); break;
        case decayParamId:      decaySeconds.setModulationMode (modulationMode); break;
        case lowCutParamId:     lowCutHz.setModulationMode (modulationMode); break;
        case highCutParamId:    highCutHz.setModulationMode (modulationMode); break;
        case modulationParamId: modulation.setModulationMode (modulationMode); break;
        case earlyParamId:      earlyLevel.setModulationMode (modulationMode); break;
        case bassDecayParamId:  bassDecay.setModulationMode (modulationMode); break;
        case crossoverParamId:  crossoverHz.setModulationMode (modulationMode); break;
        case diffusionParamId:  diffusion.setModulationMode (modulationMode); break;
        case duckParamId:       duckDb.setModulationMode (modulationMode); break;
        case duckReleaseParamId: duckReleaseMs.setModulationMode (modulationMode); break;
        case shimmerParamId:    shimmer.setModulationMode (modulationMode); break;
        default: break;
    }
}

} // namespace loom
