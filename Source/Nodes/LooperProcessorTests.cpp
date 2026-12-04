#include "LooperProcessor.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <functional>

namespace loom
{

namespace
{
    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;
    using State = LooperProcessor::State;

    // A distinct, small value per absolute sample index, so a misplaced
    // sample shows up as a wrong value rather than a plausible one.
    float pattern (juce::int64 n)
    {
        return (float) ((n % 997) + 1) * 1.0e-4f;
    }

    // Thru is set before prepareToPlay so its smoother starts settled at 0:
    // the output is then the loop alone, sample for sample.
    void prepareQuiet (LooperProcessor& looper, float feedbackValue = 1.0f)
    {
        looper.setParamValue (LooperProcessor::thruParamId, 0.0f);
        looper.setParamValue (LooperProcessor::feedbackParamId, feedbackValue);
        looper.prepareToPlay (sampleRate, blockSize);
    }

    // Renders one block with `input(absoluteIndex)` on both channels and
    // returns the left output. `start` is the absolute index of sample 0.
    juce::AudioBuffer<float> renderBlock (LooperProcessor& looper, juce::int64 start,
                                          const std::function<float (juce::int64)>& input,
                                          juce::MidiBuffer midi = {})
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        for (int i = 0; i < blockSize; ++i)
        {
            const float v = input (start + i);
            buffer.setSample (0, i, v);
            buffer.setSample (1, i, v);
        }
        looper.processBlock (buffer, midi);
        return buffer;
    }

    float silence (juce::int64) { return 0.0f; }
}

/**
    Offline render tests for LooperProcessor. Free-mode tests run with no
    play head; Sync tests drive a TransportState directly, the same way
    ResamplerProcessorTests does. 120 bpm at 44.1 kHz makes one 4/4 bar
    exactly 88200 samples, which is not a whole number of 512-sample
    blocks, so every bar line lands mid-block.
*/
class LooperProcessorTests final : public juce::UnitTest
{
public:
    LooperProcessorTests() : juce::UnitTest ("LooperProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("a Free take loops back sample for sample from the press that ended it");
        runFreeTakeLoopsExactly();

        beginTest ("overdub adds a layer; undo and redo toggle it; overdubbing an undone layer discards it");
        runOverdubUndoRedo();

        beginTest ("the wrap from a take's last sample to its first is continuous");
        runSeamIsContinuous();

        beginTest ("overdub punch in ramps instead of stepping");
        runPunchInRamps();

        beginTest ("Feedback scales the existing loop on each overdub pass");
        runFeedbackDecays();

        beginTest ("Play/Stop silences and restarts a Free loop from the top; Clear empties it");
        runPlayStopAndClear();

        beginTest ("Trigger In notes map C, C#, D, D# to Record, Play/Stop, Undo, Clear");
        runMidiTriggerNotes();

        beginTest ("a Sync take waits for Play, spans exactly Length bars and plays phase-locked through a seek");
        runSyncTakeIsBarLockedAndPhaseLocked();

        beginTest ("an Auto-length Sync take ends on the bar after the second press");
        runSyncAutoLengthEndsOnNextBar();

        beginTest ("changing Length mid-take applies to the take in progress, and progress is published");
        runSyncLengthChangeMidTake();

        beginTest ("a Length off the bar grid ends the take on its exact beat and loops in phase");
        runSyncOffBarLengthEndsOnTheBeat();

        beginTest ("shortening Length below the take so far ends it on the next bar line");
        runSyncLengthShortenedBelowTake();

        beginTest ("shortening Length on a playing Sync loop plays the take's head; Auto brings it all back");
        runSyncLengthShortensPlayingLoop();

        beginTest ("a Length longer than the take repeats the take inside the window");
        runSyncLengthLongerRepeatsTheTake();

        beginTest ("Length changes and window cuts on a playing loop do not click");
        runSyncLengthChangeIsSmooth();

        beginTest ("stopping the transport discards an unfinished Sync take");
        runSyncTakeDiscardedOnStop();
    }

private:
    void runFreeTakeLoopsExactly()
    {
        LooperProcessor looper;
        prepareQuiet (looper);

        constexpr int takeBlocks = 4;
        constexpr int loopLength = takeBlocks * blockSize;

        looper.queueAction (LooperProcessor::Action::record);
        for (int b = 0; b < takeBlocks; ++b)
            renderBlock (looper, b * blockSize, pattern);

        expect (looper.getState() == State::recording);
        expectWithinAbsoluteError (looper.getLengthSeconds(), (float) (loopLength / sampleRate), 1.0e-6f);

        looper.queueAction (LooperProcessor::Action::record);

        // First pass fades in over 5 ms; the second must be exact past the
        // 5 ms head the seam crossfade rewrote.
        for (int b = 0; b < takeBlocks; ++b)
            renderBlock (looper, 0, silence);

        expect (looper.getState() == State::playing);

        constexpr int seamEnd = 256;
        bool exact = true;
        for (int b = 0; b < takeBlocks; ++b)
        {
            const auto out = renderBlock (looper, 0, silence);
            for (int i = 0; i < blockSize; ++i)
                if (b * blockSize + i >= seamEnd)
                    exact = exact && std::abs (out.getSample (0, i) - pattern (b * blockSize + i)) < 1.0e-7f
                                  && std::abs (out.getSample (1, i) - pattern (b * blockSize + i)) < 1.0e-7f;
        }
        expect (exact, "second pass should replay the take exactly");
    }

    // Renders one full loop pass of `blocks` blocks and returns the last
    // sample of the pass, for DC-valued tests.
    static float renderPass (LooperProcessor& looper, int blocks, float dc)
    {
        float last = 0.0f;
        for (int b = 0; b < blocks; ++b)
            last = renderBlock (looper, 0, [dc] (juce::int64) { return dc; }).getSample (0, blockSize - 1);
        return last;
    }

    // Records a DC take of `blocks` blocks, ends it, and renders one more
    // pass so the fade-in is behind us. The input keeps going through that
    // pass, as a real one would, so the seam crossfade leaves the DC intact.
    static void recordDcTake (LooperProcessor& looper, int blocks, float dc)
    {
        looper.queueAction (LooperProcessor::Action::record);
        renderPass (looper, blocks, dc);
        looper.queueAction (LooperProcessor::Action::record);
        renderPass (looper, blocks, dc);
    }

    void runOverdubUndoRedo()
    {
        LooperProcessor looper;
        prepareQuiet (looper);
        constexpr int blocks = 4;

        recordDcTake (looper, blocks, 0.25f);
        expectWithinAbsoluteError (renderPass (looper, blocks, 0.0f), 0.25f, 1.0e-6f);
        expect (! looper.canUndo());

        looper.queueAction (LooperProcessor::Action::record);   // overdub
        renderPass (looper, blocks, 0.5f);
        expect (looper.getState() == State::overdubbing);
        looper.queueAction (LooperProcessor::Action::record);   // back to play
        expectWithinAbsoluteError (renderPass (looper, blocks, 0.0f), 0.75f, 1.0e-6f);
        expect (looper.canUndo());

        looper.queueAction (LooperProcessor::Action::undo);
        expectWithinAbsoluteError (renderPass (looper, blocks, 0.0f), 0.25f, 1.0e-6f);
        expect (looper.canRedo());

        looper.queueAction (LooperProcessor::Action::undo);     // redo
        expectWithinAbsoluteError (renderPass (looper, blocks, 0.0f), 0.75f, 1.0e-6f);

        looper.queueAction (LooperProcessor::Action::undo);
        renderPass (looper, blocks, 0.0f);

        // New layer over the undone one: the undone 0.5 is gone for good.
        looper.queueAction (LooperProcessor::Action::record);
        renderPass (looper, blocks, 0.125f);
        looper.queueAction (LooperProcessor::Action::record);
        expectWithinAbsoluteError (renderPass (looper, blocks, 0.0f), 0.375f, 1.0e-6f);

        looper.queueAction (LooperProcessor::Action::undo);
        expectWithinAbsoluteError (renderPass (looper, blocks, 0.0f), 0.25f, 1.0e-6f);
    }

    void runSeamIsContinuous()
    {
        LooperProcessor looper;
        prepareQuiet (looper);
        constexpr int blocks = 4;

        // 440 Hz does not fit 2048 samples a whole number of times, so a
        // hard cut at the wrap would jump by up to the full amplitude.
        auto sine = [] (juce::int64 n) { return 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * 440.0 * (double) n / sampleRate); };
        constexpr float maxNaturalStep = 0.5f * juce::MathConstants<float>::twoPi * 440.0f / (float) sampleRate;

        juce::int64 n = 0;
        looper.queueAction (LooperProcessor::Action::record);
        for (int b = 0; b < blocks; ++b, n += blockSize)
            renderBlock (looper, n, sine);
        looper.queueAction (LooperProcessor::Action::record);
        for (int b = 0; b < blocks; ++b, n += blockSize)
            renderBlock (looper, n, sine);   // the live input carries on, as it would

        float previous = renderBlock (looper, 0, silence).getSample (0, blockSize - 1);
        float worst = 0.0f;
        for (int b = 1; b < 2 * blocks; ++b)
        {
            const auto out = renderBlock (looper, 0, silence);
            for (int i = 0; i < blockSize; ++i)
            {
                worst = juce::jmax (worst, std::abs (out.getSample (0, i) - previous));
                previous = out.getSample (0, i);
            }
        }
        expectLessThan (worst, maxNaturalStep * 1.5f, "the loop point should not click");
    }

    void runPunchInRamps()
    {
        LooperProcessor looper;
        prepareQuiet (looper);
        constexpr int blocks = 4;

        recordDcTake (looper, blocks, 0.25f);
        looper.queueAction (LooperProcessor::Action::record);
        renderPass (looper, blocks, 0.5f);
        looper.queueAction (LooperProcessor::Action::record);

        float previous = 0.25f;
        float worst = 0.0f;
        for (int b = 0; b < blocks; ++b)
        {
            const auto out = renderBlock (looper, 0, silence);
            for (int i = 0; i < blockSize; ++i)
            {
                worst = juce::jmax (worst, std::abs (out.getSample (0, i) - previous));
                previous = out.getSample (0, i);
            }
        }
        expectLessThan (worst, 0.01f, "the punch-in edge should be a ramp, not a 0.5 step");
        expectWithinAbsoluteError (previous, 0.75f, 1.0e-6f);
    }

    void runFeedbackDecays()
    {
        LooperProcessor looper;
        prepareQuiet (looper, 0.5f);
        constexpr int blocks = 4;

        recordDcTake (looper, blocks, 0.4f);

        looper.queueAction (LooperProcessor::Action::record);
        renderPass (looper, blocks, 0.0f);
        looper.queueAction (LooperProcessor::Action::record);
        expectWithinAbsoluteError (renderPass (looper, blocks, 0.0f), 0.2f, 1.0e-6f);
    }

    void runPlayStopAndClear()
    {
        LooperProcessor looper;
        prepareQuiet (looper);
        constexpr int blocks = 4;

        looper.queueAction (LooperProcessor::Action::record);
        for (int b = 0; b < blocks; ++b)
            renderBlock (looper, b * blockSize, pattern);
        looper.queueAction (LooperProcessor::Action::playStop);   // finish, then stop
        renderBlock (looper, 0, silence);

        expect (looper.getState() == State::stopped);
        expectWithinAbsoluteError (renderBlock (looper, 0, silence).getMagnitude (0, blockSize), 0.0f, 1.0e-9f);

        // Play restarts from the top: one block in, the fade is done and the
        // second block is the take's second block exactly.
        looper.queueAction (LooperProcessor::Action::playStop);
        renderBlock (looper, 0, silence);
        const auto out = renderBlock (looper, 0, silence);
        bool exact = true;
        for (int i = 0; i < blockSize; ++i)
            exact = exact && std::abs (out.getSample (0, i) - pattern (blockSize + i)) < 1.0e-7f;
        expect (exact, "Play should restart a Free loop from its first sample");

        looper.queueAction (LooperProcessor::Action::clear);
        const auto fading = renderBlock (looper, 0, silence);
        expectWithinAbsoluteError (fading.getSample (0, blockSize - 1), 0.0f, 1.0e-9f);
        expect (looper.getState() == State::empty);
        expectWithinAbsoluteError (looper.getLengthSeconds(), 0.0f, 1.0e-9f);
    }

    void runMidiTriggerNotes()
    {
        LooperProcessor looper;
        prepareQuiet (looper);

        auto noteAt = [] (int note, int offset)
        {
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 100), offset);
            return midi;
        };

        renderBlock (looper, 0, pattern, noteAt (36, 100));        // C: record, mid-block
        expect (looper.getState() == State::recording);
        expectWithinAbsoluteError (looper.getLengthSeconds(), (float) ((blockSize - 100) / sampleRate), 1.0e-6f);

        renderBlock (looper, 0, pattern, noteAt (61, 0));          // C#: finish and stop
        expect (looper.getState() == State::stopped);

        renderBlock (looper, 0, silence, noteAt (49, 0));          // C#: play
        expect (looper.getState() == State::playing);

        renderBlock (looper, 0, silence, noteAt (48, 0));          // C: overdub
        expect (looper.getState() == State::overdubbing);
        renderBlock (looper, 0, silence, noteAt (50, 0));          // D: undo ends the overdub
        expect (looper.getState() == State::playing);
        expect (looper.canRedo());

        renderBlock (looper, 0, silence, noteAt (64, 0));          // E: ignored
        expect (looper.getState() == State::playing);

        renderBlock (looper, 0, silence, noteAt (51, 0));          // D#: clear
        renderBlock (looper, 0, silence);
        expect (looper.getState() == State::empty);
    }

    // 120 bpm: 22050 samples a beat, 88200 a bar.
    static constexpr juce::int64 barSamples = 88200;

    static void prepareSync (LooperProcessor& looper, TransportState& transport, float lengthBeats)
    {
        transport.setSampleRate (sampleRate);
        transport.setTempo (120.0);
        transport.stop();
        looper.setPlayHead (&transport);
        looper.setParamValue (LooperProcessor::modeParamId, 1.0f);
        looper.setParamValue (LooperProcessor::lengthParamId, lengthBeats);
        prepareQuiet (looper);
    }

    // Renders blocks with the transport rolling until `untilSample`,
    // feeding pattern(absolute) and calling `onBlock` before each block.
    static void roll (LooperProcessor& looper, TransportState& transport, juce::int64& now, juce::int64 untilSample,
                      const std::function<float (juce::int64)>& input,
                      const std::function<void (const juce::AudioBuffer<float>&, juce::int64)>& check = {})
    {
        while (now < untilSample)
        {
            const auto out = renderBlock (looper, now, input);
            if (check)
                check (out, now);
            transport.advance (blockSize);
            now += blockSize;
        }
    }

    void runSyncTakeIsBarLockedAndPhaseLocked()
    {
        LooperProcessor looper;
        TransportState transport;
        prepareSync (looper, transport, 4.0f);   // 1 bar

        looper.queueAction (LooperProcessor::Action::record);
        renderBlock (looper, 0, pattern);
        expect (looper.getState() == State::waitingToRecord, "a Sync take waits while the transport is stopped");

        transport.play();
        juce::int64 now = 0;
        roll (looper, transport, now, barSamples + 2 * blockSize, pattern);

        expect (looper.getState() == State::playing);
        expect (looper.isSyncedLoop());
        expectWithinAbsoluteError (looper.getLengthBeats(), 4.0f, 1.0e-6f);
        expectWithinAbsoluteError (looper.getLengthSeconds(), (float) (barSamples / sampleRate), 1.0e-6f);

        // Bar 2 onwards replays bar 1: out(n) == pattern(n mod bar), once
        // past the 5 ms fade-in at the bar line and outside the seam head.
        bool locked = true;
        juce::String firstMiss;
        auto expectLocked = [&locked, &firstMiss] (const juce::AudioBuffer<float>& out, juce::int64 start)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                // The first 5 ms of the loop is the seam crossfade's, not bar 1's.
                if ((start + i) % barSamples < 256)
                    continue;
                const bool ok = std::abs (out.getSample (0, i) - pattern ((start + i) % barSamples)) < 1.0e-7f;
                if (! ok && firstMiss.isEmpty())
                    firstMiss = "at " + juce::String (start + i) + " got " + juce::String (out.getSample (0, i), 6)
                              + " want " + juce::String (pattern ((start + i) % barSamples), 6);
                locked = locked && ok;
            }
        };
        roll (looper, transport, now, 2 * barSamples, silence, expectLocked);
        expect (locked, "the loop should replay bar 1 in phase with the song " + firstMiss);

        // A seek keeps phase: the loop index comes from the song position.
        transport.requestSeek (5 * barSamples + 12345);
        transport.applyPendingSeek();
        now = 5 * barSamples + 12345;
        locked = true;
        roll (looper, transport, now, now + 8 * blockSize, silence, expectLocked);
        expect (locked, "the loop should stay phase-locked after a seek " + firstMiss);
    }

    void runSyncAutoLengthEndsOnNextBar()
    {
        LooperProcessor looper;
        TransportState transport;
        prepareSync (looper, transport, 0.0f);   // Auto

        transport.play();
        juce::int64 now = 0;

        // Pressed mid bar 1: the take starts on bar 2's line.
        roll (looper, transport, now, 40000, pattern);
        looper.queueAction (LooperProcessor::Action::record);
        roll (looper, transport, now, barSamples + blockSize, pattern);
        expect (looper.getState() == State::recording);

        // Second press mid bar 3: the take ends on bar 4's line, 2 bars long.
        roll (looper, transport, now, 2 * barSamples + 30000, pattern);
        looper.queueAction (LooperProcessor::Action::record);
        renderBlock (looper, now, pattern);
        expect (looper.isStopPending());
        transport.advance (blockSize);
        now += blockSize;
        roll (looper, transport, now, 3 * barSamples + blockSize, pattern);

        expect (looper.getState() == State::playing);
        expectWithinAbsoluteError (looper.getLengthBeats(), 8.0f, 1.0e-6f);
        expectWithinAbsoluteError (looper.getLengthSeconds(), (float) (2 * barSamples / sampleRate), 1.0e-6f);
    }

    void runSyncLengthChangeMidTake()
    {
        LooperProcessor looper;
        TransportState transport;
        prepareSync (looper, transport, 16.0f);   // 4 bars

        looper.queueAction (LooperProcessor::Action::record);
        transport.play();
        juce::int64 now = 0;
        roll (looper, transport, now, barSamples / 2, pattern);
        expectWithinAbsoluteError (looper.getTargetBeats(), 16.0f, 1.0e-6f);
        expectWithinAbsoluteError (looper.getPositionFraction(), 0.125f, 0.01f);

        // Down to 1 bar during bar 1: the take ends on bar 2's line.
        looper.setParamValue (LooperProcessor::lengthParamId, 4.0f);
        roll (looper, transport, now, barSamples + 2 * blockSize, pattern);
        expect (looper.getState() == State::playing);
        expectWithinAbsoluteError (looper.getLengthBeats(), 4.0f, 1.0e-6f);
    }

    void runSyncOffBarLengthEndsOnTheBeat()
    {
        LooperProcessor looper;
        TransportState transport;
        prepareSync (looper, transport, 6.5f);   // 1.2.2: a bar, two beats and two sixteenths

        constexpr juce::int64 takeSamples = 143325;   // 6.5 beats at 22050 a beat
        looper.queueAction (LooperProcessor::Action::record);
        transport.play();
        juce::int64 now = 0;
        roll (looper, transport, now, takeSamples - blockSize, pattern);
        expect (looper.getState() == State::recording, "the take runs past the bar line");
        roll (looper, transport, now, takeSamples + blockSize, pattern);

        expect (looper.getState() == State::playing);
        expectWithinAbsoluteError (looper.getLengthBeats(), 6.5f, 1.0e-6f);
        expectWithinAbsoluteError (looper.getLengthSeconds(), (float) (takeSamples / sampleRate), 1.0e-6f);

        // From the second pass on, out(n) == pattern(n mod take), skipping
        // the seam head and one sample of rounding at the wrap.
        bool locked = true;
        juce::String firstMiss;
        roll (looper, transport, now, 3 * takeSamples, silence,
              [&locked, &firstMiss] (const juce::AudioBuffer<float>& out, juce::int64 start)
              {
                  for (int i = 0; i < blockSize; ++i)
                  {
                      const auto phase = (start + i) % takeSamples;
                      if (start + i < takeSamples || phase < 256 || phase >= takeSamples - 1)
                          continue;
                      const bool ok = std::abs (out.getSample (0, i) - pattern (phase)) < 1.0e-6f;
                      if (! ok && firstMiss.isEmpty())
                          firstMiss = "at " + juce::String (start + i);
                      locked = locked && ok;
                  }
              });
        expect (locked, "the loop should replay the take in phase " + firstMiss);
    }

    void runSyncLengthShortenedBelowTake()
    {
        LooperProcessor looper;
        TransportState transport;
        prepareSync (looper, transport, 16.0f);   // 4 bars

        looper.queueAction (LooperProcessor::Action::record);
        transport.play();
        juce::int64 now = 0;
        roll (looper, transport, now, barSamples / 2 + 4 * blockSize, pattern);

        // Two beats in, cut to one: the take ends on bar 2's line, not now.
        looper.setParamValue (LooperProcessor::lengthParamId, 1.0f);
        roll (looper, transport, now, now + blockSize, pattern);
        expect (looper.getState() == State::recording);
        expect (looper.isStopPending());

        roll (looper, transport, now, barSamples + 2 * blockSize, pattern);
        expect (looper.getState() == State::playing);
        expectWithinAbsoluteError (looper.getLengthSeconds(), (float) (barSamples / sampleRate), 1.0e-6f);

        // The take holds the whole bar; Length plays its first beat.
        expectWithinAbsoluteError (looper.getLengthBeats(), 1.0f, 1.0e-6f);
    }

    // Records a 1-bar Sync take of pattern() and rolls into its second
    // pass. Returns the sample the transport is at.
    juce::int64 recordOneBarTake (LooperProcessor& looper, TransportState& transport)
    {
        prepareSync (looper, transport, 4.0f);
        looper.queueAction (LooperProcessor::Action::record);
        transport.play();
        juce::int64 now = 0;
        roll (looper, transport, now, barSamples + 2 * blockSize, pattern);
        expect (looper.getState() == State::playing);
        return now;
    }

    // Checks out(n) against want(n) over [from, until), skipping samples
    // `skip` says are inside a fade.
    void expectLoopPlays (LooperProcessor& looper, TransportState& transport, juce::int64& now, juce::int64 until,
                          const std::function<float (juce::int64)>& want, const std::function<bool (juce::int64)>& skip,
                          const juce::String& what)
    {
        bool ok = true;
        juce::String firstMiss;
        roll (looper, transport, now, until, silence,
              [&] (const juce::AudioBuffer<float>& out, juce::int64 start)
              {
                  for (int i = 0; i < blockSize; ++i)
                  {
                      const auto n = start + i;
                      if (skip (n))
                          continue;
                      const bool match = std::abs (out.getSample (0, i) - want (n)) < 1.0e-6f;
                      if (! match && firstMiss.isEmpty())
                          firstMiss = " at " + juce::String (n) + " got " + juce::String (out.getSample (0, i), 6)
                                    + " want " + juce::String (want (n), 6);
                      ok = ok && match;
                  }
              });
        expect (ok, what + firstMiss);
    }

    void runSyncLengthShortensPlayingLoop()
    {
        LooperProcessor looper;
        TransportState transport;
        auto now = recordOneBarTake (looper, transport);

        // Down to one beat at bar 3: windows still start on the take's
        // first bar line, so every beat replays the take's first beat.
        constexpr juce::int64 beat = barSamples / 4;
        roll (looper, transport, now, 2 * barSamples - blockSize, silence);
        looper.setParamValue (LooperProcessor::lengthParamId, 1.0f);
        roll (looper, transport, now, 2 * barSamples + blockSize, silence);
        expectWithinAbsoluteError (looper.getLengthBeats(), 1.0f, 1.0e-6f);
        expectWithinAbsoluteError (looper.getLengthSeconds(), (float) (barSamples / sampleRate), 1.0e-6f,
                                   "the take itself is kept whole");

        // Skips each pass's 5 ms head fade, where the cut beat fades out.
        expectLoopPlays (looper, transport, now, 3 * barSamples,
                         [] (juce::int64 n) { return pattern (n % beat); },
                         [] (juce::int64 n) { return n % beat < 256; },
                         "a one-beat window should replay beat 1");

        // Back to Auto: the whole bar plays again, in phase.
        looper.setParamValue (LooperProcessor::lengthParamId, 0.0f);
        roll (looper, transport, now, 3 * barSamples + 2 * blockSize, silence);
        expectWithinAbsoluteError (looper.getLengthBeats(), 4.0f, 1.0e-6f);
        expectLoopPlays (looper, transport, now, 5 * barSamples,
                         [] (juce::int64 n) { return pattern (n % barSamples); },
                         [] (juce::int64 n) { return n % barSamples < 256; },
                         "Auto should bring the whole take back");
    }

    void runSyncLengthLongerRepeatsTheTake()
    {
        LooperProcessor looper;
        TransportState transport;
        auto now = recordOneBarTake (looper, transport);

        // 6 beats over a 4-beat take: each window plays the take, then its
        // first two beats. Windows start on the take's first bar line.
        constexpr juce::int64 beat = barSamples / 4;
        constexpr juce::int64 window = 6 * beat;
        looper.setParamValue (LooperProcessor::lengthParamId, 6.0f);
        roll (looper, transport, now, window + blockSize, silence);
        expectLoopPlays (looper, transport, now, 5 * window,
                         [] (juce::int64 n) { return pattern ((n % window) % barSamples); },
                         [] (juce::int64 n)
                         {
                             const auto p = n % window;
                             return p < 256 || (p >= barSamples && p < barSamples + 256);
                         },
                         "a 6-beat window should play the take, then its first 2 beats");
        expectWithinAbsoluteError (looper.getLengthBeats(), 6.0f, 1.0e-6f);
    }

    void runSyncLengthChangeIsSmooth()
    {
        // A triangle take, 0 up to 1 and back over the bar: smooth, and its
        // own wrap is continuous, so any hard cut would show as a step.
        LooperProcessor looper;
        TransportState transport;
        prepareSync (looper, transport, 4.0f);
        const auto triangle = [] (juce::int64 n)
        {
            const auto p = (float) (n % barSamples) / (float) barSamples;
            return p < 0.5f ? 2.0f * p : 2.0f - 2.0f * p;
        };
        looper.queueAction (LooperProcessor::Action::record);
        transport.play();
        juce::int64 now = 0;
        roll (looper, transport, now, barSamples + 2 * blockSize, triangle);
        expect (looper.getState() == State::playing);

        float worstStep = 0.0f;
        float lastOut = 0.0f;
        bool first = true;
        auto track = [&] (const juce::AudioBuffer<float>& out, juce::int64)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const float v = out.getSample (0, i);
                if (! first)
                    worstStep = juce::jmax (worstStep, std::abs (v - lastOut));
                lastOut = v;
                first = false;
            }
        };

        // Mid-pass changes to 1.2.0, then 0.3.0: each window cuts the take
        // away from its zero crossing, and each change jumps the play head.
        constexpr juce::int64 beat = barSamples / 4;
        roll (looper, transport, now, 2 * barSamples + beat + 5000, triangle, track);
        looper.setParamValue (LooperProcessor::lengthParamId, 6.0f);
        roll (looper, transport, now, 4 * barSamples + 3000, triangle, track);
        looper.setParamValue (LooperProcessor::lengthParamId, 3.0f);
        roll (looper, transport, now, 7 * barSamples, triangle, track);

        // A full swing over the 220-sample fade moves under 0.005 a sample.
        expect (worstStep < 0.01f, "no Length change or window cut may click, worst step "
                                       + juce::String (worstStep, 5));
        expectWithinAbsoluteError (looper.getLengthBeats(), 3.0f, 1.0e-6f);
    }

    void runSyncTakeDiscardedOnStop()
    {
        LooperProcessor looper;
        TransportState transport;
        prepareSync (looper, transport, 32.0f);   // 8 bars

        looper.queueAction (LooperProcessor::Action::record);
        transport.play();
        juce::int64 now = 0;
        roll (looper, transport, now, 10 * blockSize, pattern);
        expect (looper.getState() == State::recording);

        transport.stop();
        renderBlock (looper, 0, pattern);
        expect (looper.getState() == State::empty);
    }
};

static LooperProcessorTests looperProcessorTests;

} // namespace loom
