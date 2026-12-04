#include "DrumPatternProcessor.h"
#include "BlockPpq.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace loom
{

DrumPatternProcessor::DrumPatternProcessor()
    : juce::AudioProcessor (BusesProperties())   // pure MIDI generator
{
    soundingNoteIndex.fill (-1);
    lockedNoteEnd.fill (std::numeric_limits<double>::quiet_NaN());
    // At most one on and one off per hit per window, two windows a block.
    events.resize ((size_t) maxNotes * 4);
}

void DrumPatternProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate;
    releaseAllOnNextBlock = true;
    soundingNoteIndex.fill (-1);
    // Every lane stolen then retriggered in one block, plus a release-all.
    scratchOutput.ensureSize (4096);
}

void DrumPatternProcessor::releaseResources() {}

void DrumPatternProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == rateParamId)
        rateDivisionIndex.store (juce::jlimit (0, numRateDivisions - 1, (int) std::round (value)));
    else if (paramId == swingParamId)
        swing.store (juce::jlimit (0.0f, 1.0f, value), std::memory_order_relaxed);
    else if (paramId == oneShotParamId)
        oneShot.store (value >= 0.5f ? 1 : 0);
}

void DrumPatternProcessor::setPattern (const std::vector<MidiNoteDescriptor>& notes, double lengthBeats)
{
    auto& target = patterns.writeBuffer();
    target.count = juce::jmin (static_cast<int> (notes.size()), maxNotes);

    for (int i = 0; i < target.count; ++i)
        target.notes[(size_t) i] = notes[(size_t) i];

    target.lengthBeats = juce::jmax (0.0625, lengthBeats);

    patterns.publish();
}

void DrumPatternProcessor::releaseAll (juce::MidiBuffer& out, int sampleOffset)
{
    for (int pitch = 0; pitch < 128; ++pitch)
    {
        if (soundingNoteIndex[(size_t) pitch] != -1)
        {
            out.addEvent (juce::MidiMessage::noteOff (1, pitch), sampleOffset);
            soundingNoteIndex[(size_t) pitch] = -1;
        }
    }
}

void DrumPatternProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut)
{
    buffer.clear();

    // Trigger: any Note On on the one MIDI input, last one wins. Scanned
    // before the shared buffer is cleared, SequencerProcessor's order.
    bool triggerFired = false;
    int triggerSampleOffset = 0;
    for (const auto metadata : midiOut)
    {
        if (metadata.getMessage().isNoteOn())
        {
            triggerFired = true;
            triggerSampleOffset = metadata.samplePosition;
        }
    }

    midiOut.clear();

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    if (! position.hasValue())
        return;

    const auto ppqOpt = position->getPpqPosition();
    const auto bpmOpt = position->getBpm();
    if (! ppqOpt.hasValue() || ! bpmOpt.hasValue() || *bpmOpt <= 0.0 || currentSampleRate <= 0.0)
        return;

    const bool isPlayingNow = position->getIsPlaying();
    const bool isOneShot = oneShot.load (std::memory_order_relaxed) != 0;
    const bool jumped = jumpDetector.update (position, buffer.getNumSamples());

    // SequencerProcessor's transport-start / seek re-arm and its stale
    // anchor reset, see that class's DESIGN NOTEs.
    if ((! wasPlayingLastBlock || jumped) && isPlayingNow && isOneShot)
        triggerAnchorPpq = *ppqOpt;
    if (wasOneShotLastBlock && ! isOneShot)
        triggerAnchorPpq = 0.0;

    wasPlayingLastBlock = isPlayingNow;
    wasOneShotLastBlock = isOneShot;

    const bool patternChanged = patterns.acquireLatest();
    const auto& pattern = patterns.readBuffer();

    if (patternChanged || releaseAllOnNextBlock)
    {
        releaseAll (midiOut, 0);
        releaseAllOnNextBlock = false;
    }

    if (jumped)
        releaseAll (midiOut, 0);

    const int numSamples = buffer.getNumSamples();

    if (! isPlayingNow)
    {
        // A trigger while stopped is ignored outright.
        releaseAll (midiOut, 0);
        liveAnchorPpq.store (triggerAnchorPpq, std::memory_order_relaxed);
        return;
    }

    const double samplesPerBeat = (60.0 / *bpmOpt) * currentSampleRate;
    const double blockBeats = static_cast<double> (numSamples) / samplesPerBeat;
    const double lengthBeats = pattern.lengthBeats;

    scratchOutput.clear();

    if (triggerFired)
    {
        releaseAll (scratchOutput, juce::jlimit (0, juce::jmax (0, numSamples - 1), triggerSampleOffset));
        triggerAnchorPpq = *ppqOpt + (double) triggerSampleOffset / samplesPerBeat;
    }

    const double stepBeats = stepBeatsForRate (rateDivisionIndex.load (std::memory_order_relaxed));
    const double swingBeats = (double) swing.load (std::memory_order_relaxed) * 0.5 * stepBeats;

    const auto samplesOpt = position->getTimeInSamples();
    const auto mapped = tempoMapBlockPpq (playHead, *position, numSamples);
    const double blockSpanBeats = mapped ? mapped->end - mapped->start
        : samplesOpt.hasValue()
        ? (static_cast<double> (*samplesOpt + static_cast<juce::int64> (numSamples)) / currentSampleRate * (*bpmOpt) / 60.0)
          - (static_cast<double> (*samplesOpt) / currentSampleRate * (*bpmOpt) / 60.0)
        : blockBeats;

    struct Window { double beatStart, beatEnd; int sampleOffset; };
    std::array<Window, 2> windows;
    int numWindows = 0;
    int oneShotForcedOffSample = -1;

    if (isOneShot)
    {
        const double beatsSincePass = *ppqOpt - triggerAnchorPpq;

        if (beatsSincePass >= lengthBeats)
        {
            releaseAll (scratchOutput, 0);
        }
        else
        {
            windows[(size_t) numWindows++] = { beatsSincePass, juce::jmin (beatsSincePass + blockSpanBeats, lengthBeats), 0 };

            if (beatsSincePass + blockSpanBeats > lengthBeats)
                oneShotForcedOffSample = juce::jlimit (0, numSamples - 1,
                    (int) std::lround ((lengthBeats - beatsSincePass) * samplesPerBeat));
        }
    }
    else
    {
        double blockStartBeat = std::fmod (*ppqOpt - triggerAnchorPpq, lengthBeats);
        if (blockStartBeat < 0.0)
            blockStartBeat += lengthBeats;

        if (blockStartBeat + blockSpanBeats <= lengthBeats)
        {
            windows[(size_t) numWindows++] = { blockStartBeat, blockStartBeat + blockSpanBeats, 0 };
        }
        else
        {
            const double firstBeats = lengthBeats - blockStartBeat;
            const int firstSamples = static_cast<int> (std::lround (firstBeats * samplesPerBeat));
            windows[(size_t) numWindows++] = { blockStartBeat, lengthBeats, 0 };
            windows[(size_t) numWindows++] = { 0.0, blockSpanBeats - firstBeats, firstSamples };
        }
    }

    int numEvents = 0;
    const int capacity = static_cast<int> (events.size());

    for (int w = 0; w < numWindows; ++w)
    {
        const auto& win = windows[(size_t) w];

        for (int i = 0; i < pattern.count && numEvents < capacity - 2; ++i)
        {
            const auto& note = pattern.notes[(size_t) i];
            if (note.pitch < firstNote || note.pitch >= firstNote + numLanes)
                continue;

            // Swing: odd steps start (and end) late, see the class comment.
            const auto stepIndex = (long long) std::llround (note.startBeat / stepBeats);
            const double delay = (stepIndex & 1) != 0 ? swingBeats : 0.0;
            const double start = juce::jmin (note.startBeat + delay, lengthBeats);
            const bool audible = juce::MidiMessage::floatValueToMidiByte (note.velocity) > 0;

            if (audible && start >= win.beatStart && start < win.beatEnd)
            {
                const int offset = win.sampleOffset
                                  + static_cast<int> (std::lround ((start - win.beatStart) * samplesPerBeat));
                events[(size_t) numEvents++] = { juce::jlimit (0, numSamples - 1, offset), true, note.pitch,
                                                 juce::jlimit (0.0f, 1.0f, note.velocity), i };

                // Never past the pattern length, and never at the hit's own
                // start, which would sort the off before the on.
                const double minEnd = start + juce::jmin (0.01 * stepBeats, lengthBeats - start);
                lockedNoteEnd[(size_t) i] = juce::jlimit (minEnd, lengthBeats, start + note.lengthBeats);
            }

            const double noteEndRaw = lockedNoteEnd[(size_t) i];
            const double noteEnd = noteEndRaw >= lengthBeats ? noteEndRaw - lengthBeats : noteEndRaw;

            if (noteEnd >= win.beatStart && noteEnd < win.beatEnd)
            {
                const int offset = win.sampleOffset
                                  + static_cast<int> (std::lround ((noteEnd - win.beatStart) * samplesPerBeat));
                events[(size_t) numEvents++] = { juce::jlimit (0, numSamples - 1, offset), false, note.pitch, 0.0f, i };
            }
        }
    }

    std::stable_sort (events.begin(), events.begin() + numEvents,
                       [] (const Event& a, const Event& b)
                       {
                           if (a.sampleOffset != b.sampleOffset)
                               return a.sampleOffset < b.sampleOffset;
                           return (! a.noteOn) && b.noteOn;
                       });

    // PianoRollProcessor's ownership walk.
    for (int n = 0; n < numEvents; ++n)
    {
        const auto& e = events[(size_t) n];

        if (e.noteOn)
        {
            if (soundingNoteIndex[(size_t) e.pitch] != -1)
                scratchOutput.addEvent (juce::MidiMessage::noteOff (1, e.pitch), e.sampleOffset);

            scratchOutput.addEvent (juce::MidiMessage::noteOn (1, e.pitch, e.velocity), e.sampleOffset);
            soundingNoteIndex[(size_t) e.pitch] = e.noteIndex;
        }
        else if (soundingNoteIndex[(size_t) e.pitch] == e.noteIndex)
        {
            scratchOutput.addEvent (juce::MidiMessage::noteOff (1, e.pitch), e.sampleOffset);
            soundingNoteIndex[(size_t) e.pitch] = -1;
        }
    }

    if (oneShotForcedOffSample >= 0)
        releaseAll (scratchOutput, oneShotForcedOffSample);

    midiOut.addEvents (scratchOutput, 0, -1, 0);
    liveAnchorPpq.store (triggerAnchorPpq, std::memory_order_relaxed);
}

} // namespace loom
