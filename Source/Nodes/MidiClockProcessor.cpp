#include "MidiClockProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
// A Rate floor of a 16th at 999 BPM is still hundreds of samples, so a
// range never holds more than a couple of pulses. This only bounds the walk.
constexpr int maxPulsesPerRange = 64;

// Sample-position rounding slack, same as the Arpeggiator's step walk.
constexpr double sampleEpsilon = 1.0e-6;
constexpr double beatEpsilon = 1.0e-9;
} // namespace

MidiClockProcessor::MidiClockProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - pure MIDI source
{
}

void MidiClockProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    blockStartAbsolute = 0;
    blockBeat0 = 0.0;
    freeBeat = 0.0;
    running = false;
    anchorBeat = 0.0;
    lastPulseIndex = -1;
    nextPulseAbsolute = 0.0;
    lastPeriodSamples = 0.0;
    noteSounding = false;
    ledUntilAbsolute = 0;
    jumpDetector.reset();
    scratchOutput.ensureSize (1024);
    ledLit.store (false, std::memory_order_relaxed);
}

void MidiClockProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();   // defensive, even with no audio buses - same precedent ScaleFitProcessor sets

    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    Settings s;
    s.sync = sync.load (std::memory_order_relaxed) != 0;
    s.rateBeats = (double) juce::jlimit (minRateBeats, maxRateBeats, rateBeats.load (std::memory_order_relaxed));
    s.gate = juce::jlimit (minGate, maxGate, gate.load (std::memory_order_relaxed));
    s.pitch = juce::jlimit (0, 127, pitch.load (std::memory_order_relaxed));
    s.velocity = (float) juce::jlimit (minVelocity, maxVelocity, velocity.load (std::memory_order_relaxed)) / 127.0f;

    // See this class's transport DESIGN NOTE.
    juce::Optional<juce::AudioPlayHead::PositionInfo> position;
    if (auto* head = getPlayHead())
        position = head->getPosition();
    const bool jumped = jumpDetector.update (position, numSamples);

    double bpm = 120.0;
    bool havePosition = false;
    bool playing = false;
    double ppq = 0.0;
    int64_t transportSample = 0;
    if (position.hasValue())
    {
        havePosition = true;
        if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
            bpm = *bpmOpt;
        if (const auto ppqOpt = position->getPpqPosition(); ppqOpt.hasValue() && position->getIsPlaying())
        {
            playing = true;
            ppq = *ppqOpt;
        }
        transportSample = position->getTimeInSamples().orFallback (0);
    }

    const bool shouldRun = havePosition ? playing : true;
    beatsPerSample = (juce::jlimit (1.0, 999.0, bpm) / 60.0) / currentSampleRate;
    blockBeat0 = playing ? ppq : freeBeat;
    s.periodSamples = s.sync
                        ? s.rateBeats / beatsPerSample
                        : (double) juce::jlimit (minRateMs, maxRateMs, rateMs.load (std::memory_order_relaxed))
                              * currentSampleRate / 1000.0;

    scratchOutput.clear();

    if (! shouldRun)
    {
        silence (0, scratchOutput);
        running = false;
        ledUntilAbsolute = 0;
    }
    else
    {
        if (! running || jumped || s.sync != lastSync)
        {
            relock (s, playing, transportSample);
        }
        else if (s.sync && s.rateBeats != lastRateBeats)
        {
            // New length: keep the anchor, skip to the first pulse at or
            // after this block's start on the new grid. No burst.
            lastPulseIndex = (int64_t) std::ceil ((blockBeat0 - anchorBeat) / s.rateBeats - beatEpsilon) - 1;
        }
        else if (! s.sync && s.periodSamples != lastPeriodSamples && lastPeriodSamples > 0.0)
        {
            // Bend the countdown rather than restart it, see the rate DESIGN NOTE.
            const double remaining = nextPulseAbsolute - (double) blockStartAbsolute;
            nextPulseAbsolute = (double) blockStartAbsolute + remaining * (s.periodSamples / lastPeriodSamples);
        }

        running = true;
        lastSync = s.sync;
        lastRateBeats = s.rateBeats;
        lastPeriodSamples = s.periodSamples;

        int cursor = 0;
        for (const auto metadata : midi)
        {
            if (! metadata.getMessage().isNoteOn())
                continue;

            const int pos = juce::jlimit (0, numSamples - 1, metadata.samplePosition);
            renderRange (cursor, pos, s, scratchOutput);
            restartAt (pos, s);
            cursor = pos;
        }
        renderRange (cursor, numSamples, s, scratchOutput);
    }

    ledLit.store (running && blockStartAbsolute + numSamples < ledUntilAbsolute, std::memory_order_relaxed);

    blockStartAbsolute += numSamples;
    freeBeat = blockBeat0 + (double) numSamples * beatsPerSample;

    // Reset input is consumed, never passed through. Copy rather than
    // swapWith(): see ScaleFitProcessor::processBlock.
    midi.clear();
    midi.addEvents (scratchOutput, 0, -1, 0);
}

void MidiClockProcessor::relock (const Settings& s, bool playing, int64_t transportSample) noexcept
{
    if (s.sync)
    {
        anchorBeat = 0.0;
        lastPulseIndex = (int64_t) std::ceil (blockBeat0 / s.rateBeats - beatEpsilon) - 1;
        return;
    }

    // ms: pulses at whole multiples of the interval from transport zero.
    double offset = 0.0;
    if (playing && s.periodSamples > 0.0)
    {
        double phase = std::fmod ((double) transportSample, s.periodSamples);
        if (phase < 0.0)
            phase += s.periodSamples;
        if (phase > sampleEpsilon)
            offset = s.periodSamples - phase;
    }
    nextPulseAbsolute = (double) blockStartAbsolute + offset;
}

void MidiClockProcessor::restartAt (int sample, const Settings& s) noexcept
{
    if (s.sync)
    {
        anchorBeat = beatAt (sample);
        lastPulseIndex = -1;
    }
    else
    {
        nextPulseAbsolute = (double) (blockStartAbsolute + sample);
    }
}

void MidiClockProcessor::renderRange (int from, int to, const Settings& s, juce::MidiBuffer& out) noexcept
{
    if (from >= to)
        return;

    if (s.sync)
    {
        if (beatsPerSample > 0.0 && s.rateBeats > 0.0)
        {
            // The pulse at or before `from` fires at `from` if it never did:
            // covers a pulse exactly on the block edge, and a ppq that landed
            // a hair past the previous block's projection.
            const auto atOrBefore = (int64_t) std::floor ((beatAt (from) - anchorBeat) / s.rateBeats + beatEpsilon);
            auto k = juce::jmax (lastPulseIndex + 1, atOrBefore);

            for (int guard = 0; guard < maxPulsesPerRange; ++guard, ++k)
            {
                const double rel = (anchorBeat + (double) k * s.rateBeats - blockBeat0) / beatsPerSample;
                auto t = (int64_t) std::ceil (rel - sampleEpsilon);
                if (t >= to)
                    break;
                t = juce::jmax<int64_t> (t, from);
                firePulse ((int) t, s, out);
                lastPulseIndex = k;
            }
        }
    }
    else if (s.periodSamples > 0.0)
    {
        for (int guard = 0; guard < maxPulsesPerRange; ++guard)
        {
            auto t = (int64_t) std::ceil (nextPulseAbsolute - (double) blockStartAbsolute - sampleEpsilon);
            if (t >= to)
                break;
            t = juce::jmax<int64_t> (t, from);
            firePulse ((int) t, s, out);
            nextPulseAbsolute += s.periodSamples;
            // A countdown left far behind (rate bent sharply down) resumes
            // one interval after this pulse instead of catching up.
            if (nextPulseAbsolute <= (double) (blockStartAbsolute + t))
                nextPulseAbsolute = (double) (blockStartAbsolute + t) + s.periodSamples;
        }
    }

    flushOff (blockStartAbsolute + to - 1, out);
}

void MidiClockProcessor::firePulse (int sample, const Settings& s, juce::MidiBuffer& out) noexcept
{
    const int64_t absolute = blockStartAbsolute + sample;
    flushOff (absolute, out);

    // Still sounding (Gate 100%, or a Reset): Off first, same sample.
    silence (sample, out);

    out.addEvent (juce::MidiMessage::noteOn (channel, s.pitch, s.velocity), sample);
    noteSounding = true;
    soundingPitch = s.pitch;
    offAt = absolute + juce::jmax<int64_t> (1, (int64_t) std::llround ((double) s.gate * s.periodSamples));

    const double flash = juce::jmin (ledFlashSeconds * currentSampleRate, 0.5 * s.periodSamples);
    ledUntilAbsolute = absolute + juce::jmax<int64_t> (1, (int64_t) std::llround (flash));
    pulsedSincePoll.store (true, std::memory_order_relaxed);
}

void MidiClockProcessor::flushOff (int64_t upToAbsolute, juce::MidiBuffer& out) noexcept
{
    if (noteSounding && offAt <= upToAbsolute)
    {
        const auto sample = (int) juce::jmax<int64_t> (0, offAt - blockStartAbsolute);
        out.addEvent (juce::MidiMessage::noteOff (channel, soundingPitch), sample);
        noteSounding = false;
    }
}

void MidiClockProcessor::silence (int sample, juce::MidiBuffer& out) noexcept
{
    if (noteSounding)
    {
        out.addEvent (juce::MidiMessage::noteOff (channel, soundingPitch), sample);
        noteSounding = false;
    }
}

bool MidiClockProcessor::isLedLit() noexcept
{
    const bool pulsed = pulsedSincePoll.exchange (false, std::memory_order_relaxed);
    return pulsed || ledLit.load (std::memory_order_relaxed);
}

void MidiClockProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case syncParamId:      sync.store (value >= 0.5f ? 1 : 0); break;
        case rateMsParamId:    rateMs.store (juce::jlimit (minRateMs, maxRateMs, value)); break;
        case rateBeatsParamId: rateBeats.store (juce::jlimit (minRateBeats, maxRateBeats, value)); break;
        case gateParamId:      gate.store (juce::jlimit (minGate, maxGate, value)); break;
        case pitchParamId:     pitch.store (juce::jlimit (0, 127, (int) std::lround (value))); break;
        case velocityParamId:  velocity.store (juce::jlimit (minVelocity, maxVelocity, (int) std::lround (value))); break;
        default: break;
    }
}

} // namespace loom
