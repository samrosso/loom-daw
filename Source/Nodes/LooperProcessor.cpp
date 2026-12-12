#include "LooperProcessor.h"
#include "BlockPpq.h"
#include "../Graph/TransportState.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace loom
{

namespace
{
    constexpr int layerTableSize = 65536;
    constexpr uint16_t maxLayer = 65535;
    constexpr double gateSeconds = 0.005;
    constexpr double seamSeconds = 0.005;
    constexpr int maxBarsPerBlock = 8;

    // 4-beat bars unless the meter map says otherwise.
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

    float resolvedSample (const LooperTake& take, int channel, int index) noexcept
    {
        const auto layer = take.layerOf[(size_t) index];
        const bool usePrevious = layer != 0
                                 && (take.discardedLayer[layer] != 0 || (take.undone && layer == take.currentLayer));
        return usePrevious ? take.previous.getSample (channel, index) : take.loop.getSample (channel, index);
    }

    // Blackman-windowed sinc. Reads wrap, since the source loops.
    void resampleLooped (const juce::AudioBuffer<float>& source, int sourceLength, double ratio,
                         juce::AudioBuffer<float>& dest, int destLength)
    {
        constexpr double halfTaps = 16.0;
        const double cutoff = juce::jmin (1.0, ratio);
        const double halfWidth = halfTaps / cutoff;
        const int reach = (int) std::ceil (halfWidth);

        for (int ch = 0; ch < 2; ++ch)
        {
            const float* in = source.getReadPointer (ch);
            float* out = dest.getWritePointer (ch);
            for (int j = 0; j < destLength; ++j)
            {
                const double t = (double) j / ratio;
                const double base = std::floor (t);
                const double frac = t - base;
                double sum = 0.0;
                for (int k = 1 - reach; k <= reach; ++k)
                {
                    const double x = (double) k - frac;
                    if (std::abs (x) >= halfWidth)
                        continue;

                    const double arg = juce::MathConstants<double>::pi * cutoff * x;
                    const double sinc = std::abs (arg) < 1.0e-12 ? 1.0 : std::sin (arg) / arg;
                    const double phase = juce::MathConstants<double>::pi * x / halfWidth;
                    const double window = 0.42 + 0.5 * std::cos (phase) + 0.08 * std::cos (2.0 * phase);
                    const int index = (((int) base + k) % sourceLength + sourceLength) % sourceLength;
                    sum += (double) in[index] * cutoff * sinc * window;
                }
                out[j] = (float) sum;
            }
        }
    }
}

LooperProcessor::LooperProcessor()
    : NodeProcessorBase (BusesProperties()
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

    if (stashHeld && (! isNonRealtime() || newRate == stash.takeRate))
        restoreLiveTake();

    // A graph rebuild must not wipe the loop.
    // Nor an offline render at another rate.
    const int newCapacity = (int) std::ceil (maxLoopSeconds * newRate);
    if (isNonRealtime() && capacity != 0 && newRate != takeRate)
    {
        stashLiveTake (newRate);
    }
    else if (newRate != takeRate || newCapacity != capacity)
    {
        takeRate = newRate;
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

        // Every positive write is one press. 0 is ignored.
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
    // Full queue drops presses: audio isn't running.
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

        // Absolute sample position, so blocks telescope.
        const auto mapped = clock.playing ? tempoMapBlockPpq (playHead, *position, numSamples) : std::nullopt;
        if (mapped)
        {
            clock.startBeat = mapped->start;
            endBeat = mapped->end;
        }
        else if (samplesOpt.hasValue())
        {
            clock.startBeat = (double) *samplesOpt / takeRate * bpm / 60.0;
            endBeat = (double) (*samplesOpt + numSamples) / takeRate * bpm / 60.0;
        }
        else
        {
            clock.startBeat = ppqOpt.hasValue() ? *ppqOpt : 0.0;
            endBeat = clock.startBeat + (double) numSamples / takeRate * bpm / 60.0;
        }

        if (clock.playing)
            clock.beatsPerSample = (endBeat - clock.startBeat) / (double) numSamples;
        else
            endBeat = clock.startBeat;
    }

    // A Sync take can't outlive the transport.
    if (! clock.playing && wasPlaying && state == State::recording && synced)
        clearLoop();

    // --- queued presses, applied at block start ---
    // Before the bar check, so Play starts on bar 1.
    {
        const int ready = actionFifo.getNumReady();
        actionFifo.read (ready).forEach ([this, &clock] (int index) { applyAction (actionSlots[(size_t) index], clock, 0); });
    }

    // Play landing on a bar line, which crossing misses.
    if (clock.playing && (! wasPlaying || jumped) && state == State::waitingToRecord
        && isBarLine (playHead, clock.startBeat))
        startRecording (true, clock.startBeat);

    wasPlaying = clock.playing;
    updateWindow();

    // --- bar lines in this block ---
    std::array<int, maxBarsPerBlock> barOffsets {};
    int barCount = 0;
    if (clock.playing && clock.beatsPerSample > 0.0)
    {
        // A wrap onto a bar line still crosses it.
        const double fromBeat = jumped ? clock.startBeat - clock.beatsPerSample : clock.startBeat;
        const auto crossing = findGridCrossing (playHead, fromBeat, endBeat, 4.0);
        for (int k = 0; k < crossing.count && barCount < maxBarsPerBlock; ++k)
        {
            // Excludes the block end: that's next block's.
            const double beatsIn = crossing.boundaryAt (k) - clock.startBeat;
            barOffsets[(size_t) barCount++] = juce::jlimit (0, numSamples, (int) std::lround (beatsIn / clock.beatsPerSample));
        }
    }

    level.beginBlock();
    feedback.beginBlock();

    float* outL = buffer.getNumChannels() > 0 ? buffer.getWritePointer (0) : nullptr;
    float* outR = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;

    // Render between events. At equal offsets,
    // press precedes bar, so line presses count.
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

    // Re-read each pass: Length changes apply mid-take.
    targetBeats = lengthBeats.load (std::memory_order_relaxed);
    if (targetBeats <= 0.0)
        return none;

    const double samplesLeft = (targetBeats - recordedBeats) / clock.beatsPerSample;

    // Shortened below recorded: end on the next bar.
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

    // Head fade length in beats.
    const double fadeBeats = seamSeconds * takeRate * clock.beatsPerSample;
    const int windowFadeLength = juce::jmax (1, (int) std::lround (seamSeconds * takeRate));

    for (int i = start; i < end; ++i)
    {
        const float thru = thruGain.getNextValue();
        const float lvl = level.getNextValue();
        const float fb = feedback.getNextValue();

        float l = inL[i] * thru;
        float r = inR[i] * thru;

        // Seam crossfade from live input.
        // Wraps then don't click.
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

                // Punch in and out ramp, avoiding clicks.
                dubGate.setTargetValue (state == State::overdubbing && audible ? 1.0f : 0.0f);
                const float dub = dubGate.getNextValue();
                if (dub > 0.0f && index != lastOverdubIndex)
                {
                    // Faster tempo skips indices. Larger steps are jumps.
                    int count = 1;
                    if (synced && lastOverdubIndex >= 0)
                    {
                        const int step = (index - lastOverdubIndex + loopLength) % loopLength;
                        const double perSample = clock.beatsPerSample / loopBeats * (double) loopLength;
                        if (step <= (int) std::ceil (perSample) + 1)
                            count = step;
                    }
                    for (int k = count - 1; k >= 0; --k)
                        overdubSample ((index - k + loopLength) % loopLength, inL[i] * dub, inR[i] * dub,
                                       1.0f - dub * (1.0f - fb));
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

    // Pass heads fade in unless the window holds whole takes.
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

    // Epsilon keeps ulp-short beats on their sample.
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

    // Sounding loops fade from the old window.
    if (playGate.getCurrentValue() > 0.0f && windowFadePos < 0)
    {
        fadeFromWindow = windowBeats;
        windowFadePos = 0;
    }
    windowBeats = requested;
}

float LooperProcessor::readSample (int channel, int index) const noexcept
{
    return resolvedSample (*this, channel, index);
}

void LooperProcessor::stashLiveTake (double newRate)
{
    if (! stashHeld)
    {
        std::swap (static_cast<LooperTake&> (*this), stash);
        stashHeld = true;
    }

    const auto& live = stash;
    const double ratio = newRate / live.takeRate;
    const auto scaled = [ratio] (int n) { return (int) std::lround ((double) n * ratio); };

    LooperTake copy;
    copy.takeRate = newRate;
    copy.capacity = (int) std::ceil (maxLoopSeconds * newRate);
    copy.loop.setSize (2, copy.capacity);
    copy.loop.clear();
    copy.previous.setSize (2, copy.capacity);
    copy.previous.clear();
    copy.layerOf.assign ((size_t) copy.capacity, 0);
    copy.discardedLayer.assign ((size_t) layerTableSize, 0);

    copy.state = live.state;
    copy.synced = live.synced;
    copy.anchorBeat = live.anchorBeat;
    copy.loopBeats = live.loopBeats;
    copy.windowBeats = live.windowBeats;
    copy.fadeFromWindow = live.fadeFromWindow;
    copy.lastPhase = live.lastPhase;
    copy.recordedBeats = live.recordedBeats;
    copy.targetBeats = live.targetBeats;
    copy.stopPending = live.stopPending;
    copy.afterRecord = live.afterRecord;
    copy.clearPending = live.clearPending;

    copy.recordPos = juce::jmin (copy.capacity, scaled (live.recordPos));
    copy.loopLength = live.loopLength > 0 ? juce::jlimit (1, copy.capacity, scaled (live.loopLength)) : 0;
    if (copy.loopLength > 0)
    {
        copy.playPos = scaled (live.playPos) % copy.loopLength;
        copy.lastReadIndex = scaled (live.lastReadIndex) % copy.loopLength;
    }
    copy.windowFadePos = live.windowFadePos >= 0 ? scaled (live.windowFadePos) : -1;
    copy.seamLength = scaled (live.seamLength);
    copy.seamPos = live.seamPos >= 0 && copy.seamLength > 0 ? juce::jmin (scaled (live.seamPos), copy.seamLength - 1) : -1;

    // Layers flatten, so undo has nothing to restore.
    const int liveLength = live.state == State::recording ? live.recordPos : live.loopLength;
    const int length = live.state == State::recording ? copy.recordPos : copy.loopLength;
    if (liveLength > 0 && length > 0)
    {
        juce::AudioBuffer<float> resolved (2, liveLength);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < liveLength; ++i)
                resolved.setSample (ch, i, resolvedSample (live, ch, i));

        resampleLooped (resolved, liveLength, ratio, copy.loop, length);
    }

    static_cast<LooperTake&> (*this) = std::move (copy);
}

void LooperProcessor::restoreLiveTake()
{
    std::swap (static_cast<LooperTake&> (*this), stash);
    stash = LooperTake {};
    stashHeld = false;
}

void LooperProcessor::overdubSample (int index, float inL, float inR, float fb) noexcept
{
    if (layerOf[(size_t) index] != currentLayer)
    {
        // First touch saves the sample for undo.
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
    // A press mid-clear finishes the clear first.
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

    // Fixed Length uses fixedEndOffset; stops wait for bars.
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
    seamLength = juce::jmin ((int) std::lround (seamSeconds * takeRate), loopLength / 2);
    seamPos = seamLength > 0 ? 0 : -1;
    state = afterRecord;
}

void LooperProcessor::beginLayer() noexcept
{
    lastOverdubIndex = -1;
    seamPos = -1;   // an overdub this early owns the head from here on

    // Out of layer ids: reuse the last one.
    if (currentLayer == maxLayer)
    {
        undone = false;
        return;
    }

    // Overdubbing discards an undone layer.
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
    // Fade out before dropping, avoiding a click.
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
    const double rate = takeRate > 0.0 ? takeRate : 44100.0;

    publishedState.store (static_cast<int> (state), std::memory_order_relaxed);
    // Fixed Sync takes report progress.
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
