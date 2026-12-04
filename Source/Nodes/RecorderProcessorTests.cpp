#include "RecorderProcessor.h"
#include "../App/ProjectController.h"
#include "../Graph/TransportState.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <thread>

namespace loom
{

namespace
{
    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    // Same "message-thread-only, wall-clock-bounded, not iteration-count-
    // bounded" bounded-wait shape RecorderProcessor::finalizeActiveTake()
    // and PluginSandboxTests.cpp's own waitUntil() already use — this poll
    // runs on the test thread, not the audio thread, so it's allowed to
    // wait (§2.3's rule is specifically about the audio thread).
    bool waitUntil (const std::function<bool()>& predicate, int timeoutMs)
    {
        const auto deadline = juce::Time::getMillisecondCounter() + static_cast<uint32_t> (timeoutMs);
        while (juce::Time::getMillisecondCounter() < deadline)
        {
            if (predicate())
                return true;
            juce::Thread::sleep (5);
        }
        return predicate();
    }

    void fillBlock (juce::AudioBuffer<float>& buffer, float value)
    {
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            for (int i = 0; i < buffer.getNumSamples(); ++i)
                buffer.setSample (ch, i, value);
    }

    // A fresh, real, empty temp directory for a single test to write real
    // take files into - see this file's own class comment for why a real
    // background thread/real file I/O is tested directly rather than
    // mocked away (conventions.md's PluginScannerTests.cpp/
    // PluginSandboxTests.cpp precedent). Cleaned up (deleteRecursively) by
    // every test that creates one.
    juce::File makeTempDir()
    {
        auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                       .getChildFile ("LoomRecorderProcessorTests_" + juce::String (juce::Random::getSystemRandom().nextInt64()));
        dir.createDirectory();
        return dir;
    }
}

/**
    §2.3: an offline-as-possible harness for RecorderProcessor's own novel
    territory - a real background juce::TimeSliceThread and real WAV file
    I/O reachable from a graph node, the first node in this codebase to
    touch a filesystem anywhere near the audio path. Per conventions.md's
    testing section ("integration tests that involve a process boundary use
    a real one" - PluginScannerTests.cpp/PluginSandboxTests.cpp's
    precedent, generalized here to a real background thread/real disk I/O
    rather than a real child process), this drives the real
    juce::AudioFormatWriter::ThreadedWriter end to end: feed known buffers
    through processBlock() while "recording" is active, stop, bounded-poll
    (wall-clock-bounded - see waitUntil() above) for the background writer
    to finish flushing, then read the resulting WAV file back with a real
    juce::AudioFormatReader and assert its sample content matches what was
    fed in, within float tolerance - not a mock of the write path.

    Drives TransportState directly (setPlayHead()) rather than going
    through GraphModel/AudioProcessorGraph, same precedent
    PianoRollProcessorTests.cpp already set - the behaviour under test only
    depends on AudioProcessor::getPlayHead(), not on being scheduled inside
    a real graph.
*/
class RecorderProcessorTests final : public juce::UnitTest
{
public:
    RecorderProcessorTests() : juce::UnitTest ("RecorderProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("a known signal fed while armed and playing is written to a real WAV file matching within tolerance");
        runRecordsKnownSignalTest();

        beginTest ("Monitor off silences Audio Out; Input Gain scales only what's captured, never the passthrough");
        runMonitorAndGainTest();

        beginTest ("arming while transport already plays starts the take once armAndPrepare() opens it");
        runArmWhilePlayingTest();

        beginTest ("disarming one Recorder closes only its own take, without stalling on another still recording");
        runDisarmOnlyOwnTakeTest();

        beginTest ("Ctrl+click arm: the take starts exactly on the next bar line, mid-block");
        runStartAtNextBarTest();
    }

private:
    void runRecordsKnownSignalTest()
    {
        const auto tempDir = makeTempDir();

        RecorderProcessor proc;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // 32-bit float, to compare the round-tripped file against the fed-in
        // values with as little quantization slack as possible - the point
        // of this test is proving the write path is correct, not
        // re-deriving 16-bit PCM's own well-known quantization error.
        proc.setParamValue (RecorderProcessor::bitDepthParamId, 2.0f);
        proc.setParamValue (RecorderProcessor::armParamId, 1.0f);

        expect (proc.armAndPrepare (tempDir), "armAndPrepare should succeed against a real, writable temp folder");
        expect (proc.isArmed(), "arming should be reflected immediately");

        constexpr int numBlocks = 4;
        const std::array<float, numBlocks> blockValues { 0.10f, -0.25f, 0.5f, -0.75f };

        juce::MidiBuffer midi;
        for (int b = 0; b < numBlocks; ++b)
        {
            juce::AudioBuffer<float> buffer (2, blockSize);
            fillBlock (buffer, blockValues[(size_t) b]);
            proc.processBlock (buffer, midi);
        }

        expect (proc.isRecording(), "should be actively recording after processing blocks while armed and playing");
        expectWithinAbsoluteError (proc.getElapsedRecordSeconds(), (numBlocks * blockSize) / sampleRate, 1.0e-9);

        // The falling edge (record condition -> false) is detected INSIDE
        // processBlock() itself, same as every other transport-aware node
        // here (PianoRollProcessor et al.) - stop transport, then run one
        // more block so the processor's own edge detection hands its
        // writer back before finalizeActiveTake() tries to reclaim it.
        transport.stop();
        juce::AudioBuffer<float> tailBuffer (2, blockSize);
        fillBlock (tailBuffer, 0.0f);
        proc.processBlock (tailBuffer, midi);
        expect (! proc.isRecording(), "should stop recording the block transport stops");

        proc.finalizeActiveTake();

        // Bounded, wall-clock poll for the take file to appear with real
        // content - see waitUntil()'s own comment above for why this is a
        // legitimate (test-thread-only) wait, not a violation of §2.3.
        juce::File takeFile;
        const bool found = waitUntil ([&]
        {
            auto matches = tempDir.findChildFiles (juce::File::findFiles, false, "Take *.wav");
            if (matches.isEmpty() || matches[0].getSize() <= 44)   // more than just a bare WAV header
                return false;
            takeFile = matches[0];
            return true;
        }, 5000);

        expect (found, "the background writer should flush a real, non-empty take file within 5s");
        expectEquals (takeFile.getFileName(), juce::String ("Take 1.wav"));

        juce::AudioFormatManager formatManager;
        formatManager.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (takeFile));
        expect (reader != nullptr, "the finalized file should be a valid, readable WAV file");

        if (reader != nullptr)
        {
            expectEquals ((int) reader->numChannels, 2);
            expectEquals ((int) reader->lengthInSamples, numBlocks * blockSize);
            expectWithinAbsoluteError (reader->sampleRate, sampleRate, 1.0e-6);

            juce::AudioBuffer<float> readBack (2, numBlocks * blockSize);
            reader->read (&readBack, 0, numBlocks * blockSize, 0, true, true);

            bool allMatch = true;
            for (int b = 0; b < numBlocks && allMatch; ++b)
            {
                for (int ch = 0; ch < 2 && allMatch; ++ch)
                {
                    for (int i = 0; i < blockSize; i += 64)   // sparse-sampled - every sample would be slow, not more informative
                    {
                        const auto expected = blockValues[(size_t) b];
                        const auto actual = readBack.getSample (ch, b * blockSize + i);
                        if (std::abs (actual - expected) > 1.0e-4f)
                        {
                            allMatch = false;
                            expectWithinAbsoluteError (actual, expected, 1.0e-4f,
                                                       "sample mismatch at block " + juce::String (b) + " channel " + juce::String (ch));
                        }
                    }
                }
            }
            expect (allMatch, "every sampled point of the round-tripped file should match what was fed into processBlock()");
        }

        // Take history — see RecorderProcessor.h's own "take history" DESIGN
        // NOTE. Populated by disposeCurrentWriter() (called from
        // finalizeActiveTake() above) once the take is confirmed non-empty.
        const auto history = proc.getTakeHistory();
        expectEquals ((int) history.size(), 1);
        if (history.size() == 1)
        {
            expectEquals (history[0].fileName, juce::String ("Take 1.wav"));
            expectEquals (history[0].bitDepth, 32);   // this test recorded 32-bit float, see bitDepthParamId above
            expectWithinAbsoluteError (history[0].durationSeconds, (numBlocks * blockSize) / sampleRate, 1.0e-9);
            expect (history[0].sizeBytes > 44, "should be more than a bare WAV header");
        }

        expect (proc.getTakeFile (0).existsAsFile(), "getTakeFile(0) should resolve to the real take file");
        expect (proc.getTakeFile (-1) == juce::File{}, "getTakeFile should reject a negative index");
        expect (proc.getTakeFile (99) == juce::File{}, "getTakeFile should reject an out-of-range index");

        tempDir.deleteRecursively();
    }

    void runMonitorAndGainTest()
    {
        RecorderProcessor proc;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // Input Gain only ever affects the captured copy, never Audio Out -
        // exercised here with no take even armed, purely a pass-through/
        // gain-isolation check, no file I/O needed for this one.
        proc.setParamValue (RecorderProcessor::inputGainParamId, 2.0f);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buffer (2, blockSize);
        fillBlock (buffer, 0.25f);
        for (int i = 0; i < 12; ++i)   // let the 20ms Input Gain smoothing ramp fully settle
        {
            if (i > 0)
                fillBlock (buffer, 0.25f);
            proc.processBlock (buffer, midi);
        }

        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.25f, 1.0e-4f,
                                   "Monitor on (the default) should pass the DRY input through unaffected by Input Gain");

        proc.setParamValue (RecorderProcessor::monitorParamId, 0.0f);
        fillBlock (buffer, 0.25f);
        proc.processBlock (buffer, midi);
        expectEquals (buffer.getSample (0, 0), 0.0f, "Monitor off should silence Audio Out entirely");
        expectEquals (buffer.getSample (1, blockSize - 1), 0.0f);
    }

    static void runBlocks (RecorderProcessor& proc, int numBlocks, float value = 0.25f)
    {
        juce::MidiBuffer midi;
        for (int b = 0; b < numBlocks; ++b)
        {
            juce::AudioBuffer<float> buffer (2, blockSize);
            fillBlock (buffer, value);
            proc.processBlock (buffer, midi);
        }
    }

    static int takeLength (const juce::File& file)
    {
        juce::AudioFormatManager formatManager;
        formatManager.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));
        return reader != nullptr ? (int) reader->lengthInSamples : -1;
    }

    void runArmWhilePlayingTest()
    {
        const auto tempDir = makeTempDir();

        {
            RecorderProcessor proc;
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.play();
            proc.setPlayHead (&transport);
            proc.prepareToPlay (sampleRate, blockSize);
            runBlocks (proc, 2);

            // ProjectController::setParam's own order: the arm flag lands
            // first, the file opens afterwards, while blocks keep running.
            proc.setParamValue (RecorderProcessor::armParamId, 1.0f);
            runBlocks (proc, 2);
            expect (! proc.isRecording(), "nothing to record into before the file is open");

            expect (proc.armAndPrepare (tempDir), "armAndPrepare should succeed");
            runBlocks (proc, 3);
            expect (proc.isRecording(), "a take prepared after arming mid-play must start on the next block");

            transport.stop();
            runBlocks (proc, 1);
            proc.finalizeActiveTake();
        }

        const auto take = tempDir.getChildFile ("Take 1.wav");
        expect (waitUntil ([&] { return take.getSize() > 44; }, 5000), "the late take should flush");
        expectEquals (takeLength (take), 3 * blockSize);
        tempDir.deleteRecursively();
    }

    // processBlock then advance, the order LoomAudioEngine runs them in.
    static void runBlocksAdvancing (RecorderProcessor& proc, TransportState& transport, int numBlocks)
    {
        for (int b = 0; b < numBlocks; ++b)
        {
            runBlocks (proc, 1);
            transport.advance (blockSize);
        }
    }

    void runStartAtNextBarTest()
    {
        const auto tempDir = makeTempDir();

        // 120 BPM, 4/4: the second bar line is at 4 s = 176400 samples, 272
        // samples into block 344. Arming 1.5 bars in waits for it.
        constexpr int barLine = 176400;
        constexpr int totalBlocks = 360;

        {
            RecorderProcessor proc;
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();
            proc.setPlayHead (&transport);
            proc.prepareToPlay (sampleRate, blockSize);

            runBlocksAdvancing (proc, transport, 260);   // about 1.5 bars in

            proc.requestStartAtNextBar();
            proc.setParamValue (RecorderProcessor::armParamId, 1.0f);
            expect (proc.armAndPrepare (tempDir), "armAndPrepare should succeed");

            runBlocksAdvancing (proc, transport, 344 - 260);
            expect (! proc.isRecording() && proc.isWaitingForBar(), "still waiting before the bar line");

            runBlocksAdvancing (proc, transport, totalBlocks - 344);
            expect (proc.isRecording() && ! proc.isWaitingForBar(), "recording once the bar line passed");
            expectWithinAbsoluteError (proc.getElapsedRecordSeconds(), (totalBlocks * blockSize - barLine) / sampleRate, 1.0e-9);

            transport.stop();
            runBlocks (proc, 1);
            proc.finalizeActiveTake();
        }

        const auto take = tempDir.getChildFile ("Take 1.wav");
        expect (waitUntil ([&] { return take.getSize() > 44; }, 5000), "the take should flush");
        expectEquals (takeLength (take), totalBlocks * blockSize - barLine);
        tempDir.deleteRecursively();
    }

    void runDisarmOnlyOwnTakeTest()
    {
        const auto projectFile = juce::File::createTempFile (".loomproj");

        {
            ProjectController controller;
            expect (controller.saveProjectToFile (projectFile), "a save pins the recordings folder to a temp sibling");

            const auto idA = controller.addNode (NodeKind::Recorder, {});
            const auto idB = controller.addNode (NodeKind::Recorder, {});
            auto* a = dynamic_cast<RecorderProcessor*> (controller.getGraphModel().getLiveProcessor (idA));
            auto* b = dynamic_cast<RecorderProcessor*> (controller.getGraphModel().getLiveProcessor (idB));
            expect (a != nullptr && b != nullptr, "both Recorders have live processors");
            if (a == nullptr || b == nullptr)
                return;

            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.play();
            for (auto* proc : { a, b })
            {
                proc->setPlayHead (&transport);
                proc->prepareToPlay (sampleRate, blockSize);
            }

            controller.setParam (idA, RecorderProcessor::armParamId, 1.0f);
            controller.setParam (idB, RecorderProcessor::armParamId, 1.0f);
            runBlocks (*a, 2);
            runBlocks (*b, 2);
            expect (a->isRecording() && b->isRecording(), "both record");

            // The audio side keeps running on its own thread while the
            // message thread disarms A, the way the device callback would.
            std::atomic<bool> keepRunning { true };
            std::thread audio ([&]
            {
                while (keepRunning.load())
                {
                    runBlocks (*a, 1);
                    runBlocks (*b, 1);
                    juce::Thread::sleep (1);
                }
            });

            const auto start = juce::Time::getMillisecondCounter();
            controller.setParam (idA, RecorderProcessor::armParamId, 0.0f);
            const auto elapsed = juce::Time::getMillisecondCounter() - start;
            const bool bStillRecording = b->isRecording();
            keepRunning.store (false);
            audio.join();

            expect (elapsed < 200, "disarming A must not wait out a timeout on B");
            expect (! a->isRecording() && a->getTakeHistory().size() == 1, "A's take is closed");
            expect (bStillRecording && b->getTakeHistory().empty(), "B keeps recording its own take");

            transport.stop();
            runBlocks (*b, 1);
            controller.stop();
            for (auto* proc : { a, b })
                proc->setPlayHead (nullptr);
        }

        projectFile.getSiblingFile ("Recorded Takes").deleteRecursively();
        projectFile.deleteFile();
    }
};

static RecorderProcessorTests recorderProcessorTests;

} // namespace loom
