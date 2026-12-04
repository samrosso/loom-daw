#include "MixerProcessor.h"
#include "../App/ProjectController.h"
#include "../Graph/TransportState.h"
#include "../Persistence/ProjectState.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <thread>

namespace loom
{

namespace
{
    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;
    constexpr int busChannels = MixerProcessor::maxInputs * 2;

    // Test-thread-only bounded wait, same shape RecorderProcessorTests.cpp
    // uses for the background writer to flush.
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

    juce::File makeTempDir()
    {
        auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                       .getChildFile ("LoomMixerRecordTests_" + juce::String (juce::Random::getSystemRandom().nextInt64()));
        dir.createDirectory();
        return dir;
    }

    // Pair p (0-based) carries the constant value (p + 1) * 0.1 on both
    // channels, so each take file can be told apart by its content.
    void fillPairs (juce::AudioBuffer<float>& buffer)
    {
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), (float) (ch / 2 + 1) * 0.1f,
                                               buffer.getNumSamples());
    }

    void runBlocks (MixerProcessor& mixer, int numBlocks)
    {
        juce::MidiBuffer midi;
        for (int b = 0; b < numBlocks; ++b)
        {
            juce::AudioBuffer<float> buffer (busChannels, blockSize);
            fillPairs (buffer);
            mixer.processBlock (buffer, midi);
        }
    }

    struct TakeContent
    {
        int lengthSamples = -1;
        float firstLeft = 0.0f;
        float firstRight = 0.0f;
    };

    TakeContent readTake (const juce::File& file)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (reader == nullptr)
            return {};

        TakeContent content;
        content.lengthSamples = (int) reader->lengthInSamples;
        juce::AudioBuffer<float> first (2, 1);
        reader->read (&first, 0, 1, 0, true, true);
        content.firstLeft = first.getSample (0, 0);
        content.firstRight = first.getSample (1, 0);
        return content;
    }

    bool takeFlushed (const juce::File& file)
    {
        return file.existsAsFile() && file.getSize() > 44;
    }

    // A saved project pins ProjectController's recordings folder to a temp
    // sibling instead of the real per-machine one. Removes both on exit.
    struct TempProject
    {
        juce::File file { juce::File::createTempFile (".loomproj") };
        ~TempProject()
        {
            file.getSiblingFile ("Recorded Takes").deleteRecursively();
            file.deleteFile();
        }
    };
}

/**
    Mixer record buttons: the per-channel take path in MixerProcessor/
    StereoTakeWriter, driven with a real TransportState play head and real
    WAV files on disk (RecorderProcessorTests.cpp's precedent), plus the
    ProjectController wiring that names, opens and closes those files.
*/
class MixerRecordTests final : public juce::UnitTest
{
public:
    MixerRecordTests() : juce::UnitTest ("MixerRecord", "Loom") {}

    void runTest() override
    {
        beginTest ("two armed channels record their own pre-fader input, sample-aligned; an unarmed one records nothing");
        runMultitrackTest();

        beginTest ("finalize stops a still-armed, still-playing take promptly; a take that never played leaves no file");
        runFinalizeTest();

        beginTest ("ProjectController opens '<mixer> - <input> - Take N.wav' on arm and closes it on stop");
        runControllerEndToEndTest();

        beginTest ("Ctrl+click arm: channels armed at different points of a bar all start exactly on the next bar line");
        runStartAtNextBarTest();

        beginTest ("Ctrl+click mute: switches on the next bar line while playing, at once while stopped, and a plain click cancels it");
        runMuteAtNextBarTest();
    }

private:
    // processBlock then advance, the order LoomAudioEngine runs them in, so
    // each block reads the position of its own first sample.
    static void runBlocksAdvancing (MixerProcessor& mixer, TransportState& transport, int numBlocks)
    {
        for (int b = 0; b < numBlocks; ++b)
        {
            runBlocks (mixer, 1);
            transport.advance (blockSize);
        }
    }

    // One block through the mixer, then advance; returns the left output.
    static std::vector<float> runBlockOut (MixerProcessor& mixer, TransportState& transport)
    {
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buffer (busChannels, blockSize);
        fillPairs (buffer);
        mixer.processBlock (buffer, midi);
        transport.advance (blockSize);
        return { buffer.getReadPointer (0), buffer.getReadPointer (0) + blockSize };
    }

    void runMuteAtNextBarTest()
    {
        // Same grid as runStartAtNextBarTest: the bar line is sample 136 of
        // block 172. Only pair 1 (constant 0.1) stays unmuted, so the left
        // output is exactly its gain times 0.1.
        constexpr int barBlock = 172;
        constexpr int barOffset = 136;
        constexpr uint32_t mute1 = MixerProcessor::muteParamBase + 1;

        MixerProcessor mixer;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (120.0);
        transport.play();
        mixer.setPlayHead (&transport);
        for (uint32_t pair = 2; pair <= (uint32_t) MixerProcessor::maxInputs; ++pair)
            mixer.setParamValue (MixerProcessor::muteParamBase + pair, 1.0f);
        mixer.prepareToPlay (sampleRate, blockSize);

        for (int b = 0; b < 20; ++b)
            runBlockOut (mixer, transport);

        mixer.quantizeNextMute (0);
        mixer.setParamValue (mute1, 1.0f);
        expect (mixer.isChannelMuteWaitingForBar (0), "a Ctrl+click mute waits");

        std::vector<float> out;
        for (int b = 20; b < barBlock; ++b)
            out = runBlockOut (mixer, transport);
        expectWithinAbsoluteError (out.back(), 0.1f, 1.0e-6f, "still audible right before the bar block");
        expect (mixer.isChannelMuteWaitingForBar (0), "still waiting");

        out = runBlockOut (mixer, transport);
        expectWithinAbsoluteError (out[(size_t) barOffset - 1], 0.1f, 1.0e-6f, "untouched up to the bar line");
        expect (out[(size_t) barOffset + 1] < 0.1f, "the fade starts on the bar line");
        expect (! mixer.isChannelMuteWaitingForBar (0), "the wait is over");

        for (int b = 0; b < 3; ++b)
            out = runBlockOut (mixer, transport);
        expectEquals (out.back(), 0.0f, "silent once the 20 ms fade is done");

        // A plain click while waiting cancels: the pair never goes silent.
        mixer.quantizeNextMute (0);
        mixer.setParamValue (mute1, 0.0f);
        expect (mixer.isChannelMuteWaitingForBar (0), "a Ctrl+click unmute waits");
        mixer.setParamValue (mute1, 1.0f);
        expect (! mixer.isChannelMuteWaitingForBar (0), "a plain click cancels it");
        for (int b = 0; b < 200; ++b)
            out = runBlockOut (mixer, transport);
        expectEquals (out.back(), 0.0f, "the bar line passed and nothing switched");

        // Stopped: no bar line to wait for, the switch is immediate.
        transport.stop();
        mixer.quantizeNextMute (0);
        mixer.setParamValue (mute1, 0.0f);
        runBlockOut (mixer, transport);
        expect (! mixer.isChannelMuteWaitingForBar (0), "no wait while stopped");
        out = runBlockOut (mixer, transport);
        expectWithinAbsoluteError (out.back(), 0.1f, 1.0e-6f, "unmuted at once");

        mixer.setPlayHead (nullptr);
    }

    void runStartAtNextBarTest()
    {
        const auto dir = makeTempDir();
        const auto fileA = dir.getChildFile ("a.wav");
        const auto fileB = dir.getChildFile ("b.wav");

        // 120 BPM, 4/4: one bar is 2 s = 88200 samples, which lands 136
        // samples into block 172 - mid-block on purpose.
        constexpr int barSamples = 88200;
        constexpr int totalBlocks = 183;

        {
            MixerProcessor mixer;
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();
            mixer.setPlayHead (&transport);
            mixer.prepareToPlay (sampleRate, blockSize);

            runBlocksAdvancing (mixer, transport, 20);

            mixer.requestChannelStartAtNextBar (0);
            mixer.setParamValue (MixerProcessor::recordArmParamBase + 1, 1.0f);
            expect (mixer.prepareChannelTake (0, fileA), "channel 1 take should open");
            runBlocksAdvancing (mixer, transport, 30);

            mixer.requestChannelStartAtNextBar (1);
            mixer.setParamValue (MixerProcessor::recordArmParamBase + 2, 1.0f);
            expect (mixer.prepareChannelTake (1, fileB), "channel 2 take should open");

            runBlocksAdvancing (mixer, transport, 172 - 50);
            expect (! mixer.isChannelRecording (0) && ! mixer.isChannelRecording (1), "nothing records before the bar line");
            expect (mixer.isChannelWaitingForBar (0) && mixer.isChannelWaitingForBar (1), "both wait for the bar");

            runBlocksAdvancing (mixer, transport, totalBlocks - 172);
            expect (mixer.isChannelRecording (0) && mixer.isChannelRecording (1), "both record after the bar line");
            expect (! mixer.isChannelWaitingForBar (0), "the wait is over");

            transport.stop();
            runBlocks (mixer, 1);
            mixer.finalizeAllChannelTakes();
        }

        expect (waitUntil ([&] { return takeFlushed (fileA) && takeFlushed (fileB); }, 5000), "both takes flush");
        const int expected = totalBlocks * blockSize - barSamples;
        expectEquals (readTake (fileA).lengthSamples, expected, "channel 1 starts exactly on the bar line");
        expectEquals (readTake (fileB).lengthSamples, expected, "channel 2 starts on the same sample");

        dir.deleteRecursively();
    }

    void runMultitrackTest()
    {
        const auto dir = makeTempDir();
        const auto fileA = dir.getChildFile ("a.wav");
        const auto fileB = dir.getChildFile ("b.wav");

        {
            MixerProcessor mixer;
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.stop();   // TransportState starts out playing
            mixer.setPlayHead (&transport);
            mixer.prepareToPlay (sampleRate, blockSize);

            // Channel 2 is floored and muted: a pre-fader take must not care.
            mixer.setParamValue (2, MixerProcessor::minLevelDb);
            mixer.setParamValue (MixerProcessor::muteParamBase + 2, 1.0f);

            mixer.setParamValue (MixerProcessor::recordArmParamBase + 1, 1.0f);
            mixer.setParamValue (MixerProcessor::recordArmParamBase + 2, 1.0f);
            expect (mixer.prepareChannelTake (0, fileA), "channel 1 take should open");
            expect (mixer.prepareChannelTake (1, fileB), "channel 2 take should open");

            runBlocks (mixer, 2);
            expect (! mixer.isChannelRecording (0), "nothing records while transport is stopped");

            transport.play();
            runBlocks (mixer, 4);
            expect (mixer.isChannelRecording (0) && mixer.isChannelRecording (1), "both armed channels record");
            expect (! mixer.isChannelRecording (2), "an unarmed channel never records");

            transport.stop();
            runBlocks (mixer, 1);
            mixer.finalizeAllChannelTakes();
        }

        expect (waitUntil ([&] { return takeFlushed (fileA) && takeFlushed (fileB); }, 5000),
                "both take files should flush");

        const auto a = readTake (fileA);
        const auto b = readTake (fileB);
        expectEquals (a.lengthSamples, 4 * blockSize);
        expectEquals (b.lengthSamples, a.lengthSamples, "multitrack takes must be the same length");
        expectWithinAbsoluteError (a.firstLeft, 0.1f, 1.0e-4f);
        expectWithinAbsoluteError (a.firstRight, 0.1f, 1.0e-4f);
        expectWithinAbsoluteError (b.firstLeft, 0.2f, 1.0e-4f, "channel 2 records pre-fader, ignoring Level/Mute");
        expectEquals (dir.getNumberOfChildFiles (juce::File::findFiles), 2);

        dir.deleteRecursively();
    }

    void runFinalizeTest()
    {
        const auto dir = makeTempDir();
        const auto playedFile = dir.getChildFile ("played.wav");
        const auto unplayedFile = dir.getChildFile ("unplayed.wav");

        MixerProcessor mixer;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.stop();   // TransportState starts out playing
        mixer.setPlayHead (&transport);
        mixer.prepareToPlay (sampleRate, blockSize);

        mixer.setParamValue (MixerProcessor::recordArmParamBase + 1, 1.0f);
        mixer.setParamValue (MixerProcessor::recordArmParamBase + 2, 1.0f);
        expect (mixer.prepareChannelTake (0, playedFile), "played take should open");
        expect (mixer.prepareChannelTake (1, unplayedFile), "unplayed take should open");
        mixer.finalizeChannelTake (1);
        expect (! unplayedFile.exists(), "a take that never received a sample is deleted");

        transport.play();
        runBlocks (mixer, 2);

        // Run the audio side on its own thread while finalize waits, the
        // way the real device callback would.
        std::atomic<bool> keepRunning { true };
        std::thread audio ([&]
        {
            while (keepRunning.load())
            {
                runBlocks (mixer, 1);
                juce::Thread::sleep (1);
            }
        });

        const auto start = juce::Time::getMillisecondCounter();
        mixer.finalizeChannelTake (0);
        const auto elapsed = juce::Time::getMillisecondCounter() - start;
        keepRunning.store (false);
        audio.join();

        expect (elapsed < 200, "finalize must not sit out its timeout while the channel is still armed and playing");
        expect (! mixer.hasChannelTakeInFlight (0), "the take is closed");
        expect (! mixer.isChannelRecording (0), "and no longer recording");
        expect (waitUntil ([&] { return takeFlushed (playedFile); }, 5000), "the played take should flush");

        dir.deleteRecursively();
    }

    void runControllerEndToEndTest()
    {
        TempProject project;
        ProjectController controller;
        expect (controller.saveProjectToFile (project.file), "a save pins the recordings folder to a temp sibling");
        const auto folder = project.file.getSiblingFile ("Recorded Takes");

        const auto mixer = controller.addNode (NodeKind::Mixer, { 0.0f, 0.0f });
        expect (controller.renameMixerInput (mixer, 1, "Kick"), "rename input 1");

        auto* live = dynamic_cast<MixerProcessor*> (controller.getGraphModel().getLiveProcessor (mixer));
        expect (live != nullptr, "Mixer should have a live processor");
        if (live == nullptr)
            return;

        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.stop();   // TransportState starts out playing
        live->setPlayHead (&transport);
        live->prepareToPlay (sampleRate, blockSize);

        controller.setParam (mixer, MixerProcessor::recordArmParamBase + 1, 1.0f);
        controller.setParam (mixer, MixerProcessor::recordArmParamBase + 2, 1.0f);
        expect (live->hasChannelTakeInFlight (0) && live->hasChannelTakeInFlight (1), "arming opens both takes");

        transport.play();
        runBlocks (*live, 3);
        transport.stop();
        runBlocks (*live, 1);
        controller.stop();

        expect (! live->hasChannelTakeInFlight (0) && ! live->hasChannelTakeInFlight (1), "stop closes both takes");

        const auto kick = folder.getChildFile ("Mixer - Kick - Take 1.wav");
        const auto second = folder.getChildFile ("Mixer - Audio In 2 - Take 1.wav");
        expect (waitUntil ([&] { return takeFlushed (kick) && takeFlushed (second); }, 5000),
                "both channel takes land in the recordings folder under their channel names");

        // Still armed: the next pass gets the next take number.
        controller.play();
        expect (live->hasChannelTakeInFlight (0), "play reopens a take for a still-armed channel");
        controller.stop();
        expect (! folder.getChildFile ("Mixer - Kick - Take 2.wav").exists(),
                "a pass that never reached the audio thread leaves no empty file");

        controller.setParam (mixer, MixerProcessor::recordArmParamBase + 1, 0.0f);
        controller.setParam (mixer, MixerProcessor::recordArmParamBase + 2, 0.0f);
        live->setPlayHead (nullptr);
    }
};

static MixerRecordTests mixerRecordTests;

} // namespace loom
