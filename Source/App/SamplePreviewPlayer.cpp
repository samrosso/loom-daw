#include "SamplePreviewPlayer.h"

namespace loom
{

void SamplePreviewPlayer::prepareToPlay (double sampleRate)
{
    currentSampleRate = sampleRate;
    gain.reset (sampleRate, declickRampSeconds);
    active = false;
    stopping = false;
    position = 0.0;
    voiceActive.store (false, std::memory_order_relaxed);
}

void SamplePreviewPlayer::loadAndPlay (juce::AudioBuffer<float> buffer, double sourceSampleRate, double startSeconds)
{
    auto& slot = samples.writeBuffer();
    slot.buffer = std::move (buffer);
    slot.sourceSampleRate = sourceSampleRate > 0.0 ? sourceSampleRate : 44100.0;

    samples.publish();

    seek (startSeconds);
}

void SamplePreviewPlayer::seek (double seconds)
{
    requestedStartSeconds.store (juce::jmax (0.0, seconds), std::memory_order_relaxed);
    playToken.fetch_add (1, std::memory_order_release);
}

void SamplePreviewPlayer::stop()
{
    stopRequested.store (true, std::memory_order_relaxed);
}

bool SamplePreviewPlayer::isPlaying() const noexcept
{
    // seenToken is stored after voiceActive, so a token that has been seen
    // guarantees the voiceActive read below reflects that start.
    return seenToken.load (std::memory_order_acquire) != playToken.load (std::memory_order_acquire)
        || voiceActive.load (std::memory_order_relaxed);
}

double SamplePreviewPlayer::getPositionSeconds() const noexcept
{
    return positionSeconds.load (std::memory_order_relaxed);
}

void SamplePreviewPlayer::renderNextBlock (juce::AudioBuffer<float>& output)
{
    // Token first: seeing a new token guarantees seeing the slot published
    // before it. The latest slot is then claimed once and held for the whole
    // block, same precedent as SamplerProcessor::processBlock.
    const auto token = playToken.load (std::memory_order_acquire);
    samples.acquireLatest();
    const auto& slot = samples.readBuffer();

    if (token != seenToken.load (std::memory_order_relaxed))
    {
        const auto lastSample = (double) juce::jmax (0, slot.buffer.getNumSamples() - 1);
        position = juce::jlimit (0.0, lastSample, requestedStartSeconds.load (std::memory_order_relaxed) * slot.sourceSampleRate);
        active = true;
        stopping = false;
        gain.setCurrentAndTargetValue (0.0f);
        gain.setTargetValue (1.0f);
    }

    if (stopRequested.exchange (false, std::memory_order_relaxed) && active && ! stopping)
    {
        stopping = true;
        gain.setTargetValue (0.0f);
    }

    if (active)
        renderVoice (output, slot);

    positionSeconds.store (position / slot.sourceSampleRate, std::memory_order_relaxed);
    voiceActive.store (active, std::memory_order_relaxed);
    seenToken.store (token, std::memory_order_release);
}

void SamplePreviewPlayer::renderVoice (juce::AudioBuffer<float>& output, const SampleSlot& slot)
{
    const int sampleLength = slot.buffer.getNumSamples();
    const int sampleChannels = slot.buffer.getNumChannels();
    const int numSamples = output.getNumSamples();
    const int outChannels = output.getNumChannels();

    if (sampleLength == 0)
    {
        active = false;
        return;
    }

    const double playbackRate = slot.sourceSampleRate / currentSampleRate;
    const int chL = 0;
    const int chR = juce::jmin (1, sampleChannels - 1);   // mono source -> both ears read channel 0

    for (int i = 0; i < numSamples; ++i)
    {
        if (! active)
            break;

        const int p0 = (int) position;
        const int p1 = juce::jmin (p0 + 1, sampleLength - 1);
        const float frac = (float) (position - (double) p0);

        const float lS0 = slot.buffer.getSample (chL, p0);
        const float lS1 = slot.buffer.getSample (chL, p1);
        const float rS0 = slot.buffer.getSample (chR, p0);
        const float rS1 = slot.buffer.getSample (chR, p1);

        const auto g = gain.getNextValue() * previewLevel;
        const float left = (lS0 + frac * (lS1 - lS0)) * g;
        const float right = (rS0 + frac * (rS1 - rS0)) * g;

        if (outChannels > 0) output.addSample (0, i, left);
        if (outChannels > 1) output.addSample (1, i, right);

        if (stopping && gain.getCurrentValue() <= 0.0f)
        {
            active = false;
            stopping = false;
            break;
        }

        position += playbackRate;
        if (position >= (double) sampleLength)
        {
            active = false;
            break;
        }
    }
}

} // namespace loom
