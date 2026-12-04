#include "FreezeProcessors.h"
#include "../Graph/ModulationRouter.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
    double wrapPosition (double pos, double length) noexcept
    {
        pos = std::fmod (pos, length);
        if (pos < 0.0)
            pos += length;
        return pos >= length ? 0.0 : pos;
    }

    // Shortest distance between two positions on a loop of `length`.
    double loopDistance (double a, double b, double length) noexcept
    {
        const double d = std::abs (a - b);
        return juce::jmin (d, length - d);
    }

    float readWrapped (const float* data, int length, double pos) noexcept
    {
        const int i0 = juce::jlimit (0, length - 1, (int) pos);
        const int i1 = i0 + 1 < length ? i0 + 1 : 0;
        const float frac = (float) (pos - (double) i0);
        return frac == 0.0f ? data[i0] : data[i0] + frac * (data[i1] - data[i0]);
    }
}

//==============================================================================
void FreezeLoopStretcher::prepare (int numChannels)
{
    ring.setSize (juce::jmax (1, numChannels), ringSize);
    for (int i = 0; i < grainLength; ++i)
        window[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) grainLength);
    reset();
}

void FreezeLoopStretcher::reset() noexcept
{
    ring.clear();
    outPos = 0;
    nextGrainOut = -hop;   // its second half and the next grain's first sum to 1 from sample 0
    hasPrevious = false;
}

float FreezeLoopStretcher::mixAt (const juce::AudioBuffer<float>& source, double pos) const noexcept
{
    const int length = source.getNumSamples();
    pos = wrapPosition (pos, (double) length);
    float sum = 0.0f;
    for (int ch = 0; ch < juce::jmin (2, source.getNumChannels()); ++ch)
        sum += readWrapped (source.getReadPointer (ch), length, pos);
    return sum;
}

void FreezeLoopStretcher::addGrain (const juce::AudioBuffer<float>& source, int64_t grainStart, double idealStart,
                                    double step, double natural) noexcept
{
    const int length = source.getNumSamples();
    const double ideal = idealStart + (double) (grainStart - outPos) * step;

    // The search: of the reads within searchRadius of the ideal one, take
    // the one that best continues what the previous grain was playing, so
    // the overlap adds in phase. Ties keep the ideal read.
    int offset = 0;
    if (hasPrevious)
    {
        const double continuation = previousRead + (double) hop * natural;
        for (int j = 0; j < correlationLength; ++j)
            templ[(size_t) j] = mixAt (source, continuation + (double) j * natural);

        const double candidateStart = ideal - (double) searchRadius * natural;
        for (int m = 0; m < (int) candidate.size(); ++m)
            candidate[(size_t) m] = mixAt (source, candidateStart + (double) m * natural);

        const auto scoreAt = [this] (int k)
        {
            double dot = 0.0, energy = 0.0;
            for (int j = 0; j < correlationLength; ++j)
            {
                const double c = (double) candidate[(size_t) (k + j)];
                dot += c * (double) templ[(size_t) j];
                energy += c * c;
            }
            return dot / std::sqrt (energy + 1.0e-12);
        };

        int best = searchRadius;
        double bestScore = scoreAt (searchRadius);
        for (int k = 0; k <= 2 * searchRadius; ++k)
        {
            if (k == searchRadius)
                continue;
            if (const double score = scoreAt (k); score > bestScore)
            {
                bestScore = score;
                best = k;
            }
        }
        offset = best - searchRadius;
    }

    const double read = wrapPosition (ideal + (double) offset * natural, (double) length);
    const int channels = juce::jmin (ring.getNumChannels(), source.getNumChannels());

    double pos = read;
    for (int i = 0; i < grainLength; ++i, pos += natural)
    {
        if (pos >= (double) length)
            pos -= (double) length;

        const int64_t x = grainStart + i;
        if (x < outPos)
            continue;

        const int slot = (int) (x & ringMask);
        const float w = window[(size_t) i];
        for (int ch = 0; ch < channels; ++ch)
            ring.getWritePointer (ch)[slot] += w * readWrapped (source.getReadPointer (ch), length, pos);
    }

    previousRead = read;
    hasPrevious = true;
}

void FreezeLoopStretcher::render (const juce::AudioBuffer<float>& source, double idealStart, double step, double natural,
                                  juce::AudioBuffer<float>& out, int numSamples) noexcept
{
    const int length = source.getNumSamples();
    const int channels = juce::jmin (out.getNumChannels(), ring.getNumChannels(), source.getNumChannels());
    if (length <= 0 || channels <= 0)
    {
        out.clear (0, numSamples);
        return;
    }

    // Chunks keep a grain's lookahead inside the ring at any block size.
    constexpr int maxChunk = ringSize - 2 * grainLength;

    for (int done = 0; done < numSamples;)
    {
        const int n = juce::jmin (maxChunk, numSamples - done);
        const double chunkIdeal = idealStart + (double) done * step;
        const int64_t end = outPos + n;

        // Sample x is final once no later grain can reach it: every grain
        // starting at or before it has been added.
        while (nextGrainOut <= end - 1)
        {
            addGrain (source, nextGrainOut, chunkIdeal, step, natural);
            nextGrainOut += hop;
        }

        for (int i = 0; i < n; ++i)
        {
            const int slot = (int) ((outPos + i) & ringMask);
            for (int ch = 0; ch < ring.getNumChannels(); ++ch)
            {
                auto* r = ring.getWritePointer (ch);
                if (ch < channels)
                    out.setSample (ch, done + i, r[slot]);
                r[slot] = 0.0f;
            }
        }

        outPos = end;
        done += n;
    }
}

//==============================================================================
FreezePlayerProcessor::FreezePlayerProcessor (FreezeLoop loopIn)
    : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::discreteChannels (
                                                               juce::jmax (1, loopIn.audio.getNumChannels())))),
      loop (std::move (loopIn)),
      audioRate (loop.sampleRate > 0.0 ? loop.sampleRate : 44100.0)
{
    stretcher.prepare (loop.audio.getNumChannels());
}

FreezePlayerProcessor::FreezePlayerProcessor (juce::AudioBuffer<float> audioIn, double audioSampleRate,
                                              double start, double length)
    : FreezePlayerProcessor ([&]
      {
          FreezeLoop l;
          l.audio = std::move (audioIn);
          l.sampleRate = audioSampleRate;
          l.startBeats = start;
          l.lengthBeats = length;
          return l;
      }())
{
}

void FreezePlayerProcessor::prepareToPlay (double sampleRate, int)
{
    deviceRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    gainStep = (float) (1.0 / juce::jmax (1.0, declickSeconds * deviceRate));
    haveReadPos = false;
    gain = 0.0f;
    stretching = false;
    stretcher.reset();
    wasPlaying = false;
    soundingChannels.fill (0);
}

void FreezePlayerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    midi.clear();

    const int numSamples = buffer.getNumSamples();
    bool playing = false;
    double ppq = 0.0;
    double bpm = 120.0;

    if (auto* head = getPlayHead())
    {
        if (const auto position = head->getPosition())
        {
            const auto ppqOpt = position->getPpqPosition();
            playing = position->getIsPlaying() && ppqOpt.hasValue();
            ppq = ppqOpt.orFallback (0.0);
            bpm = position->getBpm().orFallback (120.0);
        }
    }

    const double lengthBeats = loop.lengthBeats;
    const double beatsPerSample = juce::jmax (1.0, bpm) / 60.0 / deviceRate;
    const double loopBeat = lengthBeats > 0.0 ? wrapPosition (ppq - loop.startBeats, lengthBeats) : 0.0;

    // A seek or a loop wrap of the song, not the loop's own wrap.
    const bool jumped = playing && wasPlaying && lengthBeats > 0.0
                        && loopDistance (loopBeat, expectedLoopBeat, lengthBeats) > 2.0 * beatsPerSample + 1.0e-9;

    renderMidi (midi, playing, jumped, loopBeat, beatsPerSample, numSamples);
    renderControl (playing, loopBeat, beatsPerSample, numSamples);
    renderAudio (buffer, playing, loopBeat, bpm);

    wasPlaying = playing;
    if (playing && lengthBeats > 0.0)
        expectedLoopBeat = wrapPosition (loopBeat + (double) numSamples * beatsPerSample, lengthBeats);
}

void FreezePlayerProcessor::renderAudio (juce::AudioBuffer<float>& buffer, bool playing, double loopBeat, double bpm)
{
    const auto& audio = loop.audio;
    const int numSamples = buffer.getNumSamples();
    const int length = audio.getNumSamples();
    const int channels = juce::jmin (buffer.getNumChannels(), audio.getNumChannels());
    const double lengthBeats = loop.lengthBeats;

    if (length <= 0 || lengthBeats <= 0.0 || channels <= 0 || (! playing && gain <= 0.0f))
    {
        buffer.clear();
        haveReadPos = false;
        stretching = false;
        gain = 0.0f;
        return;
    }

    // Source samples per beat over device samples per beat. At the render's
    // own tempo and rate this is 1 up to the loop length's rounding to whole
    // samples (up to half a sample per loop). Snapped, so that case copies
    // whole samples, unchanged, from a whole-sample read position.
    const double sourcePerBeat = (double) length / lengthBeats;
    const double devicePerBeat = deviceRate * 60.0 / juce::jmax (1.0, bpm);
    double step = sourcePerBeat / devicePerBeat;
    const bool exact = std::abs (step - 1.0) < exactStepTolerance;
    if (exact)
        step = 1.0;

    // The source rate over the device rate reads at the original pitch.
    // Only a tempo other than the render's needs the stretch.
    const double natural = audioRate / deviceRate;
    const bool stretch = ! exact && std::abs (step / natural - 1.0) > exactStepTolerance;

    if (stretch)
    {
        const double ideal = playing ? loopBeat * sourcePerBeat : expectedStretchIdeal;
        const double tolerance = juce::jmax (64.0, resyncToleranceSamples * step);
        if (! stretching || (playing && loopDistance (ideal, expectedStretchIdeal, (double) length) > tolerance))
            stretcher.reset();

        stretching = true;
        haveReadPos = false;   // the plain path re-syncs if it takes over again
        stretcher.render (audio, ideal, step, natural, buffer, numSamples);
        expectedStretchIdeal = wrapPosition (ideal + (double) numSamples * step, (double) length);
    }
    else
    {
        stretching = false;

        if (playing)
        {
            const double ideal = loopBeat * sourcePerBeat;
            double drift = std::abs (ideal - readPos);
            drift = juce::jmin (drift, (double) length - drift);

            // The loop phase went back to its start (a wrap or a seek). With a
            // snapped step the read position drifts by the rounding above, so
            // it re-snaps here once per pass instead of piling up.
            const bool wrapped = haveReadPos && ideal + 0.5 * (double) length < lastIdeal;

            if (! haveReadPos || drift > resyncToleranceSamples * juce::jmax (1.0, step) || (exact && wrapped))
            {
                readPos = exact ? std::fmod (std::round (ideal), (double) length) : ideal;
                haveReadPos = true;
            }

            lastIdeal = ideal;
        }

        for (int i = 0; i < numSamples; ++i)
        {
            const int index = juce::jlimit (0, length - 1, (int) readPos);
            const int next = index + 1 < length ? index + 1 : 0;
            const float frac = (float) (readPos - (double) index);

            for (int ch = 0; ch < channels; ++ch)
            {
                const float* src = audio.getReadPointer (ch);
                const float a = src[index];
                buffer.setSample (ch, i, frac == 0.0f ? a : a + frac * (src[next] - a));
            }

            readPos += step;
            if (readPos >= (double) length)
                readPos -= (double) length;
        }
    }

    // Playing starts at full level, as the live nodes it stands in for
    // would: a fade-in would soften a transient on the start bar. Only a
    // stop ramps, since live nodes release rather than cut.
    if (playing)
    {
        gain = 1.0f;
    }
    else
    {
        for (int i = 0; i < numSamples; ++i)
        {
            gain = juce::jmax (0.0f, gain - gainStep);
            for (int ch = 0; ch < channels; ++ch)
                buffer.setSample (ch, i, buffer.getSample (ch, i) * gain);
        }
    }

    for (int ch = channels; ch < buffer.getNumChannels(); ++ch)
        buffer.clear (ch, 0, numSamples);

    if (! playing && gain <= 0.0f)
        haveReadPos = false;
}

void FreezePlayerProcessor::releaseSoundingNotes (juce::MidiBuffer& midi)
{
    for (int pitch = 0; pitch < 128; ++pitch)
    {
        auto& bits = soundingChannels[(size_t) pitch];
        for (int ch = 0; bits != 0 && ch < 16; ++ch)
            if ((bits & (1u << ch)) != 0)
                midi.addEvent (juce::MidiMessage::noteOff (ch + 1, pitch), 0);
        bits = 0;
    }
}

void FreezePlayerProcessor::renderMidi (juce::MidiBuffer& midi, bool playing, bool jumped, double loopBeat,
                                        double beatsPerSample, int numSamples)
{
    if (! playing)
    {
        if (wasPlaying)
            releaseSoundingNotes (midi);
        return;
    }

    if (jumped)
        releaseSoundingNotes (midi);

    const auto& events = loop.midi;
    const double lengthBeats = loop.lengthBeats;
    if (events.empty() || lengthBeats <= 0.0 || beatsPerSample <= 0.0 || numSamples <= 0)
        return;

    const auto track = [this] (const juce::MidiMessage& m)
    {
        if (m.getChannel() < 1 || m.getChannel() > 16)
            return;
        const auto bit = (uint16_t) (1u << (m.getChannel() - 1));
        if (m.isNoteOn())
            soundingChannels[(size_t) m.getNoteNumber()] |= bit;
        else if (m.isNoteOff())
            soundingChannels[(size_t) m.getNoteNumber()] &= (uint16_t) ~bit;
        else if (m.isAllNotesOff() || m.isAllSoundOff())
            for (auto& bits : soundingChannels)
                bits &= (uint16_t) ~bit;
    };

    // The block covers [loopBeat, blockEnd) of the loop, wrapping as often
    // as it must. Pass w reads the loop shifted by w lengths, so `shift`
    // places a wrapped event after the block's own start. Bounds come from
    // blockEnd directly: a running remainder leaves a float crumb that
    // would replay the loop's first events every block.
    const double blockEnd = loopBeat + (double) numSamples * beatsPerSample;

    for (int w = 0; w < 64; ++w)
    {
        const double shift = (double) w * lengthBeats;
        const double from = w == 0 ? loopBeat : 0.0;
        const double to = juce::jmin (lengthBeats, blockEnd - shift);
        if (to <= from)
            break;
        auto it = std::lower_bound (events.begin(), events.end(), from,
                                    [] (const FrozenMidiEvent& e, double beat) { return e.beat < beat; });
        for (; it != events.end() && it->beat < to; ++it)
        {
            const int offset = juce::jlimit (0, numSamples - 1,
                                             (int) std::floor ((it->beat + shift - loopBeat) / beatsPerSample));
            midi.addEvent (it->message, offset);
            track (it->message);
        }
    }
}

void FreezePlayerProcessor::renderControl (bool playing, double loopBeat, double beatsPerSample, int numSamples) noexcept
{
    const auto& control = loop.control;
    const int length = control.getNumSamples();
    if (length <= 0 || loop.lengthBeats <= 0.0)
        return;

    const double sourcePerBeat = (double) length / loop.lengthBeats;
    const int count = juce::jlimit (0, SourceValueBlock::maxSamples, numSamples);
    const int cells = juce::jmin ((int) loop.controlCells.size(), control.getNumChannels());

    // Stopped, a Control source holds where it is, as a stopped LFO locked
    // to the transport would.
    const double beatStep = playing ? beatsPerSample : 0.0;

    for (int c = 0; c < cells; ++c)
    {
        auto* cell = loop.controlCells[(size_t) c];
        if (cell == nullptr)
            continue;

        const float* data = control.getReadPointer (c);
        for (int i = 0; i < count; ++i)
        {
            const double pos = wrapPosition ((loopBeat + (double) i * beatStep) * sourcePerBeat, (double) length);
            cell->samples[(size_t) i] = readWrapped (data, length, pos);
        }
        cell->numSamples = count;
    }
}

//==============================================================================
FreezeCaptureProcessor::FreezeCaptureProcessor (int numChannels, int64_t skipSamples, int lengthSamples,
                                                int64_t midiSkipSamples, int midiLengthSamples)
    : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::discreteChannels (juce::jmax (1, numChannels)))),
      captured (juce::jmax (1, numChannels), juce::jmax (0, lengthSamples)),
      skip (juce::jmax<int64_t> (0, skipSamples)),
      midiSkip (juce::jmax<int64_t> (0, midiSkipSamples)),
      midiLength (juce::jmax (0, midiLengthSamples))
{
    captured.clear();
    capturedMidi.ensureSize (65536);
}

void FreezeCaptureProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    const int64_t blockStart = seen;
    seen += numSamples;

    for (const auto metadata : midi)
    {
        const int64_t t = blockStart + metadata.samplePosition;
        if (t >= midiSkip && t < midiSkip + midiLength)
            capturedMidi.addEvent (metadata.data, metadata.numBytes, (int) (t - midiSkip));
    }
    midi.clear();

    const int64_t captureEnd = skip + captured.getNumSamples();
    const int64_t from = juce::jmax (blockStart, skip);
    const int64_t to = juce::jmin (blockStart + numSamples, captureEnd);
    if (to <= from)
        return;

    const int count = (int) (to - from);
    const int channels = juce::jmin (buffer.getNumChannels(), captured.getNumChannels());
    for (int ch = 0; ch < channels; ++ch)
        captured.copyFrom (ch, (int) (from - skip), buffer, ch, (int) (from - blockStart), count);

    written.store ((int) (to - skip), std::memory_order_release);
}

} // namespace loom
