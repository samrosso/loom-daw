#include "SamplerProcessor.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <cmath>
#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    // A long, constant-level mono buffer — deterministic under linear-
    // interpolated resampling at *any* playback rate (interpolating between
    // two identical values is that value, regardless of the fractional
    // position), so amplitude-based assertions don't have to reason about
    // exactly which source samples a given note's pitch-shifted position
    // landed on.
    juce::AudioBuffer<float> makeConstantSample (float level, int lengthSamples = 4410)
    {
        juce::AudioBuffer<float> buffer (1, lengthSamples);
        for (int i = 0; i < lengthSamples; ++i)
            buffer.setSample (0, i, level);
        return buffer;
    }

    // A mono buffer whose first half sits at headLevel and second half at
    // tailLevel — lets a Start-offset assertion tell "did playback skip the
    // head?" purely from the output's level.
    juce::AudioBuffer<float> makeSplitSample (float headLevel, float tailLevel, int lengthSamples = 4410)
    {
        juce::AudioBuffer<float> buffer (1, lengthSamples);
        for (int i = 0; i < lengthSamples; ++i)
            buffer.setSample (0, i, i < lengthSamples / 2 ? headLevel : tailLevel);
        return buffer;
    }

    int countZeroCrossings (const juce::AudioBuffer<float>& buffer, int channel = 0)
    {
        int crossings = 0;
        float prev = buffer.getSample (channel, 0);

        for (int i = 1; i < buffer.getNumSamples(); ++i)
        {
            const float cur = buffer.getSample (channel, i);
            if ((prev < 0.0f && cur >= 0.0f) || (prev >= 0.0f && cur < 0.0f))
                ++crossings;
            prev = cur;
        }

        return crossings;
    }

    struct TimedMessage
    {
        int samplePosition;
        juce::MidiMessage message;
    };

    // Renders totalSamples in blockSize chunks with each event at its own
    // absolute offset, returning channel 0 as one flat run - lets a test
    // assert on exact sample indices across block boundaries.
    std::vector<float> render (SamplerProcessor& processor, int totalSamples, const std::vector<TimedMessage>& events = {})
    {
        std::vector<float> out;
        out.reserve ((size_t) totalSamples);
        juce::AudioBuffer<float> buffer (2, blockSize);

        for (int blockStart = 0; blockStart < totalSamples; blockStart += blockSize)
        {
            const int n = juce::jmin (blockSize, totalSamples - blockStart);
            juce::MidiBuffer midi;
            for (const auto& e : events)
                if (e.samplePosition >= blockStart && e.samplePosition < blockStart + n)
                    midi.addEvent (e.message, e.samplePosition - blockStart);

            buffer.setSize (2, n, false, false, true);
            buffer.clear();
            processor.processBlock (buffer, midi);

            for (int i = 0; i < n; ++i)
                out.push_back (buffer.getSample (0, i));
        }

        return out;
    }

    // Gain 1.0, instant attack, and the gain ramp (0.8 default -> 1.0)
    // already settled, so level assertions read the envelope alone.
    void prepareSettled (SamplerProcessor& processor)
    {
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (SamplerProcessor::gainParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::attackParamId, 0.0f);
        render (processor, blockSize * 5);
    }

    float maxStep (const std::vector<float>& samples, int from, int to)
    {
        float worst = 0.0f;
        for (int i = juce::jmax (1, from); i < juce::jmin ((int) samples.size(), to); ++i)
            worst = juce::jmax (worst, std::abs (samples[(size_t) i] - samples[(size_t) i - 1]));
        return worst;
    }

    int msToSamples (double ms) { return (int) std::round (ms * sampleRate / 1000.0); }

    juce::MidiMessage noteOn (int note = SamplerProcessor::rootNote) { return juce::MidiMessage::noteOn (1, note, (juce::uint8) 127); }
    juce::MidiMessage noteOff (int note = SamplerProcessor::rootNote) { return juce::MidiMessage::noteOff (1, note); }
}

/**
    §2.3: an offline, deterministic harness for SamplerProcessor's own novel
    logic — triggering/stealing voices from MIDI, the linear attack/release
    envelope, and MIDI-keytrack pitch-shifted playback. Drives
    SamplerProcessor directly (prepareToPlay()/processBlock()), the same
    "no graph needed to test a single processor's own logic" precedent
    PianoRollProcessorTests.cpp already established — no AudioProcessorGraph
    is needed to exercise any of this.
*/
class SamplerProcessorTests final : public juce::UnitTest
{
public:
    SamplerProcessorTests() : juce::UnitTest ("SamplerProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("a triggered note settles to the source's level, then fades to silence on release");
        runTriggerAndReleaseTest();

        beginTest ("a note an octave above the root plays back at roughly double the frequency");
        runPitchTrackingTest();

        beginTest ("a note-off and a later same-pitch note-on within one block apply at their own sample offsets");
        runSampleAccurateMidiTimingTest();

        beginTest ("one-shot mode ignores note-off and stops cleanly at the sample's own end");
        runOneShotTest();

        beginTest ("a note triggered with Start at 50% begins halfway into the sample, past the skipped head");
        runStartOffsetTest();

        beginTest ("with Loop on, a Start offset wraps back to the Start point, never replaying the skipped head");
        runStartOffsetLoopTest();

        beginTest ("with Loop on, playback wraps at the End point, never crossing into the sample past End");
        runEndOffsetLoopTest();

        beginTest ("Release is a duration from the level at note-off, not a full-range rate");
        runReleaseIsDurationTest();

        beginTest ("One-Shot fades out over the Release time right before End");
        runOneShotFadeOutTest();

        beginTest ("One-Shot with Gate on fades out on note-off");
        runOneShotGateTest();

        beginTest ("One-Shot is latched per voice, so toggling it never strands a note");
        runOneShotLatchedPerVoiceTest();

        beginTest ("a same-pitch retrigger crossfades instead of cutting to silence");
        runRetriggerDeclickTest();

        beginTest ("a non-looping voice declicks into its End point");
        runEndDeclickTest();

        beginTest ("loading a shorter sample while a note rings silences it instead of reading past the new buffer");
        runSampleSwapWhileRingingTest();

        beginTest ("Loop Fade smooths the loop seam when Start is 0 (fade material taken from inside the loop)");
        runLoopFadeSeamTest (0.0f);

        beginTest ("Loop Fade smooths the loop seam when Start leaves material before it");
        runLoopFadeSeamTest (0.25f);

        beginTest ("the Root param sets which note plays the sample at its own pitch");
        runRootNoteTest();

        beginTest ("Loop Start and Loop End loop only the body, after one pass of the head");
        runLoopPointsTest();

        beginTest ("Reverse plays the sample backwards, and a toggle mid-note carries on from the same spot");
        runReverseTest();

        beginTest ("Loop Fade smooths a seam set by Loop Start and Loop End");
        runLoopPointFadeSeamTest (false);

        beginTest ("Loop Fade smooths a reversed loop's seam too");
        runLoopPointFadeSeamTest (true);

        beginTest ("with Reverse on, the loop points pick from the reversed sample");
        runReverseLoopPointsTest();

        beginTest ("moving Root retunes a note that is already ringing");
        runRootRetuneHeldTest();
    }

    void runLoopPointFadeSeamTest (bool reverse)
    {
        // 220 Hz over a 0.3..0.61 loop: not a whole number of periods, so
        // the bare seam jumps by most of the full swing either way round.
        constexpr int length = 4410;
        const auto sine = makeSine (220.0 / sampleRate, length);

        auto renderLoop = [&] (bool fade)
        {
            SamplerProcessor processor;
            processor.setSample (sine, sampleRate);
            prepareSettled (processor);
            processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
            processor.setParamValue (SamplerProcessor::reverseParamId, reverse ? 1.0f : 0.0f);
            processor.setParamValue (SamplerProcessor::loopStartParamId, 0.3f);
            processor.setParamValue (SamplerProcessor::loopEndParamId, 0.61f);
            processor.setParamValue (SamplerProcessor::loopFadeParamId, fade ? 1.0f : 0.0f);
            processor.setParamValue (SamplerProcessor::loopFadeTimeParamId, 10.0f);
            return render (processor, length * 3, { { 0, noteOn() } });
        };

        expect (maxStep (renderLoop (false), 1, length * 3) > 0.2f,
                "control: without Loop Fade this seam should jump, or the test proves nothing");
        expect (maxStep (renderLoop (true), 1, length * 3) < 0.06f,
                "with Loop Fade on, every pass over the seam should stay smooth");
    }

    void runReverseLoopPointsTest()
    {
        // Four quarters at 0.1, 0.2, 0.3, 0.4. Reversed they play 0.4, 0.3,
        // 0.2, 0.1, so a loop over the reversed third quarter holds 0.2.
        juce::AudioBuffer<float> quarters (1, 4000);
        for (int i = 0; i < 4000; ++i)
            quarters.setSample (0, i, 0.1f * (float) (1 + i / 1000));

        SamplerProcessor processor;
        processor.setSample (quarters, sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::reverseParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::loopStartParamId, 0.5f);
        processor.setParamValue (SamplerProcessor::loopEndParamId, 0.75f);

        const auto out = render (processor, 12000, { { 0, noteOn() } });
        expectWithinAbsoluteError (out[500], 0.4f, 0.01f, "the reversed sample starts on the source's last quarter");

        float lo = 1.0f, hi = 0.0f;
        for (size_t i = 3500; i < out.size(); ++i)
        {
            lo = juce::jmin (lo, out[i]);
            hi = juce::jmax (hi, out[i]);
        }
        expectWithinAbsoluteError (lo, 0.2f, 0.01f, "the loop holds the reversed third quarter");
        expectWithinAbsoluteError (hi, 0.2f, 0.01f, "and nothing else");
    }

    void runRootRetuneHeldTest()
    {
        SamplerProcessor processor;
        processor.setSample (makeSine (200.0 / sampleRate, 44100), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);

        const auto crossings = [] (const std::vector<float>& s)
        {
            juce::AudioBuffer<float> b (1, (int) s.size());
            for (size_t i = 0; i < s.size(); ++i)
                b.setSample (0, (int) i, s[i]);
            return countZeroCrossings (b);
        };

        const int atRoot = crossings (render (processor, 8192, { { 0, noteOn() } }));
        processor.setParamValue (SamplerProcessor::rootParamId, 48.0f);
        const int afterMove = crossings (render (processor, 8192));

        expect (atRoot > 0, "the held note should oscillate");
        expectWithinAbsoluteError ((float) afterMove, (float) atRoot * 2.0f, 4.0f,
                                   "Root an octave lower should put the held note an octave up");
    }

private:
    // A sine at cyclesPerSample cycles per source sample.
    static juce::AudioBuffer<float> makeSine (double cyclesPerSample, int length)
    {
        juce::AudioBuffer<float> source (1, length);
        for (int i = 0; i < length; ++i)
            source.setSample (0, i, (float) std::sin (juce::MathConstants<double>::twoPi * cyclesPerSample * i));
        return source;
    }

    // Zero crossings of `note` over one block, with Root at `root`.
    int crossingsFor (int root, int note, float bendWheel = 0.0f, float bendRange = 2.0f, bool resetAfterBend = false)
    {
        SamplerProcessor processor;
        processor.setSample (makeSine (200.0 / sampleRate, 44100), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::rootParamId, (float) root);
        processor.setParamValue (SamplerProcessor::bendRangeParamId, bendRange);

        std::vector<TimedMessage> events { { 0, noteOn (note) } };
        if (bendWheel != 0.0f)
            events.push_back ({ 0, juce::MidiMessage::pitchWheel (1, juce::jlimit (0, 16383, 8192 + juce::roundToInt (bendWheel * 8192.0f))) });
        if (resetAfterBend)
            events.push_back ({ 1, juce::MidiMessage::controllerEvent (1, 121, 0) });

        // Skip the bend's few-ms glide, then count over a long stretch.
        auto all = render (processor, 4096 + 8192, events);
        juce::AudioBuffer<float> tail (1, 8192);
        for (int i = 0; i < 8192; ++i)
            tail.setSample (0, i, all[(size_t) (4096 + i)]);
        return countZeroCrossings (tail);
    }

    void runRootNoteTest()
    {
        const int reference = crossingsFor (60, 60);
        expect (reference > 0, "the reference note should oscillate");

        expectWithinAbsoluteError ((float) crossingsFor (72, 72), (float) reference, 2.0f,
                                   "with Root at 72, note 72 should play the sample at its own pitch");
        expectWithinAbsoluteError ((float) crossingsFor (72, 60), (float) reference * 0.5f, 2.0f,
                                   "with Root at 72, note 60 should play an octave down");
    }

    void runLoopPointsTest()
    {
        // Head at 0.2 for the first half, body at 0.6 after it. The loop
        // covers only the body, so once playback reaches it the head never
        // comes back.
        SamplerProcessor processor;
        processor.setSample (makeSplitSample (0.2f, 0.6f, 1000), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::loopStartParamId, 0.6f);
        processor.setParamValue (SamplerProcessor::loopEndParamId, 0.9f);

        const auto out = render (processor, 6000, { { 0, noteOn() } });
        expectWithinAbsoluteError (out[100], 0.2f, 0.01f, "the first pass starts at Start and plays the head");
        expectWithinAbsoluteError (out[700], 0.6f, 0.01f, "then reaches the body");

        float lowest = 1.0f;
        for (size_t i = 1000; i < out.size(); ++i)
            lowest = juce::jmin (lowest, out[i]);
        expectWithinAbsoluteError (lowest, 0.6f, 0.01f, "the loop wraps to Loop Start, never back into the head");

        // Loop End is clamped to End: with End at 0.75, a Loop End of 0.9
        // must not read past it. A third level past End would show it.
        juce::AudioBuffer<float> threeLevels (1, 1000);
        for (int i = 0; i < 1000; ++i)
            threeLevels.setSample (0, i, i < 500 ? 0.2f : (i < 750 ? 0.6f : 0.9f));
        SamplerProcessor clamped;
        clamped.setSample (threeLevels, sampleRate);
        prepareSettled (clamped);
        clamped.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        clamped.setParamValue (SamplerProcessor::loopStartParamId, 0.6f);
        clamped.setParamValue (SamplerProcessor::loopEndParamId, 0.9f);
        clamped.setParamValue (SamplerProcessor::endParamId, 0.75f);

        const auto clampedOut = render (clamped, 6000, { { 0, noteOn() } });
        float highest = 0.0f;
        for (size_t i = 1000; i < clampedOut.size(); ++i)
            highest = juce::jmax (highest, clampedOut[i]);
        expectLessThan (highest, 0.7f, "Loop End past End is clamped to End");
    }

    void runReverseTest()
    {
        SamplerProcessor processor;
        processor.setSample (makeSplitSample (0.2f, 0.6f, 2000), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::oneShotParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::releaseParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::reverseParamId, 1.0f);

        const auto out = render (processor, 3000, { { 0, noteOn() } });
        expectWithinAbsoluteError (out[100], 0.6f, 0.01f, "Reverse plays the sample's tail first");
        expectWithinAbsoluteError (out[1500], 0.2f, 0.01f, "and its head last");
        expectWithinAbsoluteError (out[2100], 0.0f, 0.001f, "then stops at the end of the reversed sample");

        // A ramp from 0 to 1: the output rises while playing forward, then
        // falls from the same height once Reverse flips mid-note.
        juce::AudioBuffer<float> ramp (1, 4000);
        for (int i = 0; i < 4000; ++i)
            ramp.setSample (0, i, (float) i / 4000.0f);
        SamplerProcessor flipping;
        flipping.setSample (ramp, sampleRate);
        prepareSettled (flipping);
        flipping.setParamValue (SamplerProcessor::loopParamId, 1.0f);

        auto first = render (flipping, blockSize * 2, { { 0, noteOn() } });
        flipping.setParamValue (SamplerProcessor::reverseParamId, 1.0f);
        const auto second = render (flipping, blockSize * 2);

        const float before = first.back();
        expectWithinAbsoluteError (second.front(), before, 0.01f, "the flip carries on from the same spot, no jump");
        expectLessThan (second[100], second.front(), "and heads the other way");
    }

    void runTriggerAndReleaseTest()
    {
        SamplerProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (SamplerProcessor::gainParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::attackParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::releaseParamId, 10.0f);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        processor.setSample (makeConstantSample (0.5f), sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);

        buffer.clear();
        processor.processBlock (buffer, midi);
        midi.clear();

        // A few more blocks for the attack ramp to fully settle.
        for (int i = 0; i < 5; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.5f, 0.02f,
                                   "a settled, looping note should render the source's constant level");

        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
        buffer.clear();
        processor.processBlock (buffer, midi);
        midi.clear();

        // release=10ms is well under one 512-sample block at 44.1kHz -
        // several more blocks is generously over-running the fade.
        for (int i = 0; i < 10; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.0f, 0.001f,
                                   "the voice should fully fade to silence once release completes");
    }

    void runPitchTrackingTest()
    {
        constexpr float sourceFreqHz = 200.0f;
        constexpr int sourceLength = 4410;

        juce::AudioBuffer<float> source (1, sourceLength);
        for (int i = 0; i < sourceLength; ++i)
            source.setSample (0, i, std::sin (2.0f * juce::MathConstants<float>::pi * sourceFreqHz
                                              * (float) i / (float) sampleRate));

        auto renderNote = [&] (int note)
        {
            SamplerProcessor processor;
            processor.prepareToPlay (sampleRate, blockSize);
            processor.setParamValue (SamplerProcessor::gainParamId, 0.0f);
            processor.setParamValue (SamplerProcessor::attackParamId, 0.0f);
            processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
            processor.setSample (source, sampleRate);   // copied - `source` stays valid for the next call

            juce::AudioBuffer<float> buffer (2, blockSize);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 127), 0);

            buffer.clear();
            processor.processBlock (buffer, midi);
            return buffer;
        };

        const auto atRoot = renderNote (SamplerProcessor::rootNote);
        const auto anOctaveUp = renderNote (SamplerProcessor::rootNote + 12);

        const auto crossingsAtRoot = countZeroCrossings (atRoot);
        const auto crossingsAnOctaveUp = countZeroCrossings (anOctaveUp);

        expect (crossingsAtRoot > 0, "the root note should produce an oscillating, non-silent output");
        expectWithinAbsoluteError ((float) crossingsAnOctaveUp, (float) crossingsAtRoot * 2.0f,
                                   (float) crossingsAtRoot * 0.25f + 2.0f,
                                   "a note an octave above the root should play back at ~2x the source rate - "
                                   "~2x the zero-crossings in the same number of output samples");
    }

    void runSampleAccurateMidiTimingTest()
    {
        SamplerProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (SamplerProcessor::gainParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::attackParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::releaseParamId, 0.5f);   // ~22 samples to fully decay at 44.1kHz
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        processor.setSample (makeConstantSample (0.5f), sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        // Start a note in an earlier block so it's already sustaining when
        // this block's events arrive.
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);
        buffer.clear();
        processor.processBlock (buffer, midi);
        midi.clear();

        // Within this one block: the note ends near the start, then the
        // *same* pitch starts a fresh, later note - a real gap of silence
        // should separate them. Regression test for batching every MIDI
        // event at sample 0 of the block instead of each at its own
        // metadata.samplePosition: that used to make handleNoteOn's
        // same-pitch retrigger fire immediately (at sample 0, alongside the
        // note-off), so the new voice played through the entire gap and the
        // note-on's own offset (300) was never actually where the attack
        // began - it sounded like the note had already doubled up before
        // its "real" start.
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 10);
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 300);

        buffer.clear();
        processor.processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 100), 0.0f, 0.001f,
                                   "the old voice should have fully released well before the new note-on, not "
                                   "kept sounding straight through the gap between the two events");
        expectWithinAbsoluteError (buffer.getSample (0, 300), 0.5f, 0.02f,
                                   "the new note-on must speak starting exactly at its own sample offset");
    }

    void runOneShotTest()
    {
        SamplerProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (SamplerProcessor::gainParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::attackParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::releaseParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::oneShotParamId, 1.0f);
        // loopParamId deliberately left at its default (off) - one-shot
        // means "play once through to the sample's own end," not "loop
        // forever regardless of note-off".
        processor.setSample (makeConstantSample (0.5f, 200), sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        // Let the gain ramp (0.8 default -> 1.0 target) fully settle before
        // triggering anything - same precedent as runPolyphonyTest - so the
        // level assertions below aren't muddied by a still-ramping gain
        // stage on the very block the note is triggered in.
        for (int i = 0; i < 5; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        // Triggered exactly at the root note - this test's sample-index math
        // (checking still-sounding-ness at 150, fully-ended-ness at 250
        // against a 200-sample source) assumes 1x playback rate; any other
        // note would resample at a different rate and reach the source's
        // natural end at a different sample index than these numbers assume.
        midi.addEvent (juce::MidiMessage::noteOn (1, SamplerProcessor::rootNote, (juce::uint8) 127), 0);
        // Arrives well before the 200-sample source ends - a non-one-shot
        // voice would already be well into (or past) its release by sample
        // 150 with a 1ms release.
        midi.addEvent (juce::MidiMessage::noteOff (1, SamplerProcessor::rootNote), 10);

        buffer.clear();
        processor.processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 150), 0.5f, 0.02f,
                                   "a one-shot voice should ignore note-off and keep playing at full level");
        expectWithinAbsoluteError (buffer.getSample (0, 250), 0.0f, 0.001f,
                                   "a one-shot, non-looping voice should stop once it reaches the sample's own end");
    }

    void runStartOffsetTest()
    {
        SamplerProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (SamplerProcessor::gainParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::attackParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::startParamId, 0.5f);
        processor.setSample (makeSplitSample (0.0f, 0.5f, 4410), sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        // Let the gain ramp (0.8 default -> 1.0 target) settle before
        // triggering, same precedent as runPolyphonyTest.
        for (int i = 0; i < 5; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        midi.addEvent (juce::MidiMessage::noteOn (1, SamplerProcessor::rootNote, (juce::uint8) 127), 0);
        buffer.clear();
        processor.processBlock (buffer, midi);

        // Start at 50% of a buffer whose first half is silent and second half
        // is 0.5 — the very first rendered sample must already be reading the
        // 0.5 tail, not the silent head it skipped past.
        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.5f, 0.02f,
                                   "a note triggered with Start at 50% should begin halfway into the sample");
    }

    void runStartOffsetLoopTest()
    {
        SamplerProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (SamplerProcessor::gainParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::attackParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::startParamId, 0.5f);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        processor.setSample (makeSplitSample (0.0f, 0.5f, 4410), sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        for (int i = 0; i < 5; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        midi.addEvent (juce::MidiMessage::noteOn (1, SamplerProcessor::rootNote, (juce::uint8) 127), 0);
        buffer.clear();
        processor.processBlock (buffer, midi);
        midi.clear();

        // The 0.5-level tail is ~2205 samples (~4.3 blocks) long — render well
        // past that so playback wraps the loop end several times. Every block
        // must stay at the 0.5 tail level: a wrap back to sample 0 (rather
        // than to the Start point) would drop into the silent first half.
        for (int i = 0; i < 20; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);

            expectWithinAbsoluteError (buffer.getMagnitude (0, 0, blockSize), 0.5f, 0.02f,
                                       "a looping voice with a Start offset should wrap back to the Start point, "
                                       "never replaying the skipped head");
        }
    }

    void runEndOffsetLoopTest()
    {
        SamplerProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (SamplerProcessor::gainParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::attackParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::startParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::endParamId, 0.5f);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        // First half at 0.5, second half silent — a loop that honors End
        // stays in the first half forever; one that wraps at the sample's own
        // end instead would spend half its time in the silent tail.
        processor.setSample (makeSplitSample (0.5f, 0.0f, 4410), sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        for (int i = 0; i < 5; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        midi.addEvent (juce::MidiMessage::noteOn (1, SamplerProcessor::rootNote, (juce::uint8) 127), 0);
        buffer.clear();
        processor.processBlock (buffer, midi);
        midi.clear();

        // The [0, 2205) window is ~4.3 blocks long — render well past it so
        // the loop wraps several times. Every block must stay at the 0.5
        // first-half level; dropping toward 0 would mean playback crossed End
        // into the silent tail.
        for (int i = 0; i < 20; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);

            expectWithinAbsoluteError (buffer.getMagnitude (0, 0, blockSize), 0.5f, 0.02f,
                                       "a looping voice should wrap at the End point, never crossing into the sample past End");
        }
    }

    void runReleaseIsDurationTest()
    {
        SamplerProcessor processor;
        processor.setSample (makeConstantSample (1.0f), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::decayParamId, 0.0f);
        processor.setParamValue (SamplerProcessor::sustainParamId, 0.5f);
        processor.setParamValue (SamplerProcessor::releaseParamId, 100.0f);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);

        const int offAt = 1000;
        const auto out = render (processor, offAt + msToSamples (120), { { 0, noteOn() }, { offAt, noteOff() } });

        expectWithinAbsoluteError (out[(size_t) offAt - 1], 0.5f, 0.01f, "the held note should sit at Sustain");
        // A rate sized off a full 1->0 range would have finished a release
        // from 0.5 at the 50ms mark. Ableton's Release is a duration.
        expect (out[(size_t) (offAt + msToSamples (80))] > 0.005f,
                "80ms into a 100ms Release from Sustain 0.5, the note should still be audible");
        expectWithinAbsoluteError (out[(size_t) (offAt + msToSamples (101))], 0.0f, 0.001f,
                                   "the Release should have reached silence right after its own 100ms");
    }

    void runOneShotFadeOutTest()
    {
        constexpr int length = 4410;
        SamplerProcessor processor;
        processor.setSample (makeConstantSample (0.5f, length), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::oneShotParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::releaseParamId, 10.0f);

        const int fade = msToSamples (10);
        const auto out = render (processor, length + 500, { { 0, noteOn() }, { 10, noteOff() } });

        expectWithinAbsoluteError (out[(size_t) (length - fade - 10)], 0.5f, 0.01f,
                                   "before the Fade Out window a Trigger-mode voice plays at full level, note-off or not");
        expectWithinAbsoluteError (out[(size_t) (length - fade / 2)], 0.25f, 0.01f,
                                   "halfway through the Fade Out, a linear fade sits at half level");
        expectWithinAbsoluteError (out[(size_t) length + 10], 0.0f, 0.001f, "the voice ends at End");
    }

    void runOneShotGateTest()
    {
        SamplerProcessor processor;
        processor.setSample (makeConstantSample (0.5f, 44100), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::oneShotParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::gateParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::releaseParamId, 5.0f);

        const int offAt = 1000;
        const int fade = msToSamples (5);
        const auto out = render (processor, 2000, { { 0, noteOn() }, { offAt, noteOff() } });

        expectWithinAbsoluteError (out[(size_t) offAt - 1], 0.5f, 0.01f, "full level while the key is held");
        expectWithinAbsoluteError (out[(size_t) (offAt + fade / 2)], 0.25f, 0.02f,
                                   "Gate mode's Fade Out is linear from note-off");
        expectWithinAbsoluteError (out[(size_t) (offAt + fade + 10)], 0.0f, 0.001f,
                                   "Gate mode should be silent once the Fade Out completes, long before the sample ends");
    }

    void runOneShotLatchedPerVoiceTest()
    {
        SamplerProcessor processor;
        processor.setSample (makeConstantSample (0.5f), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::releaseParamId, 1.0f);

        render (processor, 1000, { { 0, noteOn() } });

        // Flipped on while a Classic note is held: that note was triggered
        // in Classic mode and must still release on its own note-off. The
        // old global read ignored the note-off and left it looping forever.
        processor.setParamValue (SamplerProcessor::oneShotParamId, 1.0f);
        const auto out = render (processor, 1000, { { 0, noteOff() } });

        expectWithinAbsoluteError (out[999], 0.0f, 0.001f,
                                   "a note triggered in Classic mode should still release after One-Shot is switched on");
    }

    void runRetriggerDeclickTest()
    {
        SamplerProcessor processor;
        processor.setSample (makeConstantSample (0.5f), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
        processor.setParamValue (SamplerProcessor::attackParamId, 10.0f);
        processor.setParamValue (SamplerProcessor::releaseParamId, 500.0f);

        const int retriggerAt = 3000;
        const auto out = render (processor, 4000, { { 0, noteOn() }, { retriggerAt, noteOn() } });

        expect (out[(size_t) retriggerAt] > 0.4f, "the old sound should still be fading out at the retrigger sample, not cut");
        expect (maxStep (out, retriggerAt - 10, retriggerAt + 500) < 0.02f,
                "a retrigger should crossfade with no sample-to-sample jump");
    }

    void runEndDeclickTest()
    {
        SamplerProcessor processor;
        processor.setSample (makeConstantSample (0.5f), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::endParamId, 0.5f);

        const auto out = render (processor, 3000, { { 0, noteOn() } });

        expect (maxStep (out, 2000, 2400) < 0.05f, "a voice reaching End with Loop off should fade, not cut");
        expectWithinAbsoluteError (out[2300], 0.0f, 0.001f, "and be silent past End");
    }

    void runSampleSwapWhileRingingTest()
    {
        SamplerProcessor processor;
        processor.setSample (makeConstantSample (0.5f, 44100), sampleRate);
        prepareSettled (processor);
        processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);

        render (processor, 20000, { { 0, noteOn() } });

        // The ringing voice sits ~20000 samples in, far past this buffer's end.
        processor.setSample (makeConstantSample (0.5f, 1000), sampleRate);
        const auto afterSwap = render (processor, 2000);

        bool allSilent = true;
        for (auto s : afterSwap)
            allSilent = allSilent && std::isfinite (s) && std::abs (s) < 1.0e-6f;
        expect (allSilent, "the old voice should be silenced by the sample swap, never read past the new buffer");

        const auto fresh = render (processor, 500, { { 0, noteOn() } });
        expectWithinAbsoluteError (fresh[100], 0.5f, 0.01f, "a new note on the new sample should play normally");
    }

    void runLoopFadeSeamTest (float startFraction)
    {
        // 220Hz over a 0.25..0.47 or 0..0.47 window: neither holds a whole
        // number of periods, so the bare loop seam jumps by most of the
        // waveform's full swing.
        constexpr int length = 4410;
        juce::AudioBuffer<float> sine (1, length);
        for (int i = 0; i < length; ++i)
            sine.setSample (0, i, std::sin (2.0f * juce::MathConstants<float>::pi * 220.0f * (float) i / (float) sampleRate));

        auto renderLoop = [&] (bool fade)
        {
            SamplerProcessor processor;
            processor.setSample (sine, sampleRate);
            prepareSettled (processor);
            processor.setParamValue (SamplerProcessor::loopParamId, 1.0f);
            processor.setParamValue (SamplerProcessor::startParamId, startFraction);
            processor.setParamValue (SamplerProcessor::endParamId, 0.47f);
            processor.setParamValue (SamplerProcessor::loopFadeParamId, fade ? 1.0f : 0.0f);
            processor.setParamValue (SamplerProcessor::loopFadeTimeParamId, 10.0f);
            return render (processor, length * 3, { { 0, noteOn() } });
        };

        // A 220Hz full-scale sine moves at most ~0.031 per sample.
        expect (maxStep (renderLoop (false), 1, length * 3) > 0.2f,
                "control: without Loop Fade this seam should jump, or the test proves nothing");
        expect (maxStep (renderLoop (true), 1, length * 3) < 0.06f,
                "with Loop Fade on, every pass over the seam should stay smooth");
    }
};

static SamplerProcessorTests samplerProcessorTests;

} // namespace loom
