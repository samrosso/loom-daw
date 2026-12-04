#include "MixerProcessor.h"
#include "BarQuantizedStart.h"

#include <algorithm>

namespace loom
{

MixerProcessor::MixerProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::discreteChannels (maxInputs * 2))
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    for (auto& level : levels)
        level.setCurrentAndTargetValue (1.0f);
    for (auto& gain : levelGain)
        gain.store (1.0f, std::memory_order_relaxed);
    appliedLevel.fill (1.0f);
    muteSwitchAt.fill (-1);
}

void MixerProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;

    // Start from the params as they stand (a project load sets them before
    // the first prepare), so a restored Level or Mute doesn't ramp in from
    // the defaults on the first block. A Mute still waiting for its bar
    // line lands now.
    for (size_t pair = 0; pair < (size_t) maxInputs; ++pair)
    {
        appliedLevel[pair] = levelGain[pair].load (std::memory_order_relaxed);
        const bool mutedNow = (muteCommand[pair].load (std::memory_order_acquire) & muteBit) != 0;
        muteApplied[pair].store (mutedNow, std::memory_order_relaxed);
        muteSwitchAt[pair] = -1;
        levels[pair].setCurrentAndTargetValue (mutedNow ? 0.0f : appliedLevel[pair]);
    }

    for (auto& level : levels)
        level.prepare (sampleRate, samplesPerBlock);
    dbToGainScratch.assign ((size_t) juce::jmax (1, samplesPerBlock), 0.0f);
    mixScratchL.assign ((size_t) juce::jmax (1, samplesPerBlock), 0.0f);
    mixScratchR.assign ((size_t) juce::jmax (1, samplesPerBlock), 0.0f);
    gainScratch.assign ((size_t) juce::jmax (1, samplesPerBlock), 0.0f);
}

void MixerProcessor::releaseResources() {}

void MixerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const auto numChannels = buffer.getNumChannels();
    const auto numSamples = buffer.getNumSamples();

    // Read every pair before write: channels 0/1 are both an input (pair 1
    // L/R) and where the output gets written, so pair 1's samples must be
    // captured before the output overwrites them. Pairs beyond whatever the
    // current NodeDescriptor exposes are still silence (no incoming
    // connection -> AudioProcessorGraph clears them), so summing all
    // maxInputs pairs unconditionally is correct and RT-cheap — no
    // branching on "how many inputs does this mixer currently have."
    auto* const* channelData = buffer.getArrayOfWritePointers();

    // Per-channel recording taps the raw input pairs (pre-fader), so it
    // runs before the mix below overwrites channels 0/1. Same shared
    // play-head read RecorderProcessor::processBlock does.
    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    const bool transportPlaying = position.hasValue() && position->getIsPlaying();

    for (int pair = 0; pair < maxInputs; ++pair)
    {
        const int chL = pair * 2;
        const int chR = chL + 1;
        channelTakes[(size_t) pair].process (transportPlaying && recordArmed[(size_t) pair].load (std::memory_order_relaxed),
                                             position, currentSampleRate,
                                             chL < numChannels ? channelData[chL] : nullptr,
                                             chR < numChannels ? channelData[chR] : nullptr,
                                             numSamples);
    }

    // Apply the message thread's Level and Mute writes, before beginBlock
    // like the old message-thread setTargetValue (see the DESIGN NOTE on
    // `levels`). A Ctrl+click Mute waits for the bar line while transport
    // plays: it switches at that sample if the line falls in this block,
    // stays pending if it doesn't, and is immediate when the play head
    // can't place a bar.
    constexpr int barNotComputed = -2;
    int barOffset = barNotComputed;

    for (size_t pair = 0; pair < (size_t) maxInputs; ++pair)
    {
        auto& level = levels[pair];
        muteSwitchAt[pair] = -1;

        const float gain = levelGain[pair].load (std::memory_order_relaxed);
        const bool levelChanged = gain != appliedLevel[pair];
        appliedLevel[pair] = gain;

        const auto command = muteCommand[pair].load (std::memory_order_acquire);
        const bool wantMuted = (command & muteBit) != 0;
        bool mutedNow = muteApplied[pair].load (std::memory_order_relaxed);
        bool muteSwitched = false;

        if (wantMuted != mutedNow)
        {
            int switchAt = 0;
            if ((command & atNextBarBit) != 0 && transportPlaying)
            {
                if (barOffset == barNotComputed)
                    barOffset = BarQuantizedStart::nextBarLineOffset (position, currentSampleRate, numSamples);
                switchAt = juce::jmax (0, barOffset);
            }

            if (switchAt == 0)
            {
                mutedNow = wantMuted;
                muteApplied[pair].store (mutedNow, std::memory_order_relaxed);
                muteSwitched = true;
            }
            else if (switchAt < numSamples)
            {
                muteSwitchAt[pair] = switchAt;
            }
        }

        if (muteSwitched || (levelChanged && ! mutedNow))
            level.setTargetValue (mutedNow ? 0.0f : gain);
    }

    for (auto& level : levels)
        level.beginBlock();

    // DESIGN NOTE: pair-outer, sample-inner, with the per-sample sums kept in
    // scratch. The original sample-outer loop called getNextValue() on all 16
    // pairs for every sample (4096 smoother steps per 256-sample block even
    // when nothing moves), which the offline node benchmark
    // (NodeBenchTests.cpp) showed as the project's largest native cost. A pair
    // whose level is not smoothing and has no modulation ramp this block is a
    // constant gain, so its whole contribution is one vectorizable multiply-
    // add loop and its smoother needs no stepping. A pair that is moving
    // still steps its smoother once per sample, exactly as before.
    // Each sample's sum is still built pair 0 first, pair 15 last, from the
    // same products, so the output is bit-identical to the old loop. A
    // constant zero gain (a muted or floored pair) adds +/-0 to a sum that is
    // never -0, so it is skipped outright.
    const size_t chunkCapacity = mixScratchL.size();
    const bool hasRight = numChannels > 1;

    for (int start = 0; start < numSamples; start += (int) chunkCapacity)
    {
        const int n = juce::jmin ((int) chunkCapacity, numSamples - start);
        float* const accL = mixScratchL.data();
        float* const accR = mixScratchR.data();
        std::fill (accL, accL + n, 0.0f);
        std::fill (accR, accR + n, 0.0f);

        for (int pair = 0; pair < maxInputs; ++pair)
        {
            auto& level = levels[(size_t) pair];
            const int chL = pair * 2;
            const int chR = chL + 1;
            const float* const inL = chL < numChannels ? channelData[chL] + start : nullptr;
            const float* const inR = chR < numChannels ? channelData[chR] + start : nullptr;

            const int switchAt = muteSwitchAt[(size_t) pair];
            const bool switchesHere = switchAt >= start && switchAt < start + n;
            const bool constantGain = ! switchesHere
                                       && level.rampSamplesThisBlock() == 0
                                       && level.getCurrentValue() == level.getTargetValue();

            if (constantGain)
            {
                const float g = level.getTargetValue();
                if (g == 0.0f)
                    continue;

                if (inL != nullptr)
                    for (int i = 0; i < n; ++i)
                        accL[i] += inL[i] * g;
                if (inR != nullptr)
                    for (int i = 0; i < n; ++i)
                        accR[i] += inR[i] * g;
            }
            else
            {
                float* const gains = gainScratch.data();
                int i = 0;
                if (switchesHere)
                {
                    // The bar line: a waiting mute takes over the level
                    // here, cutting any modulation curve short.
                    for (; i < switchAt - start; ++i)
                        gains[i] = level.getNextValue();
                    level.stopRampAt (switchAt);
                    level.setTargetValue (muteApplied[(size_t) pair].load (std::memory_order_relaxed)
                                              ? appliedLevel[(size_t) pair]
                                              : 0.0f);
                }
                for (; i < n; ++i)
                    gains[i] = level.getNextValue();

                if (inL != nullptr)
                    for (int i = 0; i < n; ++i)
                        accL[i] += inL[i] * gains[i];
                if (inR != nullptr)
                    for (int i = 0; i < n; ++i)
                        accR[i] += inR[i] * gains[i];
            }
        }

        std::copy (accL, accL + n, channelData[0] + start);
        if (hasRight)
            std::copy (accR, accR + n, channelData[1] + start);
    }

    for (size_t pair = 0; pair < (size_t) maxInputs; ++pair)
        if (muteSwitchAt[pair] >= 0)
            muteApplied[pair].store (! muteApplied[pair].load (std::memory_order_relaxed), std::memory_order_relaxed);
}

void MixerProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId >= 1 && paramId <= (uint32_t) maxInputs)
    {
        const auto idx = (size_t) (paramId - 1);
        // `value` is dB (see this class's own minLevelDb/maxLevelDb
        // comment) — storedLevel/levels stay linear gain internally, same
        // as before this pass, so processBlock's per-sample math is
        // unchanged.
        const auto clampedDb = juce::jlimit (minLevelDb, maxLevelDb, value);
        levelGain[idx].store (juce::Decibels::decibelsToGain (clampedDb), std::memory_order_relaxed);
        return;
    }

    if (paramId > muteParamBase && paramId <= muteParamBase + (uint32_t) maxInputs)
    {
        const auto idx = (size_t) (paramId - muteParamBase - 1);
        const auto command = (uint8_t) ((value >= 0.5f ? muteBit : 0) | (nextMuteAtBar[idx] ? atNextBarBit : 0));
        nextMuteAtBar[idx] = false;
        muteCommand[idx].store (command, std::memory_order_release);
        return;
    }

    if (paramId > recordArmParamBase && paramId <= recordArmParamBase + (uint32_t) maxInputs)
    {
        const auto idx = (size_t) (paramId - recordArmParamBase - 1);
        const bool arm = value >= 0.5f;
        recordArmed[idx].store (arm, std::memory_order_relaxed);
        if (! arm)
            channelTakes[idx].cancelStartAtNextBar();
    }
}

void MixerProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId < 1 || paramId > (uint32_t) maxInputs)
    {
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
        return;
    }

    const auto idx = (size_t) (paramId - 1);
    if (muteApplied[idx].load (std::memory_order_relaxed))
        return;   // mute owns this pair's level; let the ramp resume on unmute

    const int n = juce::jmin (numSamples, (int) dbToGainScratch.size());
    for (int i = 0; i < n; ++i)
        dbToGainScratch[(size_t) i] =
            juce::Decibels::decibelsToGain (juce::jlimit (minLevelDb, maxLevelDb, values[i]));
    levels[idx].pushRamp (dbToGainScratch.data(), n);
}

void MixerProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId >= 1 && paramId <= (uint32_t) maxInputs)
        levels[(size_t) (paramId - 1)].setModulationMode (mode);
}

bool MixerProcessor::prepareChannelTake (int pairIndex, const juce::File& file)
{
    if (pairIndex < 0 || pairIndex >= maxInputs)
        return false;

    return channelTakes[(size_t) pairIndex].prepare (file, currentSampleRate, recordBitsPerSample, takeWriterThread);
}

void MixerProcessor::finalizeChannelTake (int pairIndex)
{
    if (pairIndex >= 0 && pairIndex < maxInputs)
        channelTakes[(size_t) pairIndex].finalize();
}

void MixerProcessor::finalizeAllChannelTakes()
{
    for (auto& take : channelTakes)
        take.finalize();
}

void MixerProcessor::requestChannelStartAtNextBar (int pairIndex)
{
    if (pairIndex >= 0 && pairIndex < maxInputs)
        channelTakes[(size_t) pairIndex].requestStartAtNextBar();
}

void MixerProcessor::quantizeNextMute (int pairIndex, bool atNextBar)
{
    if (pairIndex >= 0 && pairIndex < maxInputs)
        nextMuteAtBar[(size_t) pairIndex] = atNextBar;
}

bool MixerProcessor::isChannelMuteWaitingForBar (int pairIndex) const noexcept
{
    if (pairIndex < 0 || pairIndex >= maxInputs)
        return false;

    const auto command = muteCommand[(size_t) pairIndex].load (std::memory_order_acquire);
    return (command & atNextBarBit) != 0
           && ((command & muteBit) != 0) != muteApplied[(size_t) pairIndex].load (std::memory_order_relaxed);
}

bool MixerProcessor::isChannelWaitingForBar (int pairIndex) const noexcept
{
    return pairIndex >= 0 && pairIndex < maxInputs && channelTakes[(size_t) pairIndex].isWaitingForBar();
}

bool MixerProcessor::hasChannelTakeInFlight (int pairIndex) const noexcept
{
    return pairIndex >= 0 && pairIndex < maxInputs && channelTakes[(size_t) pairIndex].hasTakeInFlight();
}

bool MixerProcessor::isChannelRecordArmed (int pairIndex) const noexcept
{
    return pairIndex >= 0 && pairIndex < maxInputs && recordArmed[(size_t) pairIndex].load (std::memory_order_relaxed);
}

bool MixerProcessor::isChannelRecording (int pairIndex) const noexcept
{
    return pairIndex >= 0 && pairIndex < maxInputs && channelTakes[(size_t) pairIndex].isRecording();
}

} // namespace loom
