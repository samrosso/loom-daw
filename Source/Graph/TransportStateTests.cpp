#include "TransportState.h"

#include <juce_core/juce_core.h>

namespace loom
{

/**
    Arrangement panel, phase 1: seek, loop region, end of song and the jump
    counter on TransportState, driven by hand the way LoomAudioEngine drives
    it (applyPendingSeek, then samplesUntilBoundary, advance,
    handleBoundaryAfterAdvance). LoomAudioEngineTests.cpp covers the same
    rules through the real engine loop.
*/
class TransportStateTests final : public juce::UnitTest
{
public:
    TransportStateTests() : juce::UnitTest ("TransportState", "Loom") {}

    void runTest() override
    {
        // 48kHz at 120 BPM: one beat is exactly 24000 samples.
        constexpr double sampleRate = 48000.0;
        constexpr int64_t samplesPerBeat = 24000;

        auto makeTransport = [&] (TransportState& t)
        {
            t.setSampleRate (sampleRate);
            t.setTempo (120.0);
            t.play();
        };

        // One engine pass, exactly as LoomAudioEngine runs it.
        auto pass = [] (TransportState& t, int maxSamples)
        {
            t.applyPendingSeek();
            const int n = t.samplesUntilBoundary (maxSamples);
            const auto before = t.getSamplePosition();
            t.advance (n);
            t.handleBoundaryAfterAdvance (before);
            return n;
        };

        beginTest ("a seek is only applied at the start of the next sub-block, and bumps the jump counter");
        {
            TransportState t;
            makeTransport (t);
            t.advance (1000);
            t.requestSeekBeats (8.0);
            expectEquals (t.getSamplePosition(), (int64_t) 1000, "requestSeek must not move the clock by itself");
            expectEquals ((int) t.getJumpCount(), 0);

            expect (t.applyPendingSeek());
            expectEquals (t.getSamplePosition(), 8 * samplesPerBeat);
            expectEquals ((int) t.getJumpCount(), 1);
            expect (! t.applyPendingSeek(), "a seek is applied once");
        }

        beginTest ("the loop wraps on the exact sample, and the jump counter counts each wrap");
        {
            TransportState t;
            makeTransport (t);
            t.setSongRegion (true, 16.0, true, 0.0, 1.0);   // a one-beat loop

            // A device buffer larger than the loop itself.
            int total = 0;
            const int first = pass (t, 32768);
            total += first;
            expectEquals (first, (int) samplesPerBeat, "the pass must be clamped to end exactly on loop end");
            expectEquals (t.getSamplePosition(), (int64_t) 0, "and then wrap to loop start");
            expectEquals ((int) t.getJumpCount(), 1);

            const int second = pass (t, 32768 - total);
            expectEquals (second, 32768 - (int) samplesPerBeat);
            expectEquals (t.getSamplePosition(), (int64_t) second);
            expect (t.isPlaying());
        }

        beginTest ("playback that starts after loop end plays on to song end and stops back at bar 1");
        {
            TransportState t;
            makeTransport (t);
            t.setSongRegion (true, 8.0, true, 0.0, 4.0);
            t.requestSeekBeats (6.0);

            const int n = pass (t, 100000);
            expectEquals (n, (int) (2 * samplesPerBeat), "clamped to the song end, not the loop end it is past");
            expect (! t.isPlaying(), "the song end must stop the transport");
            expectEquals (t.getSamplePosition(), (int64_t) 0);
            expect (t.consumeAutoStopped(), "the auto-stop must be reported once");
            expect (! t.consumeAutoStopped());
            expectEquals ((int) t.getJumpCount(), 2, "one for the seek, one for the song-end stop");
        }

        beginTest ("a sample-rate change keeps the song position and counts as a jump");
        {
            TransportState t;
            makeTransport (t);
            t.advance (10 * samplesPerBeat);   // beat 10 at 48k

            t.setSampleRate (44100.0);
            expectEquals ((int) t.getJumpCount(), 0, "nothing moves until the next pass");

            expect (t.applyPendingSeek());
            expectEquals (t.getSamplePosition(), (int64_t) (10 * 22050), "beat 10 at 44.1k, not the old sample count");
            expectEquals ((int) t.getJumpCount(), 1);
            expect (t.isPlaying(), "a rate change must not stop playback");
        }

        beginTest ("a sample-rate change at the top parks no seek");
        {
            TransportState t;
            makeTransport (t);
            t.setSampleRate (96000.0);
            expect (! t.applyPendingSeek());
            expectEquals (t.getSamplePosition(), (int64_t) 0);
        }
    }
};

static TransportStateTests transportStateTests;

} // namespace loom
