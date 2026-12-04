#include "LoudnessMeter.h"

#include <cmath>
#include <cstdint>

namespace loom
{

void LoudnessMeter::prepare (double sampleRate)
{
    // K-weighting stage 1: high shelf (~+4dB above ~1.7kHz). Coefficients
    // re-derived from `sampleRate` via the standard pre-warped-bilinear-
    // transform formulas (see this class's own header comment), not the
    // fixed 48kHz-only table ITU-R BS.1770-4 Annex 1 prints directly.
    {
        const double f0 = 1681.9744509555319;
        const double G = 3.99984385397;
        const double Q = 0.7071752369554193;
        const double K = std::tan (juce::MathConstants<double>::pi * f0 / sampleRate);
        const double Vh = std::pow (10.0, G / 20.0);
        const double Vb = std::pow (Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;

        Biquad shelf;
        shelf.b0 = (float) ((Vh + Vb * K / Q + K * K) / a0);
        shelf.b1 = (float) (2.0 * (K * K - Vh) / a0);
        shelf.b2 = (float) ((Vh - Vb * K / Q + K * K) / a0);
        shelf.a1 = (float) (2.0 * (K * K - 1.0) / a0);
        shelf.a2 = (float) ((1.0 - K / Q + K * K) / a0);
        shelfL = shelf;
        shelfR = shelf;
    }

    // K-weighting stage 2: high pass (~38Hz).
    {
        const double f0 = 38.13547087602444;
        const double Q = 0.5003270373238773;
        const double K = std::tan (juce::MathConstants<double>::pi * f0 / sampleRate);
        const double a0 = 1.0 + K / Q + K * K;

        Biquad hp;
        hp.b0 = 1.0f;
        hp.b1 = -2.0f;
        hp.b2 = 1.0f;
        hp.a1 = (float) (2.0 * (K * K - 1.0) / a0);
        hp.a2 = (float) ((1.0 - K / Q + K * K) / a0);
        highpassL = hp;
        highpassR = hp;
    }

    subBlockSamples = juce::jmax (1, (int) std::lround (sampleRate * 0.1));

    reset();
}

void LoudnessMeter::reset()
{
    shelfL.reset(); shelfR.reset();
    highpassL.reset(); highpassR.reset();

    subBlockFillCount = 0;
    subBlockEnergyAccum = 0.0;
    subBlockEnergyRing.fill (0.0);
    ringWrite = 0;
    ringFilled = 0;

    gatingBlockHistogram.fill (0);
    shortTermHistogram.fill (0);

    momentaryLufs.store (-100.0f, std::memory_order_relaxed);
    shortTermLufs.store (-100.0f, std::memory_order_relaxed);
    integratedLufs.store (-100.0f, std::memory_order_relaxed);
    loudnessRange.store (0.0f, std::memory_order_relaxed);
}

int LoudnessMeter::lufsToBin (float lufs) noexcept
{
    if (lufs < histogramMinLufs || lufs > histogramMaxLufs)
        return -1;
    const int bin = (int) ((lufs - histogramMinLufs) / histogramBinWidth);
    return juce::jlimit (0, histogramBinCount - 1, bin);
}

float LoudnessMeter::binToLufs (int bin) noexcept
{
    return histogramMinLufs + ((float) bin + 0.5f) * histogramBinWidth;
}

float LoudnessMeter::binToMeanSquare (int bin) noexcept
{
    return std::pow (10.0f, (binToLufs (bin) + 0.691f) / 10.0f);
}

void LoudnessMeter::process (const juce::AudioBuffer<float>& buffer)
{
    if (subBlockSamples <= 0)
        return;

    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    const float* left = numChannels > 0 ? buffer.getReadPointer (0) : nullptr;
    const float* right = numChannels > 1 ? buffer.getReadPointer (1) : left;

    for (int i = 0; i < numSamples; ++i)
    {
        const float l = left != nullptr ? left[i] : 0.0f;
        const float r = right != nullptr ? right[i] : l;

        const float wl = highpassL.process (shelfL.process (l));
        const float wr = highpassR.process (shelfR.process (r));

        subBlockEnergyAccum += (double) wl * (double) wl + (double) wr * (double) wr;
        ++subBlockFillCount;

        if (subBlockFillCount < subBlockSamples)
            continue;

        const double meanSquare = subBlockEnergyAccum / (double) subBlockSamples;
        subBlockEnergyAccum = 0.0;
        subBlockFillCount = 0;

        subBlockEnergyRing[(size_t) ringWrite] = meanSquare;
        ringWrite = (ringWrite + 1) % shortTermSubBlockCount;
        ringFilled = juce::jmin (ringFilled + 1, shortTermSubBlockCount);

        // Momentary: last 4 sub-blocks (400ms) - unconditional, no gate.
        // The same 400ms window IS a BS.1770 "gating block", so once a full
        // 400ms has actually accumulated (n >= 4, not just at session start)
        // its value also feeds the Integrated histogram.
        {
            const int n = juce::jmin (ringFilled, 4);
            double sum = 0.0;
            for (int k = 0; k < n; ++k)
            {
                const int idx = (ringWrite - 1 - k + shortTermSubBlockCount * 2) % shortTermSubBlockCount;
                sum += subBlockEnergyRing[(size_t) idx];
            }
            const double z = n > 0 ? sum / (double) n : 0.0;
            const float blockLufs = z > 0.0 ? (float) (-0.691 + 10.0 * std::log10 (z)) : -100.0f;
            momentaryLufs.store (blockLufs, std::memory_order_relaxed);

            if (n >= 4)
            {
                const int bin = lufsToBin (blockLufs);
                if (bin >= 0)
                    ++gatingBlockHistogram[(size_t) bin];
            }
        }

        // Short-term: last 30 sub-blocks (3s) - unconditional, no gate; a
        // full 3s window (n >= shortTermSubBlockCount) also feeds the LRA
        // histogram.
        {
            const int n = ringFilled;
            double sum = 0.0;
            for (int k = 0; k < n; ++k)
            {
                const int idx = (ringWrite - 1 - k + shortTermSubBlockCount * 2) % shortTermSubBlockCount;
                sum += subBlockEnergyRing[(size_t) idx];
            }
            const double z = n > 0 ? sum / (double) n : 0.0;
            const float blockLufs = z > 0.0 ? (float) (-0.691 + 10.0 * std::log10 (z)) : -100.0f;
            shortTermLufs.store (blockLufs, std::memory_order_relaxed);

            if (n >= shortTermSubBlockCount)
            {
                const int bin = lufsToBin (blockLufs);
                if (bin >= 0)
                    ++shortTermHistogram[(size_t) bin];
            }
        }

        recomputeIntegratedAndLra();
    }
}

void LoudnessMeter::recomputeIntegratedAndLra()
{
    // --- Integrated: absolute gate (-70 LUFS) then relative gate (-10 LU
    // below the ungated mean of the surviving blocks) - design spec's own
    // "Integrated loudness" paragraph, ITU-R BS.1770-4's own two-stage
    // gate, computed from the histogram rather than raw block values (see
    // this class's own header comment).
    {
        double sumZAbs = 0.0;
        uint64_t countAbs = 0;
        for (int b = 0; b < histogramBinCount; ++b)
        {
            const uint32_t count = gatingBlockHistogram[(size_t) b];
            if (count == 0)
                continue;
            const float lufs = binToLufs (b);
            if (lufs < -70.0f)
                continue;
            sumZAbs += (double) binToMeanSquare (b) * (double) count;
            countAbs += count;
        }

        if (countAbs == 0)
        {
            integratedLufs.store (-100.0f, std::memory_order_relaxed);
        }
        else
        {
            const double zMeanAbs = sumZAbs / (double) countAbs;
            const float relativeThreshold = (float) (-0.691 + 10.0 * std::log10 (zMeanAbs)) - 10.0f;

            double sumZRel = 0.0;
            uint64_t countRel = 0;
            for (int b = 0; b < histogramBinCount; ++b)
            {
                const uint32_t count = gatingBlockHistogram[(size_t) b];
                if (count == 0)
                    continue;
                const float lufs = binToLufs (b);
                if (lufs < -70.0f || lufs < relativeThreshold)
                    continue;
                sumZRel += (double) binToMeanSquare (b) * (double) count;
                countRel += count;
            }

            const double zFinal = countRel > 0 ? sumZRel / (double) countRel : zMeanAbs;
            integratedLufs.store ((float) (-0.691 + 10.0 * std::log10 (juce::jmax (zFinal, 1.0e-12))),
                                   std::memory_order_relaxed);
        }
    }

    // --- LRA: same two-stage gate over the short-term (3s) histogram, but
    // with a -20 LU relative gate rather than Integrated's -10 LU - the
    // EBU Tech 3342 constant for loudness range specifically (deliberately
    // different from Integrated's own -10 LU; the design spec's own
    // "Loudness range" paragraph doesn't pin an exact relative-gate value,
    // only that the distribution must be gated).
    {
        double sumZAbs = 0.0;
        uint64_t countAbs = 0;
        for (int b = 0; b < histogramBinCount; ++b)
        {
            const uint32_t count = shortTermHistogram[(size_t) b];
            if (count == 0)
                continue;
            const float lufs = binToLufs (b);
            if (lufs < -70.0f)
                continue;
            sumZAbs += (double) binToMeanSquare (b) * (double) count;
            countAbs += count;
        }

        if (countAbs == 0)
        {
            loudnessRange.store (0.0f, std::memory_order_relaxed);
            return;
        }

        const double zMeanAbs = sumZAbs / (double) countAbs;
        const float relativeThreshold = (float) (-0.691 + 10.0 * std::log10 (zMeanAbs)) - 20.0f;

        uint64_t total = 0;
        for (int b = 0; b < histogramBinCount; ++b)
        {
            const uint32_t count = shortTermHistogram[(size_t) b];
            if (count == 0)
                continue;
            const float lufs = binToLufs (b);
            if (lufs < -70.0f || lufs < relativeThreshold)
                continue;
            total += count;
        }

        if (total == 0)
        {
            loudnessRange.store (0.0f, std::memory_order_relaxed);
            return;
        }

        const double rank10 = 0.10 * (double) total;
        const double rank95 = 0.95 * (double) total;
        float p10 = 0.0f, p95 = 0.0f;
        bool foundP10 = false, foundP95 = false;
        uint64_t cumulative = 0;

        for (int b = 0; b < histogramBinCount; ++b)
        {
            const uint32_t count = shortTermHistogram[(size_t) b];
            if (count == 0)
                continue;
            const float lufs = binToLufs (b);
            if (lufs < -70.0f || lufs < relativeThreshold)
                continue;

            cumulative += count;
            if (! foundP10 && (double) cumulative >= rank10)
            {
                p10 = lufs;
                foundP10 = true;
            }
            if (! foundP95 && (double) cumulative >= rank95)
            {
                p95 = lufs;
                foundP95 = true;
                break;
            }
        }
        if (! foundP95)
            p95 = p10;

        loudnessRange.store (juce::jmax (0.0f, p95 - p10), std::memory_order_relaxed);
    }
}

} // namespace loom
