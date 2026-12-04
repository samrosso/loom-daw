#include "ScopeCapture.h"

#include <cmath>

namespace loom
{

void ScopeCapture::prepare (double sampleRate, int maxBlockSize)
{
    juce::ignoreUnused (maxBlockSize);

    sampleRateHz = sampleRate > 0.0 ? sampleRate : 44100.0;
    pendingCapacity = juce::jmax (1, (int) std::lround (maxWindowMsClamp / 1000.0 * sampleRateHz) + 1);
    pendingBuffer.assign ((size_t) pendingCapacity, 0.0f);

    pendingIndex = 0;
    capturing = false;
    armedForTrigger = false;
    freeRunCounter = 0;
    freeRunTimeoutSamples = juce::jmax (1, (int) std::lround (sampleRateHz * 0.5));   // 500ms fallback

    const float clampedMs = juce::jlimit (minWindowMs, maxWindowMsClamp, windowMsTarget.load (std::memory_order_relaxed));
    pendingWindowSamples = juce::jlimit (1, pendingCapacity, (int) std::lround (clampedMs / 1000.0 * sampleRateHz));

    for (auto& v : minFrame) v.store (0.0f, std::memory_order_relaxed);
    for (auto& v : maxFrame) v.store (0.0f, std::memory_order_relaxed);
}

void ScopeCapture::setWindowMs (float windowMs) noexcept
{
    windowMsTarget.store (juce::jlimit (minWindowMs, maxWindowMsClamp, windowMs), std::memory_order_relaxed);
}

void ScopeCapture::setResolution (bool highQuality) noexcept
{
    highQualityActive.store (highQuality, std::memory_order_relaxed);
}

void ScopeCapture::beginCapture() noexcept
{
    const float clampedMs = juce::jlimit (minWindowMs, maxWindowMsClamp, windowMsTarget.load (std::memory_order_relaxed));
    pendingWindowSamples = juce::jlimit (1, pendingCapacity, (int) std::lround (clampedMs / 1000.0 * sampleRateHz));
    pendingIndex = 0;
    capturing = true;
}

void ScopeCapture::publishFrame() noexcept
{
    const int n = pendingWindowSamples;
    if (n <= 0)
        return;

    const int frameCount = getFrameCount();
    for (int bucket = 0; bucket < frameCount; ++bucket)
    {
        int startIdx = (int) (((juce::int64) bucket * n) / frameCount);
        int endIdx = (int) (((juce::int64) (bucket + 1) * n) / frameCount);
        startIdx = juce::jlimit (0, n - 1, startIdx);
        endIdx = juce::jlimit (startIdx + 1, n, endIdx);

        float mn = pendingBuffer[(size_t) startIdx];
        float mx = mn;
        for (int i = startIdx + 1; i < endIdx; ++i)
        {
            const float v = pendingBuffer[(size_t) i];
            mn = juce::jmin (mn, v);
            mx = juce::jmax (mx, v);
        }

        minFrame[(size_t) bucket].store (mn, std::memory_order_relaxed);
        maxFrame[(size_t) bucket].store (mx, std::memory_order_relaxed);
    }
}

void ScopeCapture::process (const juce::AudioBuffer<float>& buffer)
{
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0 || pendingCapacity <= 0)
        return;

    const float* left = numChannels > 0 ? buffer.getReadPointer (0) : nullptr;
    const float* right = numChannels > 1 ? buffer.getReadPointer (1) : left;

    for (int i = 0; i < numSamples; ++i)
    {
        const float l = left != nullptr ? left[i] : 0.0f;
        const float r = right != nullptr ? right[i] : l;
        const float s = 0.5f * (l + r);

        if (capturing)
        {
            pendingBuffer[(size_t) pendingIndex++] = s;
            if (pendingIndex >= pendingWindowSamples)
            {
                publishFrame();
                capturing = false;
                pendingIndex = 0;
            }
            continue;
        }

        // Rising zero-cross with hysteresis: arm once the signal dips below
        // the low threshold, fire the instant it crosses back above the
        // high one.
        if (! armedForTrigger && s < -triggerHysteresis)
            armedForTrigger = true;

        if (armedForTrigger && s >= triggerHysteresis)
        {
            armedForTrigger = false;
            freeRunCounter = 0;
            beginCapture();
            pendingBuffer[(size_t) pendingIndex++] = s;
            continue;
        }

        // Free-run fallback: no usable crossing within freeRunTimeoutSamples
        // - capture unconditionally starting right here.
        if (++freeRunCounter >= freeRunTimeoutSamples)
        {
            freeRunCounter = 0;
            armedForTrigger = false;
            beginCapture();
            pendingBuffer[(size_t) pendingIndex++] = s;
        }
    }
}

void ScopeCapture::copyFrame (float* minDest, float* maxDest) const noexcept
{
    for (int i = 0; i < getFrameCount(); ++i)
    {
        minDest[i] = minFrame[(size_t) i].load (std::memory_order_relaxed);
        maxDest[i] = maxFrame[(size_t) i].load (std::memory_order_relaxed);
    }
}

} // namespace loom
