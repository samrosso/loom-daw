#include "ResamplerProcessor.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <memory>
#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    // Unique value per absolute sample, so alignment shows.
    void fillIndexed (juce::AudioBuffer<float>& buffer, juce::int64& startIndex)
    {
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const float v = (float) (startIndex + i);
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.setSample (ch, i, v);
        }
        startIndex += buffer.getNumSamples();
    }
}

/**
    ResamplerProcessor harness. bpm 60 makes a beat
    44100 samples. That saturates pre-roll before boundaries.
*/
class ResamplerProcessorTests final : public juce::UnitTest
{
public:
    ResamplerProcessorTests() : juce::UnitTest ("ResamplerProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("armed recording is cut at every Length boundary, keeping the leading partial and leaving no gap at the seam");
        runLengthSlicingCutsAtEveryBoundaryTest();

        beginTest ("a transport stop ends the session at the block edge and keeps the trailing partial");
        runTransportStopEndsSessionTest();

        beginTest ("the pre-roll is a look-back into the ring, reaching audio recorded before arming");
        runPreRollLookBackTest();

        beginTest ("readRange is sample-exact across a ring wrap, and refuses a range it cannot honour");
        runRingReadRangeIsExactTest();

        beginTest ("a voice already sounding is declicked out when a capture starts");
        runRunningVoiceStopsWhenCaptureStartsTest();

        beginTest ("a positive Start Offset shifts playback start later; a negative one reaches into pre-roll");
        runStartOffsetTest();

        beginTest ("retrigger restarts from the start rather than continuing the in-flight voice");
        runRetriggerTest();

        beginTest ("a section change while a voice plays restarts it at the new section's start through a ~5 ms declick");
        runSectionSwitchRestartsVoiceTest();

    }

private:
    static std::unique_ptr<ResamplerCaptureProcessor> makeCapture (TransportState& transport)
    {
        auto proc = std::make_unique<ResamplerCaptureProcessor> (std::make_shared<ResamplerState>());
        proc->setPlayHead (&transport);
        proc->prepareToPlay (sampleRate, blockSize);
        return proc;
    }

    static std::unique_ptr<ResamplerPlaybackProcessor> makePlayback()
    {
        auto proc = std::make_unique<ResamplerPlaybackProcessor> (std::make_shared<ResamplerState>());
        proc->prepareToPlay (sampleRate, blockSize);
        proc->setParamValue (ResamplerPlaybackProcessor::playGainParamId, 0.0f);   // unity

        // Settle the gain ramp before loading a section.
        juce::AudioBuffer<float> warmup (2, 1000);
        juce::MidiBuffer noMidi;
        proc->processBlock (warmup, noMidi);

        return proc;
    }

    // Samples equal their index, so position is readable.
    static juce::AudioBuffer<float> makeIndexedSection (int numSamples)
    {
        juce::AudioBuffer<float> buffer (2, numSamples);
        for (int i = 0; i < numSamples; ++i)
            for (int ch = 0; ch < 2; ++ch)
                buffer.setSample (ch, i, (float) i);
        return buffer;
    }

    using CaptureEvent = ResamplerCaptureProcessor::CaptureEvent;

    // Runs blocks, draining events as it goes.
    static std::vector<CaptureEvent> runBlocks (ResamplerCaptureProcessor& proc, TransportState& transport,
                                                 juce::AudioBuffer<float>& buffer, juce::int64& sampleCursor,
                                                 int blocks)
    {
        juce::MidiBuffer midi;
        std::vector<CaptureEvent> events;

        for (int i = 0; i < blocks; ++i)
        {
            fillIndexed (buffer, sampleCursor);
            proc.processBlock (buffer, midi);
            transport.advance (buffer.getNumSamples());

            const auto drained = proc.drainEvents();
            events.insert (events.end(), drained.begin(), drained.end());
        }

        return events;
    }

    static std::vector<CaptureEvent> segmentsOnly (const std::vector<CaptureEvent>& events)
    {
        std::vector<CaptureEvent> result;
        for (const auto& e : events)
            if (e.type == CaptureEvent::Type::Segment)
                result.push_back (e);
        return result;
    }

    // Cuts every Length boundary; keeps the partial first.
    void runLengthSlicingCutsAtEveryBoundaryTest()
    {
        constexpr juce::int64 barSamples = 176400;   // 4 beats @ 60bpm @ 44100

        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (60.0);

        auto proc = makeCapture (transport);
        proc->setParamValue (ResamplerCaptureProcessor::lengthParamId, 1.0f);   // 1 Bar

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::int64 sampleCursor = 0;

        // Arm mid-bar.
        const int blocksBeforeArm = 172;
        auto events = runBlocks (*proc, transport, buffer, sampleCursor, blocksBeforeArm);
        expect (events.empty(), "an unarmed node must queue nothing at all");
        expect (! proc->isCapturing(), "an unarmed node must not be capturing");

        const juce::int64 armAbs = (juce::int64) blocksBeforeArm * blockSize;
        proc->setParamValue (ResamplerCaptureProcessor::armParamId, 1.0f);

        // Cross two boundaries.
        events = runBlocks (*proc, transport, buffer, sampleCursor, 700);
        expect (proc->isCapturing(), "an armed node with the transport rolling must be capturing");

        expect (! events.empty(), "arming must queue at least a SessionStart");
        expect (events.front().type == CaptureEvent::Type::SessionStart, "the first event must be a SessionStart");
        expectEquals ((int) events.front().startAbs, (int) armAbs,
                      "the session must start on the block edge Arm landed in, with no boundary wait");

        const auto segments = segmentsOnly (events);
        expect (segments.size() >= 2, "two bars of armed recording must produce at least two segments");

        expectEquals ((int) segments[0].startAbs, (int) armAbs, "segment 1 must start where recording started");
        expectEquals ((int) segments[0].endAbs, (int) barSamples,
                      "segment 1 must be cut at the next absolute bar line, making it a partial");
        expect (segments[0].endAbs - segments[0].startAbs < barSamples,
                "the leading partial must be shorter than a full bar - it is kept, not discarded");

        expectEquals ((int) segments[1].startAbs, (int) barSamples, "segment 2 must start exactly where segment 1 ended");
        expectEquals ((int) (segments[1].endAbs - segments[1].startAbs), (int) barSamples,
                      "every segment after the leading partial must be exactly one Length long");

        // Gapless between segments.
        for (size_t i = 1; i < segments.size(); ++i)
            expectEquals ((int) segments[i].startAbs, (int) segments[i - 1].endAbs,
                          "segments must be back-to-back, with no gap at the seam");
    }

    // Stop keeps the trailing partial.
    void runTransportStopEndsSessionTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (60.0);

        auto proc = makeCapture (transport);
        proc->setParamValue (ResamplerCaptureProcessor::lengthParamId, 1.0f);   // 1 Bar
        proc->setParamValue (ResamplerCaptureProcessor::armParamId, 1.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::int64 sampleCursor = 0;

        // Short of any boundary.
        auto events = runBlocks (*proc, transport, buffer, sampleCursor, 100);
        expect (segmentsOnly (events).empty(), "no boundary has been crossed yet");

        transport.stop();
        const auto tail = runBlocks (*proc, transport, buffer, sampleCursor, 1);

        const auto segments = segmentsOnly (tail);
        expectEquals ((int) segments.size(), 1, "a transport stop must close the segment in flight");
        expectEquals ((int) segments[0].endAbs, 100 * blockSize,
                      "nothing from the block rendered while already stopped may be captured");

        bool sawSessionEnd = false;
        for (const auto& e : tail)
            sawSessionEnd = sawSessionEnd || e.type == CaptureEvent::Type::SessionEnd;
        expect (sawSessionEnd, "a transport stop must also close the session");
        expect (! proc->isCapturing(), "a transport stop must clear the capturing flag");
    }

    // Pre-roll reads audio recorded before arming.
    void runPreRollLookBackTest()
    {
        constexpr juce::int64 preRollSamples = 22050;   // 0.5s @ 44100

        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (60.0);

        auto proc = makeCapture (transport);
        proc->setParamValue (ResamplerCaptureProcessor::lengthParamId, 0.0f);   // Free: isolates the start edge

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::int64 sampleCursor = 0;

        // Saturate the pre-roll window.
        auto events = runBlocks (*proc, transport, buffer, sampleCursor, 200);
        expect (events.empty(), "nothing may be queued before arming");

        const juce::int64 armAbs = 200 * (juce::int64) blockSize;
        proc->setParamValue (ResamplerCaptureProcessor::armParamId, 1.0f);
        events = runBlocks (*proc, transport, buffer, sampleCursor, 4);

        expect (! events.empty() && events.front().type == CaptureEvent::Type::SessionStart,
                "arming must queue a SessionStart");
        expectEquals ((int) (events.front().startAbs - events.front().preRollAbs), (int) preRollSamples,
                      "a saturated ring must offer the full pre-roll window as look-back");

        // Pre-roll must return the pre-arm samples.
        juce::AudioBuffer<float> readBack;
        expect (proc->readRange (events.front().preRollAbs, (int) preRollSamples, readBack),
                "the pre-roll range must still be readable out of the ring");
        expectEquals (readBack.getSample (0, 0), (float) (armAbs - preRollSamples),
                      "the first pre-roll sample must be the one recorded a full window before arming");
        expectEquals (readBack.getSample (0, (int) preRollSamples - 1), (float) (armAbs - 1),
                      "the last pre-roll sample must be the one immediately before the session start");
    }

    // readRange must be exact across wraps.
    void runRingReadRangeIsExactTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (60.0);

        auto proc = makeCapture (transport);
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::int64 sampleCursor = 0;

        runBlocks (*proc, transport, buffer, sampleCursor, 300);

        const auto total = proc->getTotalSamplesWritten();
        expectEquals ((int) total, 300 * blockSize, "the ring's absolute clock must count every block written");

        juce::AudioBuffer<float> readBack;
        expect (proc->readRange (total - 1000, 1000, readBack), "the most recent 1000 samples must be readable");
        expectEquals (readBack.getSample (0, 0), (float) (total - 1000), "readRange must be sample-exact at its start");
        expectEquals (readBack.getSample (1, 999), (float) (total - 1), "readRange must be sample-exact at its end");

        // Unwritten and lapped ranges are refused.
        expect (! proc->readRange (total, 512, readBack), "reading past the write head must be refused");
        expect (! proc->readRange (-1, 512, readBack), "reading before the ring's valid start must be refused");
    }

    // A sounding voice declicks out when capture starts.
    void runRunningVoiceStopsWhenCaptureStartsTest()
    {
        auto shared = std::make_shared<ResamplerState>();
        auto proc = std::make_unique<ResamplerPlaybackProcessor> (shared);
        proc->prepareToPlay (sampleRate, blockSize);
        proc->setSection (makeIndexedSection (500000), 0.0, sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        midi.addEvent (juce::MidiMessage::noteOn (1, 60, 1.0f), 0);
        buffer.clear();
        proc->processBlock (buffer, midi);
        expect (buffer.getMagnitude (0, blockSize) > 0.0f, "the voice must be sounding before the capture starts");

        midi.clear();
        shared->captureActive.store (true, std::memory_order_relaxed);

        // One block to ramp out.
        buffer.clear();
        proc->processBlock (buffer, midi);
        buffer.clear();
        proc->processBlock (buffer, midi);
        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f,
                      "a capture starting must declick out whatever was already sounding");
    }

    void runStartOffsetTest()
    {
        constexpr double preRollSeconds = 0.1;   // 4410 samples @ 44100
        constexpr int preRollSamples = 4410;
        constexpr int sectionLength = 50000;

        auto proc = makePlayback();
        proc->setSection (makeIndexedSection (sectionLength), preRollSeconds, sampleRate);

        // Positive offset: +10ms == 441 samples past the bar line.
        proc->setParamValue (ResamplerPlaybackProcessor::startOffsetParamId, 10.0f);
        proc->triggerFromUi (true);

        juce::AudioBuffer<float> buffer (2, 1);
        juce::MidiBuffer midi;
        proc->processBlock (buffer, midi);   // gain near zero, but position has jumped

        // 1-sample block: position read back by value.
        const float firstValue = buffer.getSample (0, 0);
        // Scale by one sample of declick.
        const float declickAfterOneSample = 1.0f / (float) juce::roundToInt (0.002 * sampleRate);
        expectWithinAbsoluteError (firstValue, (preRollSamples + 441) * declickAfterOneSample, 1.0f,
                                   "a +10ms Start Offset should begin ~441 samples past the pre-roll head");

        // -10ms reaches into pre-roll.
        proc->triggerFromUi (false);
        auto proc2 = makePlayback();
        proc2->setSection (makeIndexedSection (sectionLength), preRollSeconds, sampleRate);
        proc2->setParamValue (ResamplerPlaybackProcessor::startOffsetParamId, -10.0f);
        proc2->triggerFromUi (true);
        proc2->processBlock (buffer, midi);

        const float firstValue2 = buffer.getSample (0, 0);
        expectWithinAbsoluteError (firstValue2, (float) (preRollSamples - 441) * declickAfterOneSample, 1.0f,
                                   "a -10ms Start Offset should begin ~441 samples BEFORE the pre-roll head's own bar line");
    }

    void runRetriggerTest()
    {
        constexpr int sectionLength = 200000;
        auto proc = makePlayback();
        proc->setSection (makeIndexedSection (sectionLength), 0.0, sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        proc->triggerFromUi (true);
        proc->processBlock (buffer, midi);
        proc->triggerFromUi (false);

        // Advance before retriggering.
        for (int i = 0; i < 40; ++i)
            proc->processBlock (buffer, midi);

        expect (proc->getCurrentPlaybackFraction() > 0.05f, "should be well past the start before retriggering");

        proc->triggerFromUi (true);
        proc->processBlock (buffer, midi);   // crosses declick-out and in
        proc->triggerFromUi (false);

        // Retrigger must sit near position 0.
        for (int i = 0; i < 2; ++i)
            proc->processBlock (buffer, midi);

        expect (proc->getCurrentPlaybackFraction() >= 0.0f && proc->getCurrentPlaybackFraction() < 0.02f,
               "a retrigger must restart from the beginning, not continue the previous voice's position");
    }

    static juce::AudioBuffer<float> makeConstantSection (int numSamples, float level)
    {
        juce::AudioBuffer<float> buffer (2, numSamples);
        for (int ch = 0; ch < 2; ++ch)
            juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), level, numSamples);
        return buffer;
    }

    // Switching sections restarts: ramp out, ramp in.
    void runSectionSwitchRestartsVoiceTest()
    {
        auto proc = makePlayback();
        proc->setSection (makeConstantSection (200000, 1.0f), 0.0, sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        proc->triggerFromUi (true);
        for (int i = 0; i < 40; ++i)
            proc->processBlock (buffer, midi);
        proc->triggerFromUi (false);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 1.0f, 1.0e-4f, "voice playing section A");

        proc->setSection (makeConstantSection (100000, 0.5f), 0.0, sampleRate);

        juce::AudioBuffer<float> big (2, 4096);
        proc->processBlock (big, midi);

        const int rampSamples = (int) std::lround (0.005 * sampleRate);
        float maxStep = 0.0f;
        int silentAt = -1;
        for (int i = 1; i < big.getNumSamples(); ++i)
        {
            maxStep = juce::jmax (maxStep, std::abs (big.getSample (0, i) - big.getSample (0, i - 1)));
            if (silentAt < 0 && big.getSample (0, i) <= 1.0e-6f)
                silentAt = i;
        }

        expect (maxStep < 0.01f, "no click across the switch, max step " + juce::String (maxStep));
        expect (silentAt >= rampSamples - 10 && silentAt <= rampSamples + 10,
                "the old section ramps out over ~5 ms, silent at " + juce::String (silentAt));
        expectWithinAbsoluteError (big.getSample (0, big.getNumSamples() - 1), 0.5f, 1.0e-4f,
                                   "the voice keeps playing, now on section B");

        const float fraction = proc->getCurrentPlaybackFraction();
        const float expectedFraction = (float) (big.getNumSamples() - silentAt) / 100000.0f;
        expect (fraction >= 0.0f && std::abs (fraction - expectedFraction) < 0.002f,
                "section B plays from its own start, fraction " + juce::String (fraction));
    }
};

static ResamplerProcessorTests resamplerProcessorTests;

} // namespace loom
