#include "LooperProcessor.h"
#include "BlockPpq.h"
#include "../Graph/TransportState.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
    constexpr int layerTableSize = 65536;
    constexpr uint16_t maxLayer = 65535;
    constexpr double gateSeconds = 0.005;
    constexpr double seamSeconds = 0.005;
    constexpr int maxBarsPerBlock = 8;

    // Bar lines are 4 beats apart unless the song's meter map says
    // otherwise, the same reading findGridCrossing (BlockPpq.h) uses.
    bool isBarLine (const juce::AudioPlayHead* playHead, double beat) noexcept
    {
        if (const auto* transport = dynamic_cast<const TransportState*> (playHead))
        {
            const auto& map = transport->getActiveTempoMap();
            if (! map.hasUniformBars (4.0))
                return std::abs (map.barAt (beat, 1.0e-9).startBeat - beat) < 1.0e-6;
        }

        const double r = std::fmod (beat, 4.0);
        return r < 1.0e-6 || 4.0 - r < 1.0e-6;
    }
}

LooperProcessor::LooperProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Audio In", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Audio Out", juce::AudioChannelSet::stereo(), true))
{
    discardedLayer.assign ((size_t) layerTableSize, 0);
}

void LooperProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    const double newRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    const int blockSize = juce::jmax (1, samplesPerBlock);

    level.prepare (newRate, blockSize);
    feedback.prepare (newRate, blockSize);
    thruGain.reset (newRate, 0.02);
    playGate.reset (newRate, gateSeconds);
    dubGate.reset (newRate, gateSeconds);
    inputScratch.setSize (2, blockSize, false, false, true);

    // Keep the loop across a re-prepare at the same rate: a graph rebuild
    // must not wipe a take mid-performance.
    const int newCapacity = (int) std::ceil (maxLoopSeconds * newRate);
    if (newRate != currentSampleRate || newCapacity != capacity)
    {
        currentSampleRate = newRate;
        capacity = newCapacity;
        loop.setSize (2, capacity);
        loop.clear();
        previous.setSize (2, capacity);
        previous.clear();
        layerOf.assign ((size_t) capacity, 0);
        clearLoop();
    }

    jumpDetector.reset();
    wasPlaying = false;
    publish();
}

void LooperProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case modeParamId:     modeChoice.store (std::lround (value) != 0 ? 1 : 0, std::memory_order_relaxed); break;
        case lengthParamId:
            lengthBeats.store (juce::jlimit (0.0, maxLengthBeats, std::round ((double) value / lengthStepBeats) * lengthStepBeats),
                               std::memory_order_relaxed);
            break;
        case levelParamId:    level.setTargetDecibels (value, levelRange); break;
        case feedbackParamId: feedback.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case thruParamId:     thruGain.setTargetValue (value >= 0.5f ? 1.0f : 0.0f); break;

        // Every positive write is one press. ProjectController::previewParam
        // writes 0 straight back, so a mapping that only ever sends note-ons
        // still fires on each one; a release (0) is ignored.
        case recordActionParamId: if (value > 0.0f) queueAction (Action::record); break;
        case playActionParamId:   if (value > 0.0f) queueAction (Action::playStop); break;
        case undoActionParamId:   if (value > 0.0f) queueAction (Action::undo); break;
        case clearActionParamId:  if (value > 0.0f) queueAction (Action::clear); break;
        default: break;
    }
}

void LooperProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == levelParamId)
        level.pushRampDecibels (values, numSamples, levelRange);
    else if (paramId == feedbackParamId)
        feedback.pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void LooperProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == levelParamId)
        level.setModulationMode (mode);
    else if (paramId == feedbackParamId)
        feedback.setModulationMode (mode);
}

void LooperProcessor::queueAction (Action action) noexcept
{
    // A full queue drops the press: 64 unread presses means the audio
    // thread is not running, and replaying them later would be wrong anyway.
    actionFifo.write (1).forEach ([this, action] (int index) { actionSlots[(size_t) index] = action; });
}

void LooperProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    if (capacity == 0 || numSamples > inputScratch.getNumSamples())
    {
        jassert (capacity == 0);   // a block larger than prepareToPlay promised
        buffer.clear();
        return;
    }

    auto in = getBusBuffer (buffer, true, 0);
    for (int ch = 0; ch < 2; ++ch)
    {
        if (in.getNumChannels() > ch)
            inputScratch.copyFrom (ch, 0, in, ch, 0, numSamples);
        else
            inputScratch.clear (ch, 0, numSamples);
    }

    // --- transport ---
    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                              : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    const bool jumped = jumpDetector.update (position, numSamples);

    BlockClock clock;
    double endBeat = 0.0;
    if (position.hasValue())
    {
        clock.playing = position->getIsPlaying();
        const auto bpmOpt = position->getBpm();
        const double bpm = (bpmOpt.hasValue() && *bpmOpt > 0.0) ? *bpmOpt : 120.0;
        const auto samplesOpt = position->getTimeInSamples();
        const auto ppqOpt = position->getPpqPosition();

        // Both ends from the absolute sample position, exactly as
        // ResamplerCaptureProcessor does, so consecutive blocks telescope.
        const auto mapped = clock.playing ? tempoMapBlockPpq (playHead, *position, numSamples) : std::nullopt;
        if (mapped)
        {
            clock.startBeat = mapped->start;
            endBeat = mapped->end;
        }
        else if (samplesOpt.hasValue())
        {
            clock.startBeat = (double) *samplesOpt / currentSampleRate * bpm / 60.0;
            endBeat = (double) (*samplesOpt + numSamples) / currentSampleRate * bpm / 60.0;
        }
        else
        {
            clock.startBeat = ppqOpt.hasValue() ? *ppqOpt : 0.0;
            endBeat = clock.startBeat + (double) numSamples / currentSampleRate * bpm / 60.0;
        }

        if (clock.playing)
            clock.beatsPerSample = (endBeat - clock.startBeat) / (double) numSamples;
        else
            endBeat = clock.startBeat;
    }

    // A Sync take cannot outlive the transport: there is no bar line to end
    // it on. A waiting take keeps waiting for the next Play.
    if (! clock.playing && wasPlaying && state == State::recording && synced)
        clearLoop();

    // --- queued presses from the message thread, applied at the block start ---
    // Before the bar-line check below, so Record pressed with the transport
    // stopped, then Play, starts the take on bar 1.
    {
        const int ready = actionFifo.getNumReady();
        actionFifo.read (ready).forEach ([this, &clock] (int index) { applyAction (actionSlots[(size_t) index], clock, 0); });
    }

    // Play pressed (or the play head jumped) right onto a bar line: that
    // line is the block's own start, which findGridCrossing's (start, end]
    // window below never reports.
    if (clock.playing && (! wasPlaying || jumped) && state == State::waitingToRecord
        && isBarLine (playHead, clock.startBeat))
        startRecording (true, clock.startBeat);

    wasPlaying = clock.playing;
    updateWindow();

    // --- bar lines inside this block ---
    std::array<int, maxBarsPerBlock> barOffsets {};
    int barCount = 0;
    if (clock.playing && clock.beatsPerSample > 0.0)
    {
        const auto crossing = findGridCrossing (playHead, clock.startBeat, endBeat, 4.0);
        for (int k = 0; k < crossing.count && barCount < maxBarsPerBlock; ++k)
        {
            // Up to numSamples, not numSamples - 1: a line exactly on the
            // block end belongs to the next block's first sample.
            const double beatsIn = crossing.boundaryAt (k) - clock.startBeat;
            barOffsets[(size_t) barCount++] = juce::jlimit (0, numSamples, (int) std::lround (beatsIn / clock.beatsPerSample));
        }
    }

    level.beginBlock();
    feedback.beginBlock();

    float* outL = buffer.getNumChannels() > 0 ? buffer.getWritePointer (0) : nullptr;
    float* outR = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;

    // Render between events. At one offset, a press is handled before the
    // bar line, so Record pressed exactly on a line starts (or ends) the
    // Sync take on that line instead of a bar later. A fixed-length take's
    // end comes last, and is recomputed each pass since a take can start
    // inside this block.
    int pos = 0;
    int barIndex = 0;
    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();

    for (;;)
    {
        const int nextMidi = midiIt != midiEnd ? juce::jlimit (0, numSamples, (*midiIt).samplePosition) : numSamples + 1;
        const int nextBar = barIndex < barCount ? barOffsets[(size_t) barIndex] : numSamples + 1;
        const int nextEnd = fixedEndOffset (pos, clock, numSamples);
        const int next = juce::jmin (nextMidi, nextBar, nextEnd, numSamples);

        if (next > pos)
        {
            renderSegment (pos, next, clock, outL, outR);
            pos = next;
        }

        if (nextMidi <= nextBar && nextMidi <= nextEnd && nextMidi <= numSamples)
        {
            const auto message = (*midiIt).getMessage();
            ++midiIt;

            if (message.isNoteOn())
            {
                switch (message.getNoteNumber() % 12)
                {
                    case 0: applyAction (Action::record, clock, nextMidi); break;
                    case 1: applyAction (Action::playStop, clock, nextMidi); break;
                    case 2: applyAction (Action::undo, clock, nextMidi); break;
                    case 3: applyAction (Action::clear, clock, nextMidi); break;
                    default: break;
                }
            }
            continue;
        }

        if (nextBar <= nextEnd && nextBar <= numSamples)
        {
            ++barIndex;
            onBarLine (clock.startBeat + (double) nextBar * clock.beatsPerSample);
            continue;
        }

        if (nextEnd <= numSamples)
        {
            finishRecording();
            continue;
        }

        break;
    }

    publish();
}

int LooperProcessor::fixedEndOffset (int pos, const BlockClock& clock, int numSamples) noexcept
{
    const int none = numSamples + 1;
    if (state != State::recording || ! synced || clock.beatsPerSample <= 0.0)
        return none;

    // Length is re-read every pass, so changing it mid-take applies to the
    // take in progress.
    targetBeats = lengthBeats.load (std::memory_order_relaxed);
    if (targetBeats <= 0.0)
        return none;

    const double samplesLeft = (targetBeats - recordedBeats) / clock.beatsPerSample;

    // Shortened below what is already recorded: end on the next bar line,
    // as a stop press would, rather than at an arbitrary point.
    if (samplesLeft < -0.5)
    {
        stopPending = true;
        return none;
    }

    return pos + juce::jmax (0, (int) std::lround (samplesLeft));
}

bool LooperProcessor::loopAudible (const BlockClock& clock) const noexcept
{
    return (state == State::playing || state == State::overdubbing) && loopLength > 0
        && (! synced || clock.playing);
}

void LooperProcessor::renderSegment (int start, int end, const BlockClock& clock, float* outL, float* outR) noexcept
{
    const float* inL = inputScratch.getReadPointer (0);
    const float* inR = inputScratch.getReadPointer (1);

    // A pass's head fade lasts the seam's few ms, in beats at this tempo.
    const double fadeBeats = seamSeconds * currentSampleRate * clock.beatsPerSample;
    const int windowFadeLength = juce::jmax (1, (int) std::lround (seamSeconds * currentSampleRate));

    for (int i = start; i < end; ++i)
    {
        const float thru = thruGain.getNextValue();
        const float lvl = level.getNextValue();
        const float fb = feedback.getNextValue();

        float l = inL[i] * thru;
        float r = inR[i] * thru;

        // Seam crossfade, the few ms right after a take ends: the loop's head
        // fades from the live input (the take's natural continuation) into
        // what was recorded there, so the wrap from the last sample back to
        // the first is continuous instead of a click. Runs whether or not
        // the loop is playing, ahead of the read below.
        if (seamPos >= 0 && state != State::recording)
        {
            const float w = (float) seamPos / (float) seamLength;
            loop.setSample (0, seamPos, loop.getSample (0, seamPos) * w + inL[i] * (1.0f - w));
            loop.setSample (1, seamPos, loop.getSample (1, seamPos) * w + inR[i] * (1.0f - w));
            if (++seamPos >= seamLength)
                seamPos = -1;
        }

        if (state == State::recording)
        {
            if (recordPos < capacity)
            {
                loop.setSample (0, recordPos, inL[i]);
                loop.setSample (1, recordPos, inR[i]);
                layerOf[(size_t) recordPos] = 0;
                ++recordPos;
            }

            if (synced)
                recordedBeats += clock.beatsPerSample;

            if (recordPos >= capacity)
                finishRecording();
        }
        else if (loopLength > 0)
        {
            const bool audible = loopAudible (clock);
            playGate.setTargetValue (audible ? 1.0f : 0.0f);

            if (audible || playGate.isSmoothing())
            {
                const float gate = playGate.getNextValue();
                int index = playPos;
                float loopL, loopR;
                if (synced)
                {
                    const double beat = clock.startBeat + (double) i * clock.beatsPerSample;
                    const auto tap = syncTapAt (beat, windowBeats, fadeBeats);
                    index = tap.a;
                    lastPhase = tap.phase;
                    loopL = readTap (0, tap);
                    loopR = readTap (1, tap);

                    // A Length change crossfades out of the old window.
                    if (windowFadePos >= 0)
                    {
                        const auto old = syncTapAt (beat, fadeFromWindow, fadeBeats);
                        const float w = (float) windowFadePos / (float) windowFadeLength;
                        loopL = loopL * w + readTap (0, old) * (1.0f - w);
                        loopR = loopR * w + readTap (1, old) * (1.0f - w);
                        if (++windowFadePos >= windowFadeLength)
                            windowFadePos = -1;
                    }
                }
                else
                {
                    loopL = readSample (0, index);
                    loopR = readSample (1, index);
                }
                lastReadIndex = index;

                l += loopL * lvl * gate;
                r += loopR * lvl * gate;

                // Punch in and out ramp over a few ms: both the new input
                // and the feedback's decay of what is already there, so
                // neither edge of an overdub clicks.
                dubGate.setTargetValue (state == State::overdubbing && audible ? 1.0f : 0.0f);
                const float dub = dubGate.getNextValue();
                if (dub > 0.0f && index != lastOverdubIndex)
                {
                    overdubSample (index, inL[i] * dub, inR[i] * dub, 1.0f - dub * (1.0f - fb));
                    lastOverdubIndex = index;
                }

                if (! synced && ++playPos >= loopLength)
                    playPos = 0;
            }
            else
            {
                dubGate.setCurrentAndTargetValue (0.0f);
                if (clearPending)
                    clearLoop();
            }
        }

        if (outL != nullptr) outL[i] = l;
        if (outR != nullptr) outR[i] = r;
    }
}

LooperProcessor::SyncTap LooperProcessor::syncTapAt (double beat, double window, double fadeBeats) const noexcept
{
    double phase = std::fmod (beat - anchorBeat, window);
    if (phase < 0.0)
        phase += window;

    SyncTap tap;
    tap.a = takeIndexAtBeat (phase);
    tap.b = tap.a;
    tap.phase = phase / window;

    // The head of a pass fades in from where the last pass was cut, unless
    // the window holds whole takes and the cut is the take's own seam.
    const double fade = juce::jmin (fadeBeats, window * 0.5);
    if (fade > 0.0 && phase < fade)
    {
        const double cut = std::fmod (window, loopBeats);
        if (cut > 1.0e-6 && loopBeats - cut > 1.0e-6)
        {
            tap.b = takeIndexAtBeat (phase + window);
            tap.weightA = (float) (phase / fade);
        }
    }
    return tap;
}

int LooperProcessor::takeIndexAtBeat (double beatsIntoTake) const noexcept
{
    const double phase = std::fmod (beatsIntoTake, loopBeats);

    // The epsilon keeps a beat that lands an ulp short of a sample on that
    // sample, not the one before it.
    const auto index = (int) std::floor (phase / loopBeats * (double) loopLength + 1.0e-6);
    return juce::jlimit (0, loopLength - 1, index);
}

float LooperProcessor::readTap (int channel, const SyncTap& tap) const noexcept
{
    const float a = readSample (channel, tap.a);
    return tap.b == tap.a ? a : a * tap.weightA + readSample (channel, tap.b) * (1.0f - tap.weightA);
}

double LooperProcessor::requestedWindowBeats() const noexcept
{
    const double length = lengthBeats.load (std::memory_order_relaxed);
    return length > 0.0 ? length : loopBeats;
}

void LooperProcessor::updateWindow() noexcept
{
    if (! synced || loopLength == 0 || loopBeats <= 0.0)
        return;

    const double requested = requestedWindowBeats();
    if (std::abs (requested - windowBeats) < 1.0e-9)
        return;

    // A silent loop just jumps; a sounding one fades out of the old window.
    // A change during a fade keeps fading out of the older one.
    if (playGate.getCurrentValue() > 0.0f && windowFadePos < 0)
    {
        fadeFromWindow = windowBeats;
        windowFadePos = 0;
    }
    windowBeats = requested;
}

float LooperProcessor::readSample (int channel, int index) const noexcept
{
    const auto layer = layerOf[(size_t) index];
    const bool usePrevious = layer != 0 && (discardedLayer[layer] != 0 || (undone && layer == currentLayer));
    return usePrevious ? previous.getSample (channel, index) : loop.getSample (channel, index);
}

void LooperProcessor::overdubSample (int index, float inL, float inR, float fb) noexcept
{
    if (layerOf[(size_t) index] != currentLayer)
    {
        // First touch by this layer: save what the sample sounds like now,
        // which is what undo brings back, and make it the base to add onto.
        for (int ch = 0; ch < 2; ++ch)
        {
            const float resolved = readSample (ch, index);
            previous.setSample (ch, index, resolved);
            loop.setSample (ch, index, resolved);
        }
        layerOf[(size_t) index] = currentLayer;
    }

    loop.setSample (0, index, loop.getSample (0, index) * fb + inL);
    loop.setSample (1, index, loop.getSample (1, index) * fb + inR);
}

void LooperProcessor::applyAction (Action action, const BlockClock& clock, int offset) noexcept
{
    // A press during a clear's fade-out finishes the clear first.
    if (clearPending)
        clearLoop();

    switch (action)
    {
        case Action::record:
            switch (state)
            {
                case State::empty:
                    if (modeChoice.load (std::memory_order_relaxed) != 0)
                        state = State::waitingToRecord;
                    else
                        startRecording (false, clock.startBeat + (double) offset * clock.beatsPerSample);
                    break;

                case State::waitingToRecord:
                    clearLoop();
                    break;

                case State::recording:
                    afterRecord = State::playing;
                    if (synced)
                        stopPending = true;
                    else
                        finishRecording();
                    break;

                case State::playing:
                    beginLayer();
                    state = State::overdubbing;
                    break;

                case State::overdubbing:
                    state = State::playing;
                    break;

                case State::stopped:
                    beginLayer();
                    if (! synced)
                        playPos = 0;
                    state = State::overdubbing;
                    break;
            }
            break;

        case Action::playStop:
            switch (state)
            {
                case State::empty:
                    break;

                case State::waitingToRecord:
                    clearLoop();
                    break;

                case State::recording:
                    afterRecord = State::stopped;
                    if (synced)
                        stopPending = true;
                    else
                        finishRecording();
                    break;

                case State::playing:
                case State::overdubbing:
                    state = State::stopped;
                    break;

                case State::stopped:
                    if (! synced)
                        playPos = 0;
                    state = State::playing;
                    break;
            }
            break;

        case Action::undo:
            if (state == State::waitingToRecord || state == State::recording)
            {
                clearLoop();
            }
            else if (state != State::empty && currentLayer > 0)
            {
                if (state == State::overdubbing)
                    state = State::playing;
                undone = ! undone;
                dubGate.setCurrentAndTargetValue (0.0f);
            }
            break;

        case Action::clear:
            requestClear();
            break;
    }
}

void LooperProcessor::onBarLine (double beat) noexcept
{
    if (state == State::waitingToRecord)
    {
        startRecording (true, beat);
        return;
    }

    // A fixed Length ends in fixedEndOffset; a stop press waits for a bar.
    if (state == State::recording && synced && stopPending)
        finishRecording();
}

void LooperProcessor::startRecording (bool isSynced, double startBeat) noexcept
{
    clearLoop();
    state = State::recording;
    synced = isSynced;
    anchorBeat = startBeat;
    targetBeats = isSynced ? lengthBeats.load (std::memory_order_relaxed) : 0.0;
}

void LooperProcessor::finishRecording() noexcept
{
    stopPending = false;
    loopLength = recordPos;

    if (synced)
        loopBeats = std::round (recordedBeats * 960.0) / 960.0;

    if (loopLength == 0 || (synced && loopBeats <= 0.0))
    {
        clearLoop();
        return;
    }

    playPos = 0;
    lastReadIndex = 0;
    lastPhase = 0.0;
    windowBeats = synced ? requestedWindowBeats() : 0.0;
    windowFadePos = -1;
    seamLength = juce::jmin ((int) std::lround (seamSeconds * currentSampleRate), loopLength / 2);
    seamPos = seamLength > 0 ? 0 : -1;
    state = afterRecord;
}

void LooperProcessor::beginLayer() noexcept
{
    lastOverdubIndex = -1;
    seamPos = -1;   // an overdub this early owns the head from here on

    // Out of layer ids (65535 overdubs since the last clear): keep writing
    // into the last one, so undo then reverts everything since it began.
    if (currentLayer == maxLayer)
    {
        undone = false;
        return;
    }

    // Overdubbing over an undone layer throws it away for good.
    if (undone)
    {
        discardedLayer[currentLayer] = 1;
        undone = false;
    }

    ++currentLayer;
}

void LooperProcessor::clearLoop() noexcept
{
    state = State::empty;
    loopLength = 0;
    recordPos = 0;
    playPos = 0;
    lastReadIndex = 0;
    lastOverdubIndex = -1;
    synced = false;
    anchorBeat = 0.0;
    loopBeats = 0.0;
    windowBeats = 0.0;
    windowFadePos = -1;
    lastPhase = 0.0;
    recordedBeats = 0.0;
    targetBeats = 0.0;
    stopPending = false;
    afterRecord = State::playing;
    currentLayer = 0;
    undone = false;
    clearPending = false;
    seamPos = -1;
    dubGate.setCurrentAndTargetValue (0.0f);
    std::fill (discardedLayer.begin(), discardedLayer.end(), uint8_t { 0 });
    playGate.setCurrentAndTargetValue (0.0f);
}

void LooperProcessor::requestClear() noexcept
{
    // Fade a sounding loop out before dropping it, so Clear does not click.
    if (loopLength > 0 && playGate.getCurrentValue() > 0.0f)
    {
        clearPending = true;
        state = State::stopped;
        return;
    }

    clearLoop();
}

void LooperProcessor::publish() noexcept
{
    const bool recording = state == State::recording;
    const double rate = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;

    publishedState.store (static_cast<int> (state), std::memory_order_relaxed);
    // While a fixed-length Sync take records, the position is its progress.
    float positionNow = 0.0f;
    if (recording)
        positionNow = synced && targetBeats > 0.0 ? (float) juce::jlimit (0.0, 1.0, recordedBeats / targetBeats) : 0.0f;
    else if (loopLength > 0)
        positionNow = synced ? (float) lastPhase : (float) lastReadIndex / (float) loopLength;
    publishedPosition.store (positionNow, std::memory_order_relaxed);
    publishedTargetBeats.store (synced && recording ? (float) targetBeats : 0.0f, std::memory_order_relaxed);
    publishedLengthSeconds.store ((float) ((recording ? recordPos : loopLength) / rate), std::memory_order_relaxed);
    publishedLengthBeats.store (synced ? (float) (recording ? recordedBeats : windowBeats) : 0.0f, std::memory_order_relaxed);
    publishedCanUndo.store (loopLength > 0 && currentLayer > 0 && ! undone, std::memory_order_relaxed);
    publishedCanRedo.store (loopLength > 0 && undone, std::memory_order_relaxed);
    publishedSynced.store (synced, std::memory_order_relaxed);
    publishedStopPending.store (stopPending, std::memory_order_relaxed);
}

} // namespace loom
