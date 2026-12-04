#include "PitchTrackerProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
    constexpr float silentDb = -100.0f;

    // RBJ low-pass, normalised by a0.
    void designLowPass (float& b0, float& b1, float& b2, float& a1, float& a2,
                        double sampleRate, double cutoff, double q) noexcept
    {
        const double w0 = juce::MathConstants<double>::twoPi * cutoff / sampleRate;
        const double cosW = std::cos (w0);
        const double alpha = std::sin (w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = (float) (((1.0 - cosW) * 0.5) / a0);
        b1 = (float) ((1.0 - cosW) / a0);
        b2 = b0;
        a1 = (float) ((-2.0 * cosW) / a0);
        a2 = (float) ((1.0 - alpha) / a0);
    }

    // Level at commit time -> velocity: Threshold maps to 0.2, -6 dB and up
    // to 1.0. A threshold already near full scale still gets a usable span.
    float velocityForLevel (float levelDb, float thresholdDb) noexcept
    {
        const float top = juce::jmax (thresholdDb + 6.0f, -6.0f);
        const float t = juce::jlimit (0.0f, 1.0f, (levelDb - thresholdDb) / (top - thresholdDb));
        return 0.2f + 0.8f * t;
    }

    int nextPowerOfTwo (int n) noexcept
    {
        int p = 1;
        while (p < n)
            p <<= 1;
        return p;
    }
}

// --- static helpers ---------------------------------------------------------

double PitchTrackerProcessor::noteToHz (double note) noexcept
{
    return 440.0 * std::pow (2.0, (note - 69.0) / 12.0);
}

double PitchTrackerProcessor::hzToNote (double hz) noexcept
{
    return hz > 0.0 ? 69.0 + 12.0 * std::log2 (hz / 440.0) : -1.0;
}

PitchTrackerProcessor::Estimate PitchTrackerProcessor::estimatePitch (const float* x, int minLag, int maxLag,
                                                                      double sampleRate, float* scratch) noexcept
{
    Estimate result;
    if (x == nullptr || scratch == nullptr || minLag < 1 || maxLag <= minLag + 1 || sampleRate <= 0.0)
        return result;

    // Raw difference in the first half of scratch, its cumulative mean
    // normalised form in the second.
    const int window = maxLag;
    float* raw = scratch;
    float* cmndf = scratch + maxLag + 1;
    raw[0] = 0.0f;
    cmndf[0] = 1.0f;
    double running = 0.0;
    for (int tau = 1; tau <= maxLag; ++tau)
    {
        float sum = 0.0f;
        const float* shifted = x + tau;
        for (int j = 0; j < window; ++j)
        {
            const float diff = x[j] - shifted[j];
            sum += diff * diff;
        }
        raw[tau] = sum;
        running += sum;
        cmndf[tau] = running > 1.0e-20 ? (float) (sum * tau / running) : 1.0f;
    }

    // A parabola's lowest value through three neighbouring samples.
    const auto vertexDepth = [] (double a, double b, double c) noexcept
    {
        const double denom = a - 2.0 * b + c;
        return denom > 1.0e-12 ? b - (a - c) * (a - c) / (8.0 * denom) : b;
    };

    // The first local minimum whose interpolated depth clears the pick
    // threshold. Testing the interpolated depth, not the sample, matters
    // high up: a period of 4.5 samples falls between two lags, neither of
    // which dips far enough, and the plain sample test lands an octave low.
    int best = -1;
    double bestDepth = 1.0;
    for (int tau = juce::jmax (minLag, 2); tau < maxLag; ++tau)
    {
        if (cmndf[tau] >= cmndf[tau - 1] || cmndf[tau] > cmndf[tau + 1])
            continue;
        const double depth = vertexDepth (cmndf[tau - 1], cmndf[tau], cmndf[tau + 1]);
        if (depth < yinPickThreshold)
        {
            best = tau;
            bestDepth = depth;
            break;
        }
    }

    if (best < 0)
    {
        best = minLag;
        for (int tau = minLag + 1; tau < maxLag; ++tau)
            if (cmndf[tau] < cmndf[best])
                best = tau;
        bestDepth = best > 1 ? vertexDepth (cmndf[best - 1], cmndf[best], cmndf[best + 1]) : cmndf[best];
    }

    // Parabola through the raw difference: the normalisation's tau factor
    // skews the dip's shape at short lags.
    double period = best;
    if (best > 1 && best < maxLag)
    {
        const double a = raw[best - 1];
        const double b = raw[best];
        const double c = raw[best + 1];
        const double denom = a - 2.0 * b + c;
        if (std::abs (denom) > 1.0e-12)
            period += juce::jlimit (-1.0, 1.0, 0.5 * (a - c) / denom);
    }

    result.confidence = juce::jlimit (0.0f, 1.0f, (float) (1.0 - bestDepth));
    result.note = (float) hzToNote (sampleRate / period);
    return result;
}

// --- processor ----------------------------------------------------------------

PitchTrackerProcessor::PitchTrackerProcessor()
    : juce::AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo()))
{
    for (auto& p : framePitchRing)
        p.store (-1.0f, std::memory_order_relaxed);
    for (auto& n : frameNoteRing)
        n.store (-1, std::memory_order_relaxed);
}

void PitchTrackerProcessor::prepareToPlay (double sampleRate, int)
{
    hostRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    decimation = juce::jmax (1, (int) std::floor (hostRate / targetAnalysisRate));
    analysisRate = hostRate / decimation;
    hopSize = juce::jmax (1, (int) std::lround (analysisRate * hopSeconds));
    maxLagCapacity = (int) std::ceil (analysisRate / noteToHz (minNote - 0.5)) + 2;

    ring.assign ((size_t) nextPowerOfTwo (2 * maxLagCapacity + 8), 0.0f);
    ringMask = (int) ring.size() - 1;
    frame.assign ((size_t) (2 * maxLagCapacity), 0.0f);
    yinScratch.assign ((size_t) (2 * (maxLagCapacity + 1)), 0.0f);

    // 4th-order Butterworth as two biquads.
    const double cutoff = juce::jmin (lowPassHz, 0.45 * analysisRate);
    constexpr double qs[2] = { 0.54119610, 1.30656296 };
    for (size_t i = 0; i < lowPass.size(); ++i)
    {
        auto& f = lowPass[i];
        designLowPass (f.b0, f.b1, f.b2, f.a1, f.a2, hostRate, cutoff, qs[i]);
    }

    displayFps.store ((float) (analysisRate / hopSize), std::memory_order_relaxed);
    resetState();
}

void PitchTrackerProcessor::releaseResources()
{
    resetState();
}

void PitchTrackerProcessor::resetState() noexcept
{
    for (auto& f : lowPass)
        f.z1 = f.z2 = 0.0f;
    std::fill (ring.begin(), ring.end(), 0.0f);
    ringWrite = 0;
    ringFilled = 0;
    decimationPhase = 0;
    hopPhase = 0;
    sounding = -1;
    pending = -1;
    pendingSamples = 0;
    displayNote.store (-1.0f, std::memory_order_relaxed);
    displayConfidence.store (0.0f, std::memory_order_relaxed);
    displayLevel.store (silentDb, std::memory_order_relaxed);
    displaySounding.store (-1, std::memory_order_relaxed);
}

void PitchTrackerProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case rangeLowParamId:
            rangeLow.store (juce::jlimit (minNote, maxNote, (int) std::lround (value)), std::memory_order_relaxed);
            break;
        case rangeHighParamId:
            rangeHigh.store (juce::jlimit (minNote, maxNote, (int) std::lround (value)), std::memory_order_relaxed);
            break;
        case thresholdParamId:
            thresholdDb.store (juce::jlimit (minThresholdDb, maxThresholdDb, value), std::memory_order_relaxed);
            break;
        case confidenceParamId:
            confidenceMin.store (juce::jlimit (0.0f, 1.0f, value), std::memory_order_relaxed);
            break;
        case minLengthParamId:
            minLengthMs.store (juce::jlimit (0.0f, maxMinLengthMs, value), std::memory_order_relaxed);
            break;
        default:
            break;
    }
}

void PitchTrackerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    midi.clear();

    if (ring.empty())
        return;

    const int numSamples = buffer.getNumSamples();
    const int numChannels = juce::jmin (getTotalNumInputChannels(), buffer.getNumChannels());
    const float* left = numChannels > 0 ? buffer.getReadPointer (0) : nullptr;
    const float* right = numChannels > 1 ? buffer.getReadPointer (1) : nullptr;

    for (int i = 0; i < numSamples; ++i)
    {
        float x = 0.0f;
        if (right != nullptr)
            x = 0.5f * (left[i] + right[i]);
        else if (left != nullptr)
            x = left[i];

        x = lowPass[1].process (lowPass[0].process (x));

        if (++decimationPhase < decimation)
            continue;
        decimationPhase = 0;

        ring[(size_t) ringWrite] = x;
        ringWrite = (ringWrite + 1) & ringMask;
        ++ringFilled;

        if (++hopPhase >= hopSize)
        {
            hopPhase = 0;
            analyse (i, midi);
        }
    }
}

void PitchTrackerProcessor::analyse (int sample, juce::MidiBuffer& out) noexcept
{
    const int a = rangeLow.load (std::memory_order_relaxed);
    const int b = rangeHigh.load (std::memory_order_relaxed);
    const int low = juce::jmin (a, b);
    const int high = juce::jmax (a, b);

    // Half a semitone of slack each side so a note at the range edge, a
    // little flat or sharp, is still inside the lag search.
    const int minLag = juce::jmax (2, (int) std::floor (analysisRate / noteToHz (high + 0.5)));
    const int maxLag = juce::jlimit (minLag + 2, maxLagCapacity,
                                     (int) std::ceil (analysisRate / noteToHz (low - 0.5)));
    const int length = 2 * maxLag;

    if (ringFilled < length)
    {
        publishFrame (-1.0f, sounding);
        return;
    }

    const int start = (ringWrite - length) & ringMask;
    for (int j = 0; j < length; ++j)
        frame[(size_t) j] = ring[(size_t) ((start + j) & ringMask)];

    // Level over the newest maxLag samples, one Range Low period.
    double energy = 0.0;
    for (int j = maxLag; j < length; ++j)
        energy += (double) frame[(size_t) j] * frame[(size_t) j];
    const double rms = std::sqrt (energy / maxLag);
    const float levelDb = rms > 1.0e-5 ? (float) (20.0 * std::log10 (rms)) : silentDb;

    const auto estimate = estimatePitch (frame.data(), minLag, maxLag, analysisRate, yinScratch.data());

    const float threshold = thresholdDb.load (std::memory_order_relaxed);
    const float gate = threshold - (sounding >= 0 ? gateHysteresisDb : 0.0f);
    const bool voiced = levelDb >= gate
                        && estimate.note >= 0.0f
                        && estimate.confidence >= confidenceMin.load (std::memory_order_relaxed);

    int candidate = -1;
    if (voiced)
    {
        if (sounding >= 0 && std::abs (estimate.note - (float) sounding) < noteHysteresis)
            candidate = sounding;
        else
        {
            const int nearest = (int) std::lround (estimate.note);
            candidate = nearest >= low && nearest <= high ? nearest : -1;
        }
    }

    const int64_t hopInputSamples = (int64_t) hopSize * decimation;
    if (candidate == sounding)
    {
        pending = sounding;
        pendingSamples = 0;
    }
    else
    {
        if (candidate == pending)
            pendingSamples += hopInputSamples;
        else
        {
            pending = candidate;
            pendingSamples = hopInputSamples;
        }

        const double holdSamples = minLengthMs.load (std::memory_order_relaxed) * 0.001 * hostRate;
        if ((double) pendingSamples >= holdSamples)
            commit (candidate, levelDb, sample, out);
    }

    displayNote.store (voiced ? estimate.note : -1.0f, std::memory_order_relaxed);
    displayConfidence.store (estimate.confidence, std::memory_order_relaxed);
    displayLevel.store (levelDb, std::memory_order_relaxed);
    publishFrame (voiced ? estimate.note : -1.0f, sounding);
}

void PitchTrackerProcessor::commit (int candidate, float levelDb, int sample, juce::MidiBuffer& out) noexcept
{
    if (sounding >= 0)
        out.addEvent (juce::MidiMessage::noteOff (1, sounding), sample);

    if (candidate >= 0)
    {
        const float velocity = velocityForLevel (levelDb, thresholdDb.load (std::memory_order_relaxed));
        out.addEvent (juce::MidiMessage::noteOn (1, candidate, velocity), sample);
    }

    sounding = candidate;
    pending = candidate;
    pendingSamples = 0;
    displaySounding.store (sounding, std::memory_order_relaxed);
}

void PitchTrackerProcessor::publishFrame (float note, int soundingNote) noexcept
{
    const uint64_t index = framesWritten.load (std::memory_order_relaxed);
    const auto slot = (size_t) (index % (uint64_t) displayFrames);
    framePitchRing[slot].store (note, std::memory_order_relaxed);
    frameNoteRing[slot].store (soundingNote, std::memory_order_relaxed);
    framesWritten.store (index + 1, std::memory_order_release);
}

PitchTrackerProcessor::DisplayState PitchTrackerProcessor::readDisplayState() noexcept
{
    DisplayState state;
    state.note = displayNote.load (std::memory_order_relaxed);
    state.confidence = displayConfidence.load (std::memory_order_relaxed);
    state.levelDb = displayLevel.load (std::memory_order_relaxed);
    state.sounding = displaySounding.load (std::memory_order_relaxed);
    state.framesPerSecond = displayFps.load (std::memory_order_relaxed);

    const uint64_t written = framesWritten.load (std::memory_order_acquire);
    uint64_t from = framesRead;
    if (written - from > (uint64_t) displayFrames)
        from = written - (uint64_t) displayFrames;

    int count = 0;
    for (uint64_t f = from; f < written; ++f, ++count)
    {
        const auto slot = (size_t) (f % (uint64_t) displayFrames);
        state.framePitch[(size_t) count] = framePitchRing[slot].load (std::memory_order_relaxed);
        state.frameNote[(size_t) count] = frameNoteRing[slot].load (std::memory_order_relaxed);
    }
    state.frameCount = count;
    state.framesTotal = written;
    framesRead = written;
    return state;
}

} // namespace loom
