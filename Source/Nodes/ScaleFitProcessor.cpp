#include "ScaleFitProcessor.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    // One bit per semitone above the root, the customMask layout.
    template <typename... Semitones>
    constexpr int maskOf (Semitones... semitones) noexcept
    {
        return ((1 << semitones) | ...);
    }

    // DESIGN NOTE: the one table of preset scales, as bit masks, so
    // quantizePitch() can run on the audio thread with no allocation. It
    // used to build a juce::Array (a heap allocation) on every note-on.
    constexpr int presetScaleMask (ScaleFitProcessor::Scale scale) noexcept
    {
        using Scale = ScaleFitProcessor::Scale;
        switch (scale)
        {
            case Scale::Major:            return maskOf (0, 2, 4, 5, 7, 9, 11);
            case Scale::Dorian:           return maskOf (0, 2, 3, 5, 7, 9, 10);
            case Scale::Phrygian:         return maskOf (0, 1, 3, 5, 7, 8, 10);
            case Scale::Lydian:           return maskOf (0, 2, 4, 6, 7, 9, 11);
            case Scale::Mixolydian:       return maskOf (0, 2, 4, 5, 7, 9, 10);
            case Scale::NaturalMinor:     return maskOf (0, 2, 3, 5, 7, 8, 10);
            case Scale::Locrian:          return maskOf (0, 1, 3, 5, 6, 8, 10);
            case Scale::HarmonicMinor:    return maskOf (0, 2, 3, 5, 7, 8, 11);
            case Scale::MajorPentatonic:  return maskOf (0, 2, 4, 7, 9);
            case Scale::MinorPentatonic:  return maskOf (0, 3, 5, 7, 10);
            case Scale::MelodicMinor:     return maskOf (0, 2, 3, 5, 7, 9, 11);
            case Scale::HarmonicMajor:    return maskOf (0, 2, 4, 5, 7, 8, 11);
            case Scale::Blues:            return maskOf (0, 3, 5, 6, 7, 10);
            case Scale::WholeTone:        return maskOf (0, 2, 4, 6, 8, 10);
            case Scale::Diminished:       return maskOf (0, 2, 3, 5, 6, 8, 9, 11);
            case Scale::Hirajoshi:        return maskOf (0, 2, 3, 7, 8);
            case Scale::In:               return maskOf (0, 1, 5, 7, 8);
            case Scale::Yo:               return maskOf (0, 2, 5, 7, 9);
            case Scale::Iwato:            return maskOf (0, 1, 5, 6, 10);
            case Scale::Kumoi:            return maskOf (0, 2, 3, 7, 9);
            case Scale::Chromatic:
            case Scale::Custom:
            default:                      return 0xfff;
        }
    }

    constexpr int floorDiv (int a, int b) noexcept
    {
        const int q = a / b;
        return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
    }

    constexpr int wrap12 (int a) noexcept { return ((a % 12) + 12) % 12; }

    constexpr bool hasBit (int mask, int pitchClass) noexcept { return (mask & (1 << wrap12 (pitchClass))) != 0; }
}

juce::Array<int> ScaleFitProcessor::scaleIntervals (Scale scale)
{
    return customScaleIntervals (presetScaleMask (scale));
}

juce::Array<int> ScaleFitProcessor::customScaleIntervals (int mask)
{
    juce::Array<int> intervals;

    // Bit i set => semitone i above the root is in the scale. Walking i
    // low-to-high yields the offsets already in ascending order, matching
    // scaleIntervals()'s own contract. Bits at or above 12 are ignored.
    for (int i = 0; i < 12; ++i)
        if ((mask & (1 << i)) != 0)
            intervals.add (i);

    return intervals;
}

int ScaleFitProcessor::scaleMask (Scale scale, int customMask) noexcept
{
    return scale == Scale::Custom ? (customMask & customMaskAllNotes) : presetScaleMask (scale);
}

int ScaleFitProcessor::quantizePitch (int pitch, int root, Scale scale, int customMask) noexcept
{
    return fitPitch (pitch, root, scaleMask (scale, customMask), SnapMode::Nearest, 0);
}

int ScaleFitProcessor::fitPitch (int pitch, int root, int mask, SnapMode snap, int shift) noexcept
{
    mask &= customMaskAllNotes;
    if (mask == 0)
        return pitch;   // an empty custom scale passes notes through

    root = wrap12 (root);

    // 1. Snap. Search outward one semitone at a time; the scale is
    // non-empty, so a tone is always found within 11 steps either way.
    // Nearest checks below before above at each distance, which is what
    // makes a tie go to the lower neighbour.
    int snapped = pitch;
    if (! hasBit (mask, pitch - root))
    {
        if (snap == SnapMode::Filter)
            return -1;

        for (int d = 1; d < 12; ++d)
        {
            if (snap != SnapMode::Up && hasBit (mask, pitch - d - root))
            {
                snapped = pitch - d;
                break;
            }
            if (snap != SnapMode::Down && hasBit (mask, pitch + d - root))
            {
                snapped = pitch + d;
                break;
            }
        }
    }

    if (shift == 0)
        return snapped;

    // 2. Degree shift. Find the snapped note's index among the scale's
    // tones in its octave, move the index, carry whole octaves over.
    std::array<int, 12> tones {};
    int count = 0;
    for (int i = 0; i < 12; ++i)
        if ((mask & (1 << i)) != 0)
            tones[(size_t) count++] = i;

    const int relative = snapped - root;
    int octave = floorDiv (relative, 12);
    const int withinOctave = relative - octave * 12;

    int index = 0;
    while (index < count && tones[(size_t) index] != withinOctave)
        ++index;

    const int shifted = index + shift;
    octave += floorDiv (shifted, count);
    const int wrapped = shifted - floorDiv (shifted, count) * count;

    return root + octave * 12 + tones[(size_t) wrapped];
}

ScaleFitSideInputProcessor::ScaleFitSideInputProcessor (std::shared_ptr<ScaleFitSideInputs> sharedState,
                                                        ScaleFitSideInputs::Input which)
    : juce::AudioProcessor (BusesProperties()),
      state (std::move (sharedState)),
      input (which)
{
}

void ScaleFitSideInputProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();

    if (state != nullptr)
    {
        auto& exchange = state->exchanges[(size_t) input];
        auto& slot = exchange.beginPublish();
        slot.numSamples = buffer.getNumSamples();

        // Only what moves the held Key/Chord set; CCs would just crowd it.
        for (const auto metadata : midi)
        {
            MidiSwitchInputSlot::Event e;
            if (e.assign (metadata.samplePosition, metadata.data, metadata.numBytes)
                && (e.isNoteOn() || e.isNoteOff() || e.isAllNotesOff()))
                slot.push (metadata.samplePosition, metadata.data, metadata.numBytes);
        }

        exchange.commitPublish();
    }

    // The ordering connection into the main node must carry nothing, or
    // these notes would be fitted and played as if they came from MIDI In.
    midi.clear();
}

ScaleFitProcessor::ScaleFitProcessor()
    : juce::AudioProcessor (BusesProperties()),   // no audio buses - pure MIDI effect
      sideInputs (std::make_shared<ScaleFitSideInputs>())
{
    resetNoteState();
}

void ScaleFitProcessor::notifySideInputDisconnected (uint32_t portId) noexcept
{
    const int input = sideInputForPort (portId);
    if (input >= 0)
        sideInputs->resetRequested[(size_t) input].store (true, std::memory_order_release);
}

void ScaleFitProcessor::resetSideInput (int input) noexcept
{
    sideHeld[(size_t) input].fill (0);
}

void ScaleFitProcessor::applySideEvent (int input, const MidiSwitchInputSlot::Event& event) noexcept
{
    if (event.isAllNotesOff())
    {
        resetSideInput (input);
        return;
    }

    if (! event.isNoteOn() && ! event.isNoteOff())
        return;

    auto& count = sideHeld[(size_t) input][(size_t) event.pitch()];
    if (event.isNoteOn())
    {
        if (count < 255)
            ++count;
    }
    else if (count > 0)
    {
        --count;
    }
}

int ScaleFitProcessor::heldKeyRoot() const noexcept
{
    const auto& held = sideHeld[(size_t) ScaleFitSideInputs::Key];
    for (int p = 0; p < 128; ++p)
        if (held[(size_t) p] > 0)
            return p % 12;
    return -1;
}

int ScaleFitProcessor::heldChordMask() const noexcept
{
    const auto& held = sideHeld[(size_t) ScaleFitSideInputs::Chord];
    int mask = 0;
    for (int p = 0; p < 128; ++p)
        if (held[(size_t) p] > 0)
            mask |= 1 << (p % 12);
    return mask;
}

void ScaleFitProcessor::resetNoteState() noexcept
{
    for (int c = 0; c < numChannels; ++c)
        resetChannel (c);
}

void ScaleFitProcessor::resetChannel (int channelIndex) noexcept
{
    activeOutputPitch[(size_t) channelIndex].fill (-1);
    outputRefCount[(size_t) channelIndex].fill (0);
}

void ScaleFitProcessor::acquireOutput (int channelIndex, int outputPitch, float velocity, int samplePosition)
{
    // Saturates rather than wrapping a uint8 back to 0, which would send a
    // second Note On and lose the count of what is held (MidiTranspose's guard).
    auto& count = outputRefCount[(size_t) channelIndex][(size_t) outputPitch];
    if (count < 255 && count++ == 0)
        scratchOutput.addEvent (juce::MidiMessage::noteOn (channelIndex + 1, outputPitch, velocity), samplePosition);
}

void ScaleFitProcessor::releaseOutput (int channelIndex, int outputPitch, float velocity, int samplePosition)
{
    auto& count = outputRefCount[(size_t) channelIndex][(size_t) outputPitch];
    if (count == 0)
        return;

    if (--count == 0)
        scratchOutput.addEvent (juce::MidiMessage::noteOff (channelIndex + 1, outputPitch, velocity), samplePosition);
}

void ScaleFitProcessor::prepareToPlay (double, int)
{
    resetNoteState();
    for (int i = 0; i < ScaleFitSideInputs::numInputs; ++i)
        resetSideInput (i);
    scratchOutput.ensureSize (4096);
}

void ScaleFitProcessor::releaseResources() {}

void ScaleFitProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();   // defensive, even with no audio buses - same precedent MidiSwitchOutputProcessor::processBlock sets

    const int rawRoot = root.load (std::memory_order_relaxed);
    const auto rawScale = static_cast<Scale> (juce::jlimit (0, numScales - 1, scale.load (std::memory_order_relaxed)));
    const int rawCustomMask = customMask.load (std::memory_order_relaxed);
    const auto rawSnap = static_cast<SnapMode> (juce::jlimit (0, numSnapModes - 1, snapMode.load (std::memory_order_relaxed)));
    const int rawShift = degreeShift.load (std::memory_order_relaxed);
    const int paramMask = scaleMask (rawScale, rawCustomMask);

    // This block's Key/Chord events. The side nodes rendered first (their
    // ordering connection), so these cover the same samples as `midi`.
    // consume() keeps a skipped publisher from replaying old Note Ons.
    std::array<const MidiSwitchInputSlot*, ScaleFitSideInputs::numInputs> sideSlots {};
    std::array<int, ScaleFitSideInputs::numInputs> sideNext {};
    for (int i = 0; i < ScaleFitSideInputs::numInputs; ++i)
    {
        if (sideInputs->resetRequested[(size_t) i].exchange (false, std::memory_order_acq_rel))
            resetSideInput (i);
        sideSlots[(size_t) i] = &sideInputs->exchanges[(size_t) i].read();
    }

    // Applies every side event at or before `samplePosition`, in order.
    const auto applySideEventsUpTo = [&] (int samplePosition)
    {
        for (int i = 0; i < ScaleFitSideInputs::numInputs; ++i)
        {
            const auto& slot = *sideSlots[(size_t) i];
            auto& next = sideNext[(size_t) i];
            while (next < slot.count && slot.events[(size_t) next].sampleOffset <= samplePosition)
                applySideEvent (i, slot.events[(size_t) next++]);
        }
    };

    scratchOutput.clear();

    for (const auto metadata : midi)
    {
        const auto msg = metadata.getMessage();
        applySideEventsUpTo (metadata.samplePosition);

        if (msg.isNoteOn())
        {
            const int channelIndex = msg.getChannel() - 1;
            const int incomingPitch = msg.getNoteNumber();

            // Chord beats Key beats the Root/Scale params, see the class
            // comment. A chord mask is absolute, so its root is C.
            int fitRoot = rawRoot;
            int fitMask = paramMask;
            if (const int chord = heldChordMask(); chord != 0)
            {
                fitRoot = 0;
                fitMask = chord;
            }
            else if (const int key = heldKeyRoot(); key >= 0)
            {
                fitRoot = key;
            }

            const int fitted = fitPitch (incomingPitch, fitRoot, fitMask, rawSnap, rawShift);
            auto& slot = activeOutputPitch[(size_t) channelIndex][(size_t) incomingPitch];

            // A repeated Note On with no Off in between: drop the previous
            // mapping first, or a Root/Scale edit since then would leave
            // its output pitch held forever.
            if (slot != -1)
            {
                const int previous = slot;
                slot = -1;
                releaseOutput (channelIndex, previous, 0.0f, metadata.samplePosition);
            }

            // Filtered out, or shifted past the MIDI range: dropped. The
            // slot stays -1, so the matching Note Off is dropped too.
            if (fitted < 0 || fitted > 127)
                continue;

            // See this class's own DESIGN NOTE: record what THIS incoming
            // note's Note On actually produced, so a later Note Off reuses
            // it rather than re-quantizing fresh against whatever
            // Root/Scale happens to be live by then.
            slot = fitted;
            acquireOutput (channelIndex, fitted, msg.getFloatVelocity(), metadata.samplePosition);
        }
        else if (msg.isNoteOff())
        {
            const int channelIndex = msg.getChannel() - 1;
            const int incomingPitch = msg.getNoteNumber();
            auto& slot = activeOutputPitch[(size_t) channelIndex][(size_t) incomingPitch];

            // Only release a pitch this processor actually turned on -
            // guards against a stray/duplicate Off with no matching On.
            if (slot != -1)
            {
                const int owned = slot;
                slot = -1;
                releaseOutput (channelIndex, owned, msg.getFloatVelocity(), metadata.samplePosition);
            }
        }
        else if (msg.isAftertouch())
        {
            // Polyphonic aftertouch names a note: send it to the pitch that
            // note's Note On produced, not the untouched incoming pitch,
            // which nothing downstream holds. Dropped for a note this node
            // never turned on (filtered out, or held from before).
            const int channelIndex = msg.getChannel() - 1;
            const int owned = activeOutputPitch[(size_t) channelIndex][(size_t) msg.getNoteNumber()];
            if (owned != -1)
                scratchOutput.addEvent (juce::MidiMessage::aftertouchChange (channelIndex + 1, owned, msg.getAfterTouchValue()),
                                        metadata.samplePosition);
        }
        else
        {
            // Every other message (CC, pitch bend, All Notes Off, ...)
            // passes through unmodified - only note pitch is this node's
            // concern. All Notes Off / All Sound Off are channel messages,
            // so only that channel's bookkeeping is cleared.
            if (msg.isAllNotesOff() || msg.isAllSoundOff())
                resetChannel (msg.getChannel() - 1);

            scratchOutput.addEvent (msg, metadata.samplePosition);
        }
    }

    // Side events after the last main event still move the held state on.
    applySideEventsUpTo (std::numeric_limits<int>::max());
    for (auto& exchange : sideInputs->exchanges)
        exchange.consume();

    // Copy rather than swapWith(): swapping would hand this member the
    // CALLER's buffer storage in exchange for our own, so after the first
    // block scratchOutput would no longer hold the 4096 bytes prepareToPlay
    // reserved for it - the "never allocates" guarantee would then depend
    // on whatever capacity the caller's buffer happened to have, not on
    // anything this class controls. addEvents() is a small bounded copy
    // (this block's event count only) into midi, leaving scratchOutput's
    // own reserved storage untouched and reused as-is next block.
    midi.clear();
    midi.addEvents (scratchOutput, 0, -1, 0);
}

void ScaleFitProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case rootParamId:  root.store (juce::jlimit (0, numRoots - 1, (int) std::round (value))); break;
        case scaleParamId: scale.store (juce::jlimit (0, numScales - 1, (int) std::round (value))); break;
        case customMaskParamId: customMask.store (juce::jlimit (0, customMaskAllNotes, (int) std::lround (value))); break;
        case snapModeParamId: snapMode.store (juce::jlimit (0, numSnapModes - 1, (int) std::lround (value))); break;
        case degreeShiftParamId: degreeShift.store (juce::jlimit (-maxDegreeShift, maxDegreeShift, (int) std::lround (value))); break;
        default: break;
    }
}

} // namespace loom
