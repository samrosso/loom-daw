#include "ChordProcessor.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    constexpr std::array<int, chord::numSlots> defaultDegrees { 1, 6, 4, 5, 2, 5, 1, 1 };
    constexpr float hysteresis = 0.65f;

    // Mulberry32: seeded, so Seed repeats a humanize.
    struct Rng
    {
        uint32_t state;
        float next() noexcept
        {
            state += 0x6D2B79F5u;
            uint32_t t = state;
            t = (t ^ (t >> 15)) * (1u | t);
            t ^= t + (t ^ (t >> 7)) * (61u | t);
            return (float) ((t ^ (t >> 14)) / 4294967296.0);
        }
    };
}

std::vector<ParamDescriptor> ChordProcessor::makeParams()
{
    using namespace chord;
    std::vector<ParamDescriptor> p;
    const auto add = [&p] (uint32_t id, const char* name, float def, float lo, float hi, bool stepped, bool exposed = true)
    {
        p.push_back ({ id, name, def, { lo, hi }, exposed, std::nullopt, stepped });
    };

    add (modeParamId, "Mode", (float) Mode::Scale, 0.0f, 2.0f, true);
    add (shapeParamId, "Chord", (float) defaultShape, 0.0f, (float) numShapes - 1, true);
    add (rootParamId, "Root", 0.0f, 0.0f, 11.0f, true);
    add (scaleParamId, "Scale", 0.0f, 0.0f, (float) numChordScales - 1, true);
    add (sizeParamId, "Size", 1.0f, 0.0f, (float) numSizes - 1, true);
    add (stackParamId, "Stack", 0.0f, 0.0f, (float) numStacks - 1, true);
    add (learnMaskParamId, "Learned Shape", (float) defaultLearnMask, 0.0f, (float) maxLearnMask, true, false);
    add (inversionParamId, "Inversion", 0.0f, (float) -maxInversion, (float) maxInversion, true);
    add (voicingParamId, "Voicing", 0.0f, 0.0f, (float) numVoicings - 1, true);
    add (bassParamId, "Bass", 0.0f, 0.0f, 2.0f, true);
    add (omitParamId, "Omit", 0.0f, 0.0f, 2.0f, true);
    add (smoothParamId, "Smooth", 1.0f, 0.0f, 1.0f, true);
    add (centerParamId, "Center", 60.0f, 36.0f, 84.0f, false);
    add (inputParamId, "Input", 0.0f, 0.0f, 2.0f, true);
    add (strumParamId, "Strum", 0.0f, 0.0f, maxStrumMs, false);
    add (directionParamId, "Direction", 0.0f, 0.0f, 3.0f, true);
    add (tiltParamId, "Tilt", 0.0f, -100.0f, 100.0f, false);
    add (humanizeParamId, "Humanize", 0.0f, 0.0f, 100.0f, false);
    add (seedParamId, "Seed", 1.0f, 0.0f, 999.0f, false);
    add (progParamId, "Prog", 0.0f, 0.0f, 1.0f, true);
    add (lengthParamId, "Length", 4.0f, 1.0f, (float) numSlots, true);
    add (stepParamId, "Step", 1.0f, 1.0f, (float) numSlots, true);
    add (advanceParamId, "Advance", 0.0f, 0.0f, 3.0f, true);
    add (anchorParamId, "Anchor", 0.0f, 0.0f, 1.0f, true);
    add (onChangeParamId, "On Change", (float) OnChange::Follow, 0.0f, 2.0f, true);
    add (quantizeParamId, "Quantize", 1.0f, 0.0f, (float) numQuantize - 1, true);
    add (shiftParamId, "Shift", 0.0f, (float) -maxShift, (float) maxShift, true);
    add (registerParamId, "Register", (float) Register::Input, 0.0f, 1.0f, true);
    add (offsetParamId, "Offset", 0.0f, (float) -maxCenterOffset, (float) maxCenterOffset, false);
    add (clockFromParamId, "Clock From", (float) ClockFrom::Song, 0.0f, 1.0f, true);

    // Slots are edited by ChordNode, so not exposed.
    for (int n = 0; n < numSlots; ++n)
    {
        const auto name = [n] (const char* field) { return "Slot " + juce::String (n + 1) + " " + field; };
        const auto slot = [&] (SlotField f, const char* field, float def, float lo, float hi)
        {
            p.push_back ({ slotParamId (n, f), name (field), def, { lo, hi }, false, std::nullopt, true });
        };
        slot (slotDegree, "Degree", (float) defaultDegrees[(size_t) n], 1.0f, (float) maxDegree);
        slot (slotAlter, "Alter", 0.0f, (float) -chord::maxAlter, (float) chord::maxAlter);
        slot (slotChord, "Chord", (float) slotChordAuto, 0.0f, (float) numSlotChords - 1);
        slot (slotInversion, "Inversion", 0.0f, (float) -maxInversion, (float) maxInversion);
        slot (slotBeats, "Beats", 8.0f, 1.0f, (float) maxSlotHalves);
        slot (slotMask, "Shape", (float) defaultLearnMask, 0.0f, (float) maxLearnMask);
    }
    return p;
}

ChordProcessor::ChordProcessor()
    : NodeProcessorBase (BusesProperties()),
      sideInputs (std::make_shared<ScaleFitSideInputs>())
{
    for (const auto& param : makeParams())
    {
        values[(size_t) param.id].store (param.defaultValue, std::memory_order_relaxed);
        heldSteps[(size_t) param.id] = (int) std::lround (param.defaultValue);
    }
    applied = readSettings();
}

void ChordProcessor::notifySideInputDisconnected (uint32_t portId) noexcept
{
    if (portId == keyInPortId)
        sideInputs->resetRequested[(size_t) ScaleFitSideInputs::Key].store (true, std::memory_order_release);
}

bool ChordProcessor::takeLearnResult (LearnResult& out) noexcept
{
    const auto seq = learnSeq.load (std::memory_order_acquire);
    if (seq == learnTaken)
        return false;

    learnTaken = seq;
    out.target = learnResultTarget.load (std::memory_order_relaxed);
    out.root = learnResultRoot.load (std::memory_order_relaxed);
    out.scale = learnResultScale.load (std::memory_order_relaxed);
    out.shift = learnResultShift.load (std::memory_order_relaxed);
    out.notes.size = 0;
    const int count = juce::jlimit (0, chord::Notes::capacity, learnCount.load (std::memory_order_relaxed));
    for (int i = 0; i < count; ++i)
        out.notes.add (learnPitches[(size_t) i].load (std::memory_order_relaxed));
    return true;
}

void ChordProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId < (uint32_t) numParamIds)
        values[(size_t) paramId].store (value, std::memory_order_relaxed);
}

int ChordProcessor::stepped (uint32_t id, int lo, int hi) const noexcept
{
    return juce::jlimit (lo, hi, (int) std::lround (values[(size_t) id].load (std::memory_order_relaxed)));
}

// DESIGN NOTE: hysteresis. A value must pass a step
// boundary by 0.15. No flicker at x.5.
int ChordProcessor::quantized (uint32_t id, int lo, int hi) noexcept
{
    const float v = juce::jlimit ((float) lo, (float) hi, values[(size_t) id].load (std::memory_order_relaxed));
    auto& held = heldSteps[(size_t) id];
    if (std::abs (v - (float) held) >= hysteresis || held < lo || held > hi)
        held = juce::jlimit (lo, hi, (int) std::lround (v));
    return held;
}

chord::Settings ChordProcessor::readSettings() noexcept
{
    using namespace chord;
    Settings s;
    s.mode = static_cast<Mode> (stepped (modeParamId, 0, 2));
    s.shape = quantized (shapeParamId, 0, numShapes - 1);
    s.root = quantized (rootParamId, 0, 11);
    s.scale = stepped (scaleParamId, 0, numChordScales - 1);
    s.size = quantized (sizeParamId, 0, numSizes - 1);
    s.stack = quantized (stackParamId, 0, numStacks - 1);
    s.learnMask = stepped (learnMaskParamId, 0, maxLearnMask);
    s.inversion = quantized (inversionParamId, -maxInversion, maxInversion);
    s.voicing = static_cast<Voicing> (quantized (voicingParamId, 0, numVoicings - 1));
    s.bass = stepped (bassParamId, 0, 2);
    s.omit = stepped (omitParamId, 0, 2);
    s.smooth = stepped (smoothParamId, 0, 1) != 0;
    s.reg = static_cast<Register> (stepped (registerParamId, 0, 1));
    s.center = quantized (centerParamId, 36, 84);
    s.offset = quantized (offsetParamId, -maxCenterOffset, maxCenterOffset);
    s.prog = stepped (progParamId, 0, 1) != 0;
    s.length = stepped (lengthParamId, 1, numSlots);
    s.step = quantized (stepParamId, 1, numSlots);
    s.advance = static_cast<Advance> (stepped (advanceParamId, 0, 3));
    s.anchorInput = stepped (anchorParamId, 0, 1) != 0;
    s.shift = quantized (shiftParamId, -maxShift, maxShift);
    for (int n = 0; n < numSlots; ++n)
    {
        auto& slot = s.slots[(size_t) n];
        slot.degree = stepped (slotParamId (n, slotDegree), 1, maxDegree);
        slot.alter = stepped (slotParamId (n, slotAlter), -chord::maxAlter, chord::maxAlter);
        slot.chord = stepped (slotParamId (n, slotChord), 0, numSlotChords - 1);
        slot.inversion = stepped (slotParamId (n, slotInversion), -maxInversion, maxInversion);
        slot.halves = stepped (slotParamId (n, slotBeats), 1, maxSlotHalves);
        slot.mask = stepped (slotParamId (n, slotMask), 0, maxLearnMask);
    }
    return s;
}

ChordProcessor::Feel ChordProcessor::readFeel() const noexcept
{
    const auto f = [this] (uint32_t id) { return values[(size_t) id].load (std::memory_order_relaxed); };
    Feel out;
    out.clockFrom = static_cast<chord::ClockFrom> (stepped (clockFromParamId, 0, 1));
    out.strumMs = juce::jlimit (0.0f, maxStrumMs, f (strumParamId));
    out.direction = static_cast<chord::Direction> (stepped (directionParamId, 0, 3));
    out.tilt = juce::jlimit (-100.0f, 100.0f, f (tiltParamId));
    out.humanize = juce::jlimit (0.0f, 100.0f, f (humanizeParamId));
    out.seed = stepped (seedParamId, 0, 999);
    out.input = static_cast<chord::InputMode> (stepped (inputParamId, 0, 2));
    out.onChange = static_cast<chord::OnChange> (stepped (onChangeParamId, 0, 2));
    out.quantize = stepped (quantizeParamId, 0, chord::numQuantize - 1);
    return out;
}

void ChordProcessor::readClock (int numSamples) noexcept
{
    juce::ignoreUnused (numSamples);
    clock = {};
    double bpm = 120.0;
    bool hasPpq = false;
    if (auto* head = getPlayHead())
    {
        if (const auto position = head->getPosition(); position.hasValue())
        {
            if (const auto b = position->getBpm(); b.hasValue() && *b > 0.0)
                bpm = juce::jlimit (1.0, 999.0, *b);
            if (const auto ppq = position->getPpqPosition(); ppq.hasValue())
            {
                hasPpq = true;
                clock.beat0 = *ppq;
            }
            if (const auto bar = position->getPpqPositionOfLastBarStart(); bar.hasValue())
                clock.barStart = *bar;
            if (const auto sig = position->getTimeSignature(); sig.hasValue() && sig->denominator > 0)
                clock.barBeats = sig->numerator * 4.0 / sig->denominator;
            clock.playing = hasPpq && position->getIsPlaying();
        }
    }
    clock.beatsPerSample = clock.playing ? bpm / 60.0 / sampleRate : 0.0;
    if (clock.barBeats <= 0.0)
        clock.barBeats = 4.0;
}

double ChordProcessor::beatAt (int sample) const noexcept
{
    return clock.beat0 + sample * clock.beatsPerSample;
}

double ChordProcessor::slotOrigin() const noexcept
{
    return feel.clockFrom == chord::ClockFrom::Play ? playOrigin : 0.0;
}

int ChordProcessor::heldKeyRoot() const noexcept
{
    for (int p = 0; p < 128; ++p)
        if (keyHeld[(size_t) p] > 0)
            return p % 12;
    return -1;
}

int ChordProcessor::slotFor (const chord::Settings& s, const chord::Key& key, int pitch, int noteIndex, double beats) const noexcept
{
    return chord::slotIndex (s, key, pitch, { noteIndex, beats });
}

void ChordProcessor::prepareToPlay (double newSampleRate, int)
{
    sampleRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;
    scratch.ensureSize ((size_t) scratchBytes);
    resetAll();
}

void ChordProcessor::resetAll() noexcept
{
    for (auto& channel : voices)
        channel.fill ({});
    for (auto& channel : refCount)
        channel.fill (0);
    queueCount = 0;
    orderCount = 0;
    heldCount = 0;
    keyHeld.fill (0);
    noteCounter = -1;
    strikeCounter = 0;
    strokeCounter = 0;
    capture.size = 0;
    captureHeld = 0;
    lastChord.size = 0;
    changePending = false;
    appliedClockSlot = -1;
    wasPlaying = false;
}

// --- output bookkeeping ---

void ChordProcessor::acquire (int channel, int pitch, int velocity, int sample)
{
    auto& count = refCount[(size_t) channel][(size_t) pitch];
    if (count < 255 && count++ == 0)
        scratch.addEvent (juce::MidiMessage::noteOn (channel + 1, pitch, (juce::uint8) juce::jlimit (1, 127, velocity)), sample);
}

void ChordProcessor::releasePitch (int channel, int pitch, int sample)
{
    auto& count = refCount[(size_t) channel][(size_t) pitch];
    if (count == 0)
        return;
    if (--count == 0)
        scratch.addEvent (juce::MidiMessage::noteOff (channel + 1, pitch, (juce::uint8) 0), sample);
}

namespace
{
    template <size_t N>
    void listRemove (std::array<int, N>& list, int& count, int owner) noexcept
    {
        for (int i = 0; i < count; ++i)
            if (list[(size_t) i] == owner)
            {
                std::copy (list.begin() + i + 1, list.begin() + count, list.begin() + i);
                --count;
                return;
            }
    }

    template <size_t N>
    void listAdd (std::array<int, N>& list, int& count, int owner) noexcept
    {
        listRemove (list, count, owner);
        if (count < (int) N)
            list[(size_t) count++] = owner;
    }
}

void ChordProcessor::addOrdered (int owner) noexcept
{
    listAdd (order, orderCount, owner);
}

void ChordProcessor::removeOrdered (int owner) noexcept
{
    listRemove (order, orderCount, owner);
}

void ChordProcessor::computeVelocities (const Voice& voice, std::array<int, chord::maxOutputNotes>& velocity,
                                        std::array<int, chord::maxOutputNotes>& delay, bool strummed) noexcept
{
    const int n = voice.count;
    Rng rng { (uint32_t) (feel.seed * 7919) + strikeCounter };

    std::array<int, chord::maxOutputNotes> sequence {};
    for (int i = 0; i < n; ++i)
        sequence[(size_t) i] = i;

    auto direction = feel.direction;
    if (direction == chord::Direction::Alternate)
        direction = (strokeCounter % 2) == 0 ? chord::Direction::Down : chord::Direction::Up;
    if (direction == chord::Direction::Down)
        std::reverse (sequence.begin(), sequence.begin() + n);
    else if (direction == chord::Direction::Random)
        for (int i = n - 1; i > 0; --i)
            std::swap (sequence[(size_t) i], sequence[(size_t) std::min (i, (int) (rng.next() * (float) (i + 1)))]);

    std::array<int, chord::maxOutputNotes> position {};
    for (int k = 0; k < n; ++k)
        position[(size_t) sequence[(size_t) k]] = k;

    const float h = feel.humanize / 100.0f;
    const float t = feel.tilt / 100.0f;
    for (int i = 0; i < n; ++i)
    {
        const float u = n > 1 ? (float) i / (float) (n - 1) : 1.0f;
        const float f = t >= 0.0f ? 1.0f - t * (1.0f - u) : 1.0f + t * u;
        const float jitter = 1.0f + (rng.next() - 0.5f) * 0.4f * h;
        velocity[(size_t) i] = juce::jlimit (1, 127, (int) std::lround ((float) voice.velocity * f * jitter));
    }
    std::array<float, chord::maxOutputNotes> ms {};
    float earliest = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        if (strummed)
        {
            ms[(size_t) i] = (float) position[(size_t) i] * feel.strumMs;
            if (h > 0.0f)
                ms[(size_t) i] += (rng.next() - 0.5f) * 16.0f * h;
        }
        earliest = i == 0 ? ms[0] : std::min (earliest, ms[(size_t) i]);
    }
    // Shifted, not clamped: clamping bunches early notes at 0.
    for (int i = 0; i < n; ++i)
        delay[(size_t) i] = (int) std::lround ((ms[(size_t) i] - earliest) * sampleRate / 1000.0);
    lastVelocity = velocity;
    lastDelay = delay;
}

void ChordProcessor::publishChord (int input, const chord::Chord& built, int slot) noexcept
{
    const int n = built.rest ? 0 : std::min (built.pitches.size, chord::maxOutputNotes);
    for (int i = 0; i < n; ++i)
    {
        displayPitches[(size_t) i].store (built.pitches.v[(size_t) i], std::memory_order_relaxed);
        displayVelocities[(size_t) i].store (lastVelocity[(size_t) i], std::memory_order_relaxed);
        displayDelayMs[(size_t) i].store ((int) std::lround (lastDelay[(size_t) i] * 1000.0 / sampleRate),
                                          std::memory_order_relaxed);
    }
    displayCount.store (n, std::memory_order_relaxed);
    displayInput.store (input, std::memory_order_relaxed);
    displayRoot.store (built.root, std::memory_order_relaxed);
    displaySlot.store (slot, std::memory_order_relaxed);
    displayRest.store (built.rest ? 1 : 0, std::memory_order_relaxed);
}

void ChordProcessor::publishBlockEnd() noexcept
{
    displayHeld.store (orderCount > 0 ? 1 : 0, std::memory_order_relaxed);
    displayKeyRoot.store (heldKeyRoot(), std::memory_order_relaxed);
    const bool clocked = applied.prog && applied.advance == chord::Advance::Clock && clock.playing;
    const auto position = clocked ? chord::clockPosition (applied, slotBeatAt (blockLength)) : chord::ClockPosition {};
    displayClockSlot.store (clocked ? position.slot : -1, std::memory_order_relaxed);
    displayClockFraction.store ((float) position.fraction, std::memory_order_relaxed);
}

ChordProcessor::DisplayState ChordProcessor::getDisplayState() const noexcept
{
    DisplayState s;
    s.input = displayInput.load (std::memory_order_relaxed);
    s.root = displayRoot.load (std::memory_order_relaxed);
    s.slot = displaySlot.load (std::memory_order_relaxed);
    s.rest = displayRest.load (std::memory_order_relaxed) != 0;
    s.held = displayHeld.load (std::memory_order_relaxed) != 0;
    s.keyRoot = displayKeyRoot.load (std::memory_order_relaxed);
    s.learn = learnArmed.load (std::memory_order_relaxed);
    s.clockSlot = displayClockSlot.load (std::memory_order_relaxed);
    s.clockFraction = displayClockFraction.load (std::memory_order_relaxed);
    s.count = juce::jlimit (0, kChordMaxDisplayNotes, displayCount.load (std::memory_order_relaxed));
    for (int i = 0; i < s.count; ++i)
    {
        s.pitches[(size_t) i] = displayPitches[(size_t) i].load (std::memory_order_relaxed);
        s.velocities[(size_t) i] = displayVelocities[(size_t) i].load (std::memory_order_relaxed);
        s.delayMs[(size_t) i] = displayDelayMs[(size_t) i].load (std::memory_order_relaxed);
    }
    return s;
}

void ChordProcessor::strike (int owner, const chord::Notes& pitches, int sample, bool strummed)
{
    auto& voice = voiceOf (owner);
    voice.active = true;
    ++voice.generation;
    voice.count = std::min (pitches.size, chord::maxOutputNotes);
    std::copy (pitches.begin(), pitches.begin() + voice.count, voice.pitches.begin());
    voice.sentMask = 0;

    std::array<int, chord::maxOutputNotes> velocity {}, delay {};
    computeVelocities (voice, velocity, delay, strummed);
    ++strikeCounter;

    const int channel = owner >> 7;
    for (int i = 0; i < voice.count; ++i)
    {
        if (delay[(size_t) i] == 0)
        {
            acquire (channel, voice.pitches[(size_t) i], velocity[(size_t) i], sample);
            voice.sentMask |= 1u << i;
            continue;
        }

        if (queueCount == queueCapacity)
        {
            // Drop stale entries, then the newest if still full.
            int kept = 0;
            for (int q = 0; q < queueCount; ++q)
            {
                const auto& e = queue[(size_t) q];
                const auto& v = voiceOf (e.owner);
                if (v.active && v.generation == e.generation)
                    queue[(size_t) kept++] = e;
            }
            queueCount = kept;
        }
        if (queueCount < queueCapacity)
            queue[(size_t) queueCount++] = { blockStart + sample + delay[(size_t) i], owner, voice.generation, i,
                                             velocity[(size_t) i] };
    }
}

void ChordProcessor::follow (int owner, const chord::Notes& pitches, int sample)
{
    auto& voice = voiceOf (owner);
    const int channel = owner >> 7;
    const int count = std::min (pitches.size, chord::maxOutputNotes);

    uint32_t keep = 0;
    for (int j = 0; j < count; ++j)
        for (int i = 0; i < voice.count; ++i)
            if (voice.pitches[(size_t) i] == pitches.v[(size_t) j] && (voice.sentMask & (1u << i)) != 0)
                keep |= 1u << j;

    // Releases first, so a shared pitch never drops to 0.
    for (int i = 0; i < voice.count; ++i)
        if ((voice.sentMask & (1u << i)) != 0 && ! pitches.contains (voice.pitches[(size_t) i]))
            releasePitch (channel, voice.pitches[(size_t) i], sample);

    ++voice.generation;
    voice.count = count;
    std::copy (pitches.begin(), pitches.begin() + count, voice.pitches.begin());
    voice.sentMask = keep;

    std::array<int, chord::maxOutputNotes> velocity {}, delay {};
    computeVelocities (voice, velocity, delay, false);
    for (int j = 0; j < count; ++j)
        if ((keep & (1u << j)) == 0)
        {
            acquire (channel, voice.pitches[(size_t) j], velocity[(size_t) j], sample);
            voice.sentMask |= 1u << j;
        }
}

void ChordProcessor::release (int owner, int sample)
{
    auto& voice = voiceOf (owner);
    const int channel = owner >> 7;
    for (int i = 0; i < voice.count; ++i)
        if ((voice.sentMask & (1u << i)) != 0)
            releasePitch (channel, voice.pitches[(size_t) i], sample);

    voice.sentMask = 0;
    voice.count = 0;
    ++voice.generation;
    voice.active = false;
    voice.raw = false;
    removeOrdered (owner);
}

void ChordProcessor::releaseAll (int sample, int channel)
{
    int kept = 0;
    for (int i = 0; i < heldCount; ++i)
        if (channel >= 0 && (heldKeys[(size_t) i] >> 7) != channel)
            heldKeys[(size_t) kept++] = heldKeys[(size_t) i];
    heldCount = kept;

    for (int c = 0; c < numChannels; ++c)
    {
        if (channel >= 0 && c != channel)
            continue;
        for (int p = 0; p < 128; ++p)
            if (voices[(size_t) c][(size_t) p].active)
                release (c * 128 + p, sample);
    }
    if (channel < 0)
        queueCount = 0;
}

void ChordProcessor::flushQueue (int limit)
{
    const int64_t end = blockStart + limit;
    for (;;)
    {
        int next = -1;
        for (int q = 0; q < queueCount; ++q)
            if (queue[(size_t) q].due < end && (next < 0 || queue[(size_t) q].due < queue[(size_t) next].due))
                next = q;
        if (next < 0)
            return;

        const auto e = queue[(size_t) next];
        queue[(size_t) next] = queue[(size_t) --queueCount];

        auto& voice = voiceOf (e.owner);
        const uint32_t bit = 1u << e.index;
        if (! voice.active || voice.generation != e.generation || e.index >= voice.count || (voice.sentMask & bit) != 0)
            continue;

        const int sample = (int) juce::jlimit<int64_t> (0, std::max (0, blockLength - 1), e.due - blockStart);
        acquire (e.owner >> 7, voice.pitches[(size_t) e.index], e.velocity, sample);
        voice.sentMask |= bit;
    }
}

// --- changes ---

int ChordProcessor::nextApplySample (int from, int to, const chord::Settings& desired) noexcept
{
    if (from >= to)
        return -1;

    int changeAt = -1;
    bool fresh = false;
    if (! (chord::audible (desired) == chord::audible (applied)))
    {
        changeAt = from;
        fresh = ! changePending;
        changePending = true;
    }
    else
    {
        changePending = false;
        if (desired.prog && desired.advance == chord::Advance::Clock && orderCount > 0)
        {
            const double beat = slotBeatAt (from);
            if (chord::clockSlot (desired, beat) != appliedClockSlot)
                changeAt = from;
            else if (clock.beatsPerSample > 0.0)
            {
                const double edge = std::ceil ((chord::nextClockBoundary (desired, beat) + slotOrigin() - clock.beat0) / clock.beatsPerSample);
                if (edge > from && edge < to)
                    changeAt = (int) edge;
            }
        }
    }

    if (changeAt < 0)
        return -1;
    if (feel.quantize == 0 || ! clock.playing)
        return changeAt;

    const bool bar = feel.quantize == chord::quantizeBar;
    const double grid = bar ? clock.barBeats : chord::quantizeBeats[(size_t) feel.quantize - 1];
    const double anchor = bar ? clock.barStart : 0.0;
    const double beat = beatAt (changeAt);
    const double previousLine = anchor + std::floor ((beat - anchor) / grid + 1.0e-9) * grid;

    if (beat - previousLine < clock.beatsPerSample)
        return changeAt;

    // DESIGN NOTE, late grace: Control cables lag one
    // block. A change new this block counts as on the line.
    if (fresh && changeAt == 0 && beat - previousLine <= blockLength * clock.beatsPerSample)
        return 0;

    const double line = std::ceil ((previousLine + grid - clock.beat0) / clock.beatsPerSample);
    return line < to ? std::max (from, (int) line) : -1;
}

void ChordProcessor::applyChange (int sample, const chord::Settings& desired)
{
    const auto key = chord::makeKey (desired.root, desired.scale);
    const double beat = slotBeatAt (sample);

    if (feel.onChange != chord::OnChange::Hold)
    {
        if (feel.onChange == chord::OnChange::Retrig)
            ++strokeCounter;
        const auto owners = order;
        const int count = orderCount;
        for (int i = 0; i < count; ++i)
        {
            const int owner = owners[(size_t) i];
            auto& voice = voiceOf (owner);
            if (! voice.active || voice.raw)
                continue;

            chord::Notes previous;
            for (int k = 0; k < voice.count; ++k)
                previous.add (voice.pitches[(size_t) k]);

            const int slot = slotFor (desired, key, owner & 127, voice.noteIndex, beat);
            const auto next = chord::buildChord (owner & 127, desired, key, slot, chord::registerCenter (desired, owner & 127), previous);
            if (next.pitches == previous)
                continue;

            if (feel.onChange == chord::OnChange::Follow)
            {
                follow (owner, next.pitches, sample);
            }
            else
            {
                const int channel = owner >> 7;
                for (int k = 0; k < voice.count; ++k)
                    if ((voice.sentMask & (1u << k)) != 0)
                        releasePitch (channel, voice.pitches[(size_t) k], sample);
                voice.sentMask = 0;
                strike (owner, next.pitches, sample, true);
            }
            if (! next.rest)
                lastChord = next.pitches;
            publishChord (owner & 127, next, slot);
        }
    }

    // Lights the new slot with nothing held.
    if (const int input = displayInput.load (std::memory_order_relaxed); input >= 0 && orderCount == 0)
        displaySlot.store (slotFor (desired, key, input, std::max (0, noteCounter), beat), std::memory_order_relaxed);

    applied = desired;
    appliedClockSlot = desired.prog && desired.advance == chord::Advance::Clock ? chord::clockSlot (desired, beat) : -1;
    changePending = false;
}

void ChordProcessor::advanceTo (int sample, chord::Settings& target)
{
    for (int guard = 0; guard < 32; ++guard)
    {
        auto desired = target;
        if (const int keyRoot = heldKeyRoot(); keyRoot >= 0)
            desired.root = keyRoot;

        const int at = nextApplySample (cursor, sample, desired);
        flushQueue (at >= 0 ? at : sample);
        if (at < 0)
            break;

        applyChange (at, desired);
        cursor = at;
    }
    cursor = sample;
}

// --- input ---

void ChordProcessor::handleLearn (bool on, int pitch)
{
    if (on)
    {
        if (captureHeld == 0)
            capture.size = 0;
        if (! capture.contains (pitch))
            capture.add (pitch);
        ++captureHeld;
        return;
    }

    if (captureHeld == 0 || ! capture.contains (pitch))
        return;
    if (--captureHeld > 0)
        return;

    const int target = learnSeen;
    for (int i = 0; i < capture.size; ++i)
        learnPitches[(size_t) i].store (capture.v[(size_t) i], std::memory_order_relaxed);
    learnCount.store (capture.size, std::memory_order_relaxed);
    learnResultTarget.store (target, std::memory_order_relaxed);
    const int keyRoot = heldKeyRoot();
    learnResultRoot.store (keyRoot >= 0 ? keyRoot : applied.root, std::memory_order_relaxed);
    learnResultScale.store (applied.scale, std::memory_order_relaxed);
    learnResultShift.store (applied.shift, std::memory_order_relaxed);
    learnSeq.fetch_add (1, std::memory_order_release);
    capture.size = 0;

    int expected = target;
    const int next = target == learnMain || target + 1 >= chord::numSlots ? learnOff : target + 1;
    learnArmed.compare_exchange_strong (expected, next, std::memory_order_acq_rel);
    learnSeen = learnArmed.load (std::memory_order_acquire);
}

void ChordProcessor::handleNoteOn (int channel, int pitch, int velocity, int sample, bool returning)
{
    const int owner = channel * 128 + pitch;
    if (voiceOf (owner).active)
        release (owner, sample);

    auto& voice = voiceOf (owner);
    voice.velocity = velocity;

    if (learnSeen != learnOff)
    {
        handleLearn (true, pitch);
        chord::Notes single;
        single.add (pitch);
        strike (owner, single, sample, false);
        voice.raw = true;
        addOrdered (owner);
        return;
    }

    // A deferred change waits for its line, new notes too.
    auto desired = changePending ? applied : blockTarget;
    if (const int keyRoot = heldKeyRoot(); keyRoot >= 0)
        desired.root = keyRoot;

    bool groupStart = returning;
    if (! returning)
    {
        const int64_t now = blockStart + sample;
        groupStart = noteCounter < 0 || now - lastNoteOnAt > (int64_t) (noteGroupSeconds * sampleRate);
        if (groupStart)
            ++noteCounter;
        lastNoteOnAt = now;
        voice.noteIndex = noteCounter;
        listAdd (heldKeys, heldCount, owner);
    }
    if (groupStart)
        ++strokeCounter;
    voice.raw = false;

    const int previousOwner = orderCount > 0 ? order[(size_t) orderCount - 1] : -1;
    chord::Notes previous = lastChord;
    // Later group notes voice alone. Shared leading collapses them.
    if (feel.input == chord::InputMode::Poly && ! groupStart)
        previous.size = 0;
    // A resting voice has nothing to lead from.
    if (feel.input == chord::InputMode::Legato && previousOwner >= 0 && voiceOf (previousOwner).count > 0)
    {
        previous.size = 0;
        const auto& old = voiceOf (previousOwner);
        for (int k = 0; k < old.count; ++k)
            previous.add (old.pitches[(size_t) k]);
    }

    const auto key = chord::makeKey (desired.root, desired.scale);
    const int slot = slotFor (desired, key, pitch, voice.noteIndex, slotBeatAt (sample));
    const auto built = chord::buildChord (pitch, desired, key, slot, chord::registerCenter (desired, pitch), previous);
    // A Rest keeps the chord before it to lead from.
    if (! built.rest)
        lastChord = built.pitches;

    if (feel.input == chord::InputMode::Poly || previousOwner < 0)
    {
        strike (owner, built.pitches, sample, true);
    }
    else if (feel.input == chord::InputMode::Mono)
    {
        while (orderCount > 0)
            release (order[(size_t) orderCount - 1], sample);
        strike (owner, built.pitches, sample, true);
    }
    else
    {
        // Legato: the newest voice hands over common tones.
        chord::Notes heldOver;
        auto& old = voiceOf (previousOwner);
        if ((previousOwner >> 7) == channel)
            for (int i = 0; i < old.count; ++i)
                if ((old.sentMask & (1u << i)) != 0 && built.pitches.contains (old.pitches[(size_t) i]))
                {
                    old.sentMask &= ~(1u << i);
                    heldOver.add (old.pitches[(size_t) i]);
                }

        while (orderCount > 0)
            release (order[(size_t) orderCount - 1], sample);

        voice.active = true;
        ++voice.generation;
        voice.count = std::min (built.pitches.size, chord::maxOutputNotes);
        std::copy (built.pitches.begin(), built.pitches.begin() + voice.count, voice.pitches.begin());
        voice.sentMask = 0;
        for (int j = 0; j < voice.count; ++j)
            if (heldOver.contains (voice.pitches[(size_t) j]))
                voice.sentMask |= 1u << j;

        std::array<int, chord::maxOutputNotes> velocities {}, delays {};
        computeVelocities (voice, velocities, delays, false);
        ++strikeCounter;
        for (int j = 0; j < voice.count; ++j)
            if ((voice.sentMask & (1u << j)) == 0)
            {
                acquire (channel, voice.pitches[(size_t) j], velocities[(size_t) j], sample);
                voice.sentMask |= 1u << j;
            }
    }

    addOrdered (owner);
    publishChord (pitch, built, slot);
}

void ChordProcessor::handleNoteOff (int channel, int pitch, int sample)
{
    if (learnSeen != learnOff)
        handleLearn (false, pitch);

    const int owner = channel * 128 + pitch;
    listRemove (heldKeys, heldCount, owner);
    auto& voice = voiceOf (owner);
    if (! voice.active)
        return;

    // Mono and Legato return to the newest held key.
    if (feel.input != chord::InputMode::Poly && ! voice.raw && heldCount > 0)
    {
        const int back = heldKeys[(size_t) heldCount - 1];
        handleNoteOn (back >> 7, back & 127, voiceOf (back).velocity, sample, true);
        if (voice.active)
            release (owner, sample);
        return;
    }
    release (owner, sample);
}

void ChordProcessor::forwardAftertouch (int channel, int pitch, int value, int sample)
{
    const auto& voice = voiceOf (channel * 128 + pitch);
    if (! voice.active)
        return;
    for (int i = 0; i < voice.count; ++i)
        if ((voice.sentMask & (1u << i)) != 0)
            scratch.addEvent (juce::MidiMessage::aftertouchChange (channel + 1, voice.pitches[(size_t) i], value), sample);
}

void ChordProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();
    const int numSamples = buffer.getNumSamples();
    blockLength = std::max (1, numSamples);

    feel = readFeel();
    blockTarget = readSettings();
    auto& target = blockTarget;
    readClock (numSamples);

    // Each playback restarts Seed and Smooth, so runs repeat.
    if (clock.playing && ! wasPlaying)
    {
        noteCounter = -1;
        strikeCounter = 0;
        strokeCounter = 0;
        lastChord.size = 0;
        const double sinceBar = clock.beat0 - clock.barStart;
        playOrigin = sinceBar > -1.0e-6 && sinceBar < clock.barBeats ? clock.barStart : std::floor (clock.beat0);
    }
    scratch.clear();
    if (! clock.playing && wasPlaying)
        releaseAll (0);
    wasPlaying = clock.playing;

    if (const int armed = learnArmed.load (std::memory_order_acquire); armed != learnSeen)
    {
        learnSeen = armed;
        capture.size = 0;
        captureHeld = 0;
    }

    constexpr auto keyInput = (size_t) ScaleFitSideInputs::Key;
    if (sideInputs->resetRequested[keyInput].exchange (false, std::memory_order_acq_rel))
        keyHeld.fill (0);
    const auto& keySlot = sideInputs->exchanges[keyInput].read();
    int keyNext = 0;
    const auto applyKeyUpTo = [&] (int position)
    {
        while (keyNext < keySlot.count && keySlot.events[(size_t) keyNext].sampleOffset <= position)
        {
            const auto& e = keySlot.events[(size_t) keyNext++];
            if (e.isAllNotesOff())
                keyHeld.fill (0);
            else if (e.isNoteOn() && keyHeld[(size_t) e.pitch()] < 255)
                ++keyHeld[(size_t) e.pitch()];
            else if (e.isNoteOff() && keyHeld[(size_t) e.pitch()] > 0)
                --keyHeld[(size_t) e.pitch()];
        }
    };

    cursor = 0;
    for (const auto metadata : midi)
    {
        const int pos = juce::jlimit (0, blockLength - 1, metadata.samplePosition);
        advanceTo (pos, target);
        applyKeyUpTo (pos);

        const auto msg = metadata.getMessage();
        const int channel = juce::jlimit (1, 16, msg.getChannel()) - 1;
        if (msg.isNoteOn())
            handleNoteOn (channel, msg.getNoteNumber(), msg.getVelocity(), pos);
        else if (msg.isNoteOff())
            handleNoteOff (channel, msg.getNoteNumber(), pos);
        else if (msg.isAftertouch())
            forwardAftertouch (channel, msg.getNoteNumber(), msg.getAfterTouchValue(), pos);
        else
        {
            if (msg.isAllNotesOff() || msg.isAllSoundOff())
                releaseAll (pos, channel);
            scratch.addEvent (msg, pos);
        }
    }

    advanceTo (numSamples, target);
    applyKeyUpTo (std::numeric_limits<int>::max());
    sideInputs->exchanges[keyInput].consume();
    publishBlockEnd();
    blockStart += numSamples;

    // Copy, not swapWith(), to keep reserved capacity.
    midi.clear();
    midi.addEvents (scratch, 0, -1, 0);
}

} // namespace loom
