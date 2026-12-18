#include "../Graph/ModulationRouter.h"
#include "../Graph/TransportState.h"
#include "BandSplitterProcessor.h"
#include "ChordProcessor.h"
#include "ChorusProcessor.h"
#include "CompressorProcessor.h"
#include "DelayProcessor.h"
#include "CurveLfoProcessor.h"
#include "EnvelopeProcessor.h"
#include "FeedbackDelayProcessor.h"
#include "FilterProcessor.h"
#include "GainProcessor.h"
#include "LevelTapProcessor.h"
#include "LfoProcessor.h"
#include "LimiterProcessor.h"
#include "LooperProcessor.h"
#include "MidiTransposeProcessor.h"
#include "MidiVelocityProcessor.h"
#include "MixerProcessor.h"
#include "MacroProcessor.h"
#include "NodeKindTraits.h"
#include "NoiseModulatorProcessor.h"
#include "PanProcessor.h"
#include "ParameterizedNode.h"
#include "PassthroughProcessor.h"
#include "PitchShifterProcessor.h"
#include "SaturationProcessor.h"
#include "ScaleFitProcessor.h"
#include "SineSourceProcessor.h"
#include "StereoMergerProcessor.h"
#include "StereoSplitterProcessor.h"
#include "StereoUtilityProcessor.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace loom
{
namespace
{
    using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;

    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    // RMS of a sine with this peak.
    float sineRms (float amplitude)
    {
        return amplitude / std::sqrt (2.0f);
    }

    // Several blocks, so smoothers settle fully.
    juce::AudioBuffer<float> runSettled (juce::AudioProcessorGraph& graph, int numBlocks = 10)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        for (int i = 0; i < numBlocks; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }

        return buffer;
    }

    // Buffer must cover every input channel, sidechain too.
    template <typename Processor>
    float renderSineThrough (Processor& processor, float frequencyHz, float amplitude, int numBlocks = 12)
    {
        SineSourceProcessor sine (frequencyHz, amplitude);
        sine.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> sineBuffer (2, blockSize);
        juce::AudioBuffer<float> buffer (juce::jmax (2, processor.getTotalNumInputChannels()), blockSize);
        juce::MidiBuffer midi;

        for (int i = 0; i < numBlocks; ++i)
        {
            buffer.clear();
            sineBuffer.clear();
            sine.processBlock (sineBuffer, midi);
            buffer.copyFrom (0, 0, sineBuffer, 0, 0, blockSize);
            buffer.copyFrom (1, 0, sineBuffer, 1, 0, blockSize);
            processor.processBlock (buffer, midi);
        }

        return buffer.getRMSLevel (0, 0, blockSize);
    }

    // Impulse response, rendered in `chunkSize` pieces.
    juce::AudioBuffer<float> renderImpulseResponse (DelayProcessor& delay, int totalSamples, int chunkSize,
                                                     float impulseAmplitudeL, float impulseAmplitudeR)
    {
        juce::AudioBuffer<float> result (2, totalSamples);
        juce::AudioBuffer<float> chunk (2, chunkSize);
        juce::MidiBuffer midi;

        int rendered = 0;
        bool first = true;
        while (rendered < totalSamples)
        {
            const auto thisChunk = juce::jmin (chunkSize, totalSamples - rendered);
            chunk.setSize (2, thisChunk, false, false, true);
            chunk.clear();
            if (first)
            {
                chunk.setSample (0, 0, impulseAmplitudeL);
                chunk.setSample (1, 0, impulseAmplitudeR);
                first = false;
            }
            delay.processBlock (chunk, midi);
            result.copyFrom (0, rendered, chunk, 0, 0, thisChunk);
            result.copyFrom (1, rendered, chunk, 1, 0, thisChunk);
            rendered += thisChunk;
        }
        return result;
    }

    int indexOfPeak (const juce::AudioBuffer<float>& buffer, int channel)
    {
        int peakIndex = 0;
        float peakValue = 0.0f;
        const auto* data = buffer.getReadPointer (channel);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            if (std::abs (data[i]) > peakValue)
            {
                peakValue = std::abs (data[i]);
                peakIndex = i;
            }
        }
        return peakIndex;
    }
}

/**
    Offline deterministic node render tests, per spec §2.3.
    Real devices are covered by --audio-selftest.
*/
class NodeProcessorTests final : public juce::UnitTest
{
public:
    NodeProcessorTests() : juce::UnitTest ("NodeProcessors", "Loom") {}

    void runTest() override
    {
        beginTest ("Gain at 1.0 passes the signal through unchanged");
        runGainUnityTest();

        beginTest ("Mixer sums two inputs at their set levels; automated Mute silences");
        runMixerTest();

        beginTest ("Envelope: Velocity scales the peak by note velocity");
        runEnvelopeVelocityTest();

        beginTest ("FeedbackDelay ping-pong: a real cycle circulates, delayed by one loop length, attenuated per pass");
        runFeedbackDelayPingPongTest();

        beginTest ("FeedbackDelay keeps a fixed 128-sample delay across passes of varying length");
        for (const int prepared : { 32, 128, 512, 2048 })
            runFeedbackDelayVaryingPassTest (prepared);

        beginTest ("Filter: lowpass/highpass pass-attenuate as expected; low-shelf/high-shelf/peak boost only their intended band");
        runFilterTest();

        beginTest ("Compressor: gain-reduces a signal above threshold, passes one below threshold near-unity");
        runCompressorTest();

        beginTest ("Filter stays finite with its cutoff past Nyquist; Filter, Delay and Compressor recover from one Inf block");
        runNonFiniteRecoveryTest();

        beginTest ("Delay: exact echo timing (free + synced), feedback decay, ping-pong bounce, freeze, feedback filter shaping, dry/wet");
        runDelayTest();

        beginTest ("Looper: an export at another rate plays the loop resampled, then the live take comes back");
        runLooperExportRateTest();

        beginTest ("Latency reserve: Limiter, Pitch Shifter Live and Saturation delay audio by the reported worst case");
        runLatencyReserveTest();

        beginTest ("Chord: scale stacks, Drop 2, Smooth, Clock slots, and no stuck notes under changes");
        runChordTest();
    }

private:
    // Settles smoothing on silence, then times an impulse.
    static int impulseDelay (juce::AudioProcessor& processor, int channels)
    {
        constexpr int block = 512;
        processor.prepareToPlay (48000.0, block);
        juce::AudioBuffer<float> buffer (channels, block);
        juce::MidiBuffer midi;
        for (int b = 0; b < 20; ++b)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        int peakAt = -1;
        float peak = 0.0f;
        for (int b = 0; b < 12; ++b)
        {
            buffer.clear();
            if (b == 0)
                buffer.setSample (0, 0, 0.25f);
            processor.processBlock (buffer, midi);
            for (int i = 0; i < block; ++i)
                if (std::abs (buffer.getSample (0, i)) > peak)
                {
                    peak = std::abs (buffer.getSample (0, i));
                    peakAt = b * block + i;
                }
        }
        return peakAt;
    }

    struct ChordHarness
    {
        struct Head final : juce::AudioPlayHead
        {
            PositionInfo info;
            juce::Optional<PositionInfo> getPosition() const override { return info; }
        };

        ChordProcessor node;
        Head head;
        std::array<int, 16 * 128> sounding {};
        int errors = 0;
        static constexpr int block = 256;
        int64_t now = 0;
        std::vector<std::pair<int64_t, int>> onsets;
        juce::MidiBuffer output;

        ChordHarness()
        {
            node.setPlayHead (&head);
            node.prepareToPlay (48000.0, block);
            head.info.setBpm (120.0);
        }

        void set (uint32_t id, float v) { node.setParamValue (id, v); }

        void run (juce::MidiBuffer in = {})
        {
            juce::AudioBuffer<float> buffer (0, block);
            node.processBlock (buffer, in);
            for (const auto m : in)
            {
                const auto msg = m.getMessage();
                auto& n = sounding[(size_t) ((msg.getChannel() - 1) * 128 + msg.getNoteNumber())];
                if (msg.isNoteOn())
                {
                    errors += n++ > 0 ? 1 : 0;
                    onsets.emplace_back (now + m.samplePosition, msg.getNoteNumber());
                }
                else if (msg.isNoteOff())
                    errors += n-- <= 0 ? 1 : 0;
            }
            output = in;
            now += block;
            if (head.info.getIsPlaying())
                head.info.setPpqPosition (*head.info.getPpqPosition() + block * 2.0 / 48000.0);
        }

        void note (bool on, int pitch, int offset = 0)
        {
            juce::MidiBuffer in;
            in.addEvent (on ? juce::MidiMessage::noteOn (1, pitch, (juce::uint8) 100)
                            : juce::MidiMessage::noteOff (1, pitch), offset);
            run (in);
        }

        std::vector<int> notes() const
        {
            std::vector<int> out;
            for (int i = 0; i < (int) sounding.size(); ++i)
                if (sounding[(size_t) i] > 0)
                    out.push_back (i % 128);
            return out;
        }
    };

    static std::vector<int> pitchClassesFromRoot (const chord::Chord& c)
    {
        std::vector<int> out;
        for (const int p : c.pitches)
            out.push_back (((p - c.root) % 12 + 12) % 12);
        std::sort (out.begin(), out.end());
        return out;
    }

    void runChordTest()
    {
        using namespace chord;
        {
            Settings s;
            s.smooth = false;
            const auto key = makeKey (0, 0);
            const std::vector<std::vector<int>> expected {
                { 0, 4, 7, 11 }, { 0, 3, 7, 10 }, { 0, 3, 7, 10 }, { 0, 4, 7, 11 },
                { 0, 4, 7, 10 }, { 0, 3, 7, 10 }, { 0, 3, 6, 10 } };
            const int whiteKeys[] { 60, 62, 64, 65, 67, 69, 71 };
            for (size_t i = 0; i < expected.size(); ++i)
                expect (pitchClassesFromRoot (buildChord (whiteKeys[i], s, key, -1, 60, {})) == expected[i],
                        "C Major 7ths: Cmaj7 Dm7 Em7 Fmaj7 G7 Am7 Bm7b5");

            s.mode = Mode::Shape;
            s.voicing = Voicing::Drop2;
            const auto drop2 = buildChord (60, s, key, -1, 60, {});
            expect (std::vector<int> (drop2.pitches.begin(), drop2.pitches.end()) == std::vector<int> { 55, 60, 64, 71 },
                    "Maj7 Drop 2 on C3 is G2 C3 E3 B3");

            s.shape = 2;
            s.voicing = Voicing::Close;
            for (const int inversion : { -2, -1, 1, 2 })
            {
                s.inversion = inversion;
                expect (buildChord (60, s, key, -1, 60, {}).pitches.size == 3, "Power inversions keep the octave");
            }
            s.inversion = 0;
            s.smooth = true;
            const auto c5 = buildChord (48, s, key, -1, 60, {});
            expect (buildChord (55, s, key, -1, 60, c5.pitches).pitches.size == 3, "Smooth keeps all Power voices");

            Notes heldB;
            for (const int p : { 59, 62, 66 })
                heldB.add (p);
            const auto learned = learnSlot (heldB, makeKey (0, 8));
            expect (learned.degree == 1 && learned.alter == -1, "B over C Major Pentatonic learns as flat I");
            heldB = {};
            heldB.add (65);
            const auto gap = learnSlot (heldB, makeKey (0, 16));
            expect (gap.degree == 4 && gap.alter == -2, "F over C Hirajoshi learns as double flat IV");

            Settings wide;
            wide.mode = Mode::Learn;
            wide.learnMask = 0x3ff;
            wide.smooth = false;
            const auto capped = buildChord (60, wide, key, -1, 60, {});
            expect (capped.pitches.size == maxOutputNotes && capped.pitches.v[0] == 60
                        && capped.pitches.v[(size_t) maxOutputNotes - 1] == 69,
                    "The note cap keeps the lowest and the top");

            s.mode = Mode::Scale;
            s.voicing = Voicing::Close;
            s.smooth = true;
            Notes previous;
            for (const int p : { 60, 69, 65, 67, 60 })
            {
                const auto next = buildChord (p, s, key, -1, 60, previous);
                if (previous.size == next.pitches.size)
                    for (int i = 0; i < previous.size; ++i)
                        expect (std::abs (previous.v[(size_t) i] - next.pitches.v[(size_t) i]) <= 5,
                                "Smooth moves each voice 5 semitones or less");
                previous = next.pitches;
            }
        }

        {
            ChordHarness h;
            h.set (ChordProcessor::progParamId, 1.0f);
            h.set (ChordProcessor::advanceParamId, (float) Advance::Clock);
            h.set (ChordProcessor::sizeParamId, 0.0f);
            h.set (ChordProcessor::smoothParamId, 0.0f);
            h.head.info.setIsPlaying (true);
            h.head.info.setPpqPosition (0.0);
            h.note (true, 48);

            const std::vector<std::vector<int>> bars { { 0, 4, 7 }, { 9, 0, 4 }, { 5, 9, 0 }, { 7, 11, 2 } };
            const int blocksPerBar = (int) std::ceil (4 * 0.5 * 48000.0 / ChordHarness::block);
            for (int bar = 0; bar < 4; ++bar)
            {
                for (int b = 0; b < blocksPerBar / 2; ++b)
                    h.run();
                std::vector<int> classes;
                for (const int p : h.notes())
                    classes.push_back (p % 12);
                auto want = bars[(size_t) bar];
                std::sort (classes.begin(), classes.end());
                std::sort (want.begin(), want.end());
                expect (classes == want, "Clock plays C Am F G on bar lines, bar " + juce::String (bar + 1));
                for (int b = blocksPerBar / 2; b < blocksPerBar; ++b)
                    h.run();
            }
            h.note (false, 48);
            expect (h.notes().empty() && h.errors == 0, "Clock leaves no stuck note");

            h.head.info.setPpqPosition (9.5);
            h.note (true, 48);
            std::vector<int> classes;
            for (const int p : h.notes())
                classes.push_back (p % 12);
            std::sort (classes.begin(), classes.end());
            expect (classes == std::vector<int> { 0, 5, 9 }, "A seek into bar 3 lands on F");
            const auto display = h.node.getDisplayState();
            expect (display.slot == 2 && display.clockSlot == 2 && display.held && display.count == (int) h.notes().size(),
                    "The display shows slot 3 sounding on the clock");
            h.head.info.setIsPlaying (false);
            h.run();
            expect (h.notes().empty(), "Transport stop releases the chord");
        }

        {
            ChordHarness h;
            h.set (ChordProcessor::modeParamId, (float) Mode::Shape);
            h.set (ChordProcessor::smoothParamId, 0.0f);
            h.set (ChordProcessor::inputParamId, (float) InputMode::Mono);
            h.note (true, 48);
            h.note (true, 50);
            h.note (false, 50);
            const auto back = h.notes();
            expect (! back.empty() && back.front() == 48, "Mono returns to the key still held");
            h.note (false, 48);
            expect (h.notes().empty() && h.errors == 0, "Mono return leaves no stuck note");
        }

        runChordPlayTest();

        {
            ChordHarness h;
            juce::Random random (7);
            h.set (ChordProcessor::progParamId, 1.0f);
            h.set (ChordProcessor::strumParamId, 200.0f);
            h.set (ChordProcessor::humanizeParamId, 60.0f);
            h.set (ChordProcessor::bassParamId, 1.0f);
            h.head.info.setIsPlaying (true);
            h.head.info.setPpqPosition (0.0);
            for (int i = 0; i < 1000; ++i)
            {
                h.set (ChordProcessor::stepParamId, 1.0f + random.nextFloat() * 7.0f);
                h.set (ChordProcessor::onChangeParamId, (float) (i / 300));
                h.set (ChordProcessor::inputParamId, (float) ((i / 100) % 3));
                juce::MidiBuffer in;
                const int pitch = 40 + random.nextInt (30);
                in.addEvent (random.nextBool() ? juce::MidiMessage::noteOn (1 + random.nextInt (2), pitch, (juce::uint8) 90)
                                               : juce::MidiMessage::noteOff (1 + random.nextInt (2), pitch),
                             random.nextInt (ChordHarness::block));
                h.run (in);
            }
            juce::MidiBuffer off;
            for (int ch = 1; ch <= 2; ++ch)
                for (int p = 40; p < 70; ++p)
                    off.addEvent (juce::MidiMessage::noteOff (ch, p), 0);
            h.run (off);
            for (int b = 0; b < 100; ++b)
                h.run();
            expect (h.errors == 0, "Ref counts never double a Note On or Off");
            expect (h.notes().empty(), "1000 random Step changes and retriggers leave no stuck note");
        }
    }

    // Pitches in the order they first sounded.
    static std::vector<int> onsetOrder (const ChordHarness& h, int64_t from, int low, int high)
    {
        auto events = h.onsets;
        std::stable_sort (events.begin(), events.end());
        std::vector<int> out;
        for (const auto& [time, pitch] : events)
            if (time >= from && pitch >= low && pitch <= high)
                out.push_back (pitch);
        return out;
    }

    void runChordPlayTest()
    {
        using namespace chord;
        {
            ChordHarness h;
            h.head.info.setIsPlaying (true);
            h.head.info.setPpqPosition (0.0);
            h.note (true, 60);
            const auto first = h.notes();
            h.note (false, 60);
            h.head.info.setIsPlaying (false);
            h.run();
            h.note (true, 79);
            h.note (false, 79);
            h.head.info.setIsPlaying (true);
            h.head.info.setPpqPosition (0.0);
            h.note (true, 60);
            expect (h.notes() == first, "Each playback voices the first chord the same");
        }

        {
            ChordHarness h;
            h.node.armLearn (6);
            h.run();
            const auto learnChord = [&h]
            {
                for (const int p : { 60, 64, 67 })
                    h.note (true, p);
                for (const int p : { 60, 64, 67 })
                    h.note (false, p);
            };
            learnChord();
            ChordProcessor::LearnResult result;
            expect (h.node.takeLearnResult (result) && result.target == 6 && h.node.learnTarget() == 7,
                    "Slot Learn moves past Length to the next slot");
            learnChord();
            expect (h.node.learnTarget() == ChordProcessor::learnOff, "Slot Learn disarms after slot 8");
        }

        {
            ChordHarness h;
            h.set (ChordProcessor::modeParamId, (float) Mode::Shape);
            h.set (ChordProcessor::shapeParamId, 0.0f);
            h.set (ChordProcessor::smoothParamId, 0.0f);
            h.set (ChordProcessor::strumParamId, 20.0f);
            h.set (ChordProcessor::directionParamId, (float) Direction::Alternate);
            juce::MidiBuffer both;
            both.addEvent (juce::MidiMessage::noteOn (1, 48, (juce::uint8) 100), 0);
            both.addEvent (juce::MidiMessage::noteOn (1, 72, (juce::uint8) 100), 10);
            h.run (both);
            for (int b = 0; b < 10; ++b)
                h.run();
            expect (onsetOrder (h, 0, 0, 60).front() == 48 && onsetOrder (h, 0, 61, 127).front() == 72,
                    "Alternate strums a note group one way");

            const auto later = h.now;
            h.note (false, 48);
            h.note (true, 48);
            for (int b = 0; b < 10; ++b)
                h.run();
            expect (onsetOrder (h, later, 0, 60).front() == 55, "The next group strums the other way");
        }

        {
            ChordHarness h;
            h.set (ChordProcessor::modeParamId, (float) Mode::Shape);
            h.set (ChordProcessor::smoothParamId, 0.0f);
            h.set (ChordProcessor::humanizeParamId, 100.0f);
            int zeros = 0;
            constexpr int strikes = 200;
            for (int i = 0; i < strikes; ++i)
            {
                h.note (true, 60);
                const auto display = h.node.getDisplayState();
                for (int k = 0; k < display.count; ++k)
                    zeros += display.delayMs[(size_t) k] == 0 ? 1 : 0;
                h.note (false, 60);
            }
            expect (zeros < strikes * 13 / 10, "Humanize spreads notes instead of bunching them at 0 ms");
        }

        {
            ChordHarness h;
            h.set (ChordProcessor::modeParamId, (float) Mode::Shape);
            h.set (ChordProcessor::shapeParamId, 0.0f);
            h.set (ChordProcessor::smoothParamId, 0.0f);
            h.note (true, 60);
            juce::MidiBuffer pressure;
            pressure.addEvent (juce::MidiMessage::aftertouchChange (1, 60, 50), 0);
            h.run (pressure);
            std::vector<int> touched;
            for (const auto m : h.output)
                if (m.getMessage().isAftertouch())
                    touched.push_back (m.getMessage().getNoteNumber());
            expect (touched == std::vector<int> { 60, 64, 67 }, "Poly aftertouch reaches every chord note");
        }

        runChordHarmonyTest();
    }

    static chord::Notes notesOf (std::initializer_list<int> pitches)
    {
        chord::Notes out;
        for (const int p : pitches)
            out.add (p);
        return out;
    }

    void runChordHarmonyTest()
    {
        using namespace chord;
        const auto cMajor = makeKey (0, 0);
        {
            const auto inverted = learnSlot (notesOf ({ 64, 67, 72 }), cMajor);
            expect (inverted.degree == 1 && inverted.alter == 0 && inverted.mask == ((1 << 4) | (1 << 7) | (1 << 12)),
                    "C/E learns as I, keeping E G C above the root");
            expect (learnSlot (notesOf ({ 57, 60, 64, 67 }), cMajor).degree == 6, "A C E G over A learns as vi");
            expect (learnSlot (notesOf ({ 60, 64, 67, 69 }), cMajor).degree == 1, "C E G A over C learns as I");
        }

        {
            Settings s;
            s.prog = true;
            s.length = 1;
            s.smooth = false;
            const auto altered = [&] (int degree, int alter, int size)
            {
                s.size = size;
                s.slots[0].degree = degree;
                s.slots[0].alter = alter;
                return pitchClassesFromRoot (buildChord (60, s, cMajor, 0, 60, {}));
            };
            expect (altered (6, -1, 1) == std::vector<int> { 0, 4, 7, 11 }, "bVI borrows Abmaj7");
            expect (altered (3, -1, 1) == std::vector<int> { 0, 4, 7, 11 }, "bIII borrows Ebmaj7");
            expect (altered (7, -1, 1) == std::vector<int> { 0, 4, 7, 10 }, "bVII borrows Bb7");
            expect (altered (2, -1, 1) == std::vector<int> { 0, 4, 7, 11 }, "bII is Neapolitan Dbmaj7");
            expect (altered (4, 1, 1) == std::vector<int> { 0, 3, 6, 9 }, "#IV is a passing dim7");
            expect (altered (4, 1, 0) == std::vector<int> { 0, 3, 6 }, "#IV triad is dim");

            s.slots[0] = {};
            s.length = 2;
            s.slots[0].halves = 1;
            expect (clockSlot (s, 0.25) == 0 && clockSlot (s, 0.75) == 1, "Half-beat slots");
        }

        {
            ChordHarness h;
            juce::MidiBuffer both;
            both.addEvent (juce::MidiMessage::noteOn (1, 36, (juce::uint8) 100), 0);
            both.addEvent (juce::MidiMessage::noteOn (1, 84, (juce::uint8) 100), 1);
            h.run (both);
            const auto sounding = h.notes();
            expect (! sounding.empty() && sounding.front() <= 43 && sounding.back() >= 84,
                    "Register Input voices each chord at its own octave");
        }

        {
            ChordHarness h;
            h.set (ChordProcessor::progParamId, 1.0f);
            h.set (ChordProcessor::advanceParamId, (float) Advance::Clock);
            h.set (ChordProcessor::clockFromParamId, (float) ClockFrom::Play);
            h.set (ChordProcessor::sizeParamId, 0.0f);
            h.set (ChordProcessor::smoothParamId, 0.0f);
            h.head.info.setIsPlaying (true);
            h.head.info.setPpqPosition (9.5);
            h.head.info.setPpqPositionOfLastBarStart (8.0);
            h.note (true, 48);
            std::vector<int> classes;
            for (const int p : h.notes())
                classes.push_back (p % 12);
            std::sort (classes.begin(), classes.end());
            expect (classes == std::vector<int> { 0, 4, 7 }, "Clock From Play starts slot 1 at the play bar");
        }

        runChordReviewTest();
    }

    void runChordReviewTest()
    {
        using namespace chord;
        const auto cMajor = makeKey (0, 0);
        {
            ChordHarness h;
            h.note (true, 36);
            h.note (false, 36);
            h.run();
            h.note (true, 84);
            const auto later = h.notes();
            expect (! later.empty() && later.front() >= 72, "Register Input follows a later note up three octaves");

            h.run();
            h.note (true, 36);
            const auto both = h.notes();
            expect (both.front() <= 43 && both.back() >= 84, "A later Poly note voices at its own octave");
        }

        {
            ChordHarness h;
            h.note (true, 60);
            h.set (ChordProcessor::registerParamId, (float) Register::Fixed);
            h.set (ChordProcessor::centerParamId, 84.0f);
            h.run();
            const auto moved = h.notes();
            expect (! moved.empty() && moved.front() >= 72, "Register changes re-voice held chords");
        }

        {
            ChordHarness h;
            h.set (ChordProcessor::progParamId, 1.0f);
            h.set (ChordProcessor::lengthParamId, 3.0f);
            h.set (ChordProcessor::advanceParamId, (float) Advance::Note);
            h.set (ChordProcessor::slotParamId (1, ChordProcessor::slotChord), (float) slotChordRest);
            h.set (ChordProcessor::slotParamId (2, ChordProcessor::slotDegree), 1.0f);
            h.set (ChordProcessor::slotParamId (2, ChordProcessor::slotInversion), 2.0f);
            const auto strikeAt = [&h] (int pitch)
            {
                h.note (true, pitch);
                const auto out = h.notes();
                h.note (false, pitch);
                h.run();
                return out;
            };
            const auto first = strikeAt (60);
            const auto rest = strikeAt (60);
            const auto after = strikeAt (60);
            expect (rest.empty() && ! first.empty() && after == first, "Smooth leads across a Rest slot");
        }

        {
            expect (learnSlot (notesOf ({ 57, 60, 64 }), cMajor, 2).degree == 4, "Slot Learn discounts Shift");
            expect (learnMask (notesOf ({ 64, 67, 72 })) == ((1 << 4) | (1 << 7) | (1 << 12)),
                    "Main Learn masks above the found root");
        }

        {
            Settings s;
            s.prog = true;
            s.length = 1;
            s.smooth = false;
            s.slots[0].degree = 3;
            s.slots[0].alter = -2;
            expect (pitchClassesFromRoot (buildChord (60, s, cMajor, 0, 60, {})) == std::vector<int> { 0, 3, 7, 10 },
                    "bbIII on D takes the key's Dm7");
            s.size = 0;
            s.stack = 1;
            s.slots[0].degree = 4;
            s.slots[0].alter = 1;
            expect (pitchClassesFromRoot (buildChord (60, s, cMajor, 0, 60, {})) == std::vector<int> { 0, 2, 7 },
                    "#IV with Sus2 planes IV sus2");
        }
    }

    void runLatencyReserveTest()
    {
        LimiterProcessor limiter;
        limiter.setParamValue (LimiterProcessor::lookaheadParamId, 2.0f);
        limiter.syncLatencyToLookahead (true);
        const auto limiterDelay = impulseDelay (limiter, 2);
        expectEquals (limiter.getLatencySamples(), LimiterProcessor::lookaheadSamplesFor (LimiterProcessor::maxLookaheadMs, 48000.0));
        expectEquals (limiterDelay, limiter.getLatencySamples(), "Limiter");

        PitchShifterProcessor shifter;
        shifter.setParamValue (PitchShifterProcessor::modeParamId, 0.0f);
        shifter.setParamValue (PitchShifterProcessor::mixParamId, 0.0f);
        shifter.syncLatencyToMode (true);
        const auto shifterDelay = impulseDelay (shifter, 2);
        expectEquals (shifter.getLatencySamples(), PitchShifterProcessor::fftSize);
        expectEquals (shifterDelay, shifter.getLatencySamples(), "Pitch Shifter Live");

        using S = SaturationProcessor;
        S saturation;
        saturation.setParamValue (S::oversamplingParamId, 1.0f);
        saturation.setParamValue (S::osFilterParamId, (float) S::OsFilter::Iir);
        saturation.setParamValue (S::mixParamId, 0.0f);
        saturation.syncLatencyToSettings (true);
        const auto saturationDelay = impulseDelay (saturation, 4);
        expectEquals (saturation.getLatencySamples(), S::worstLatency());
        expect (S::worstLatency() > 0);
        expectEquals (saturationDelay, saturation.getLatencySamples(), "Saturation 2x IIR");
    }

    void runLooperExportRateTest()
    {
        constexpr double liveRate = 48000.0;
        constexpr double exportRate = 96000.0;
        constexpr double freq = 1000.0;
        constexpr int block = 512;
        constexpr int loopBlocks = 94;
        constexpr int playedBlocks = 4;
        const auto sineAt = [] (double seconds)
        { return 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * freq * seconds); };

        LooperProcessor looper;
        looper.prepareToPlay (liveRate, block);
        looper.setParamValue (LooperProcessor::thruParamId, 0.0f);

        juce::AudioBuffer<float> buffer (2, block);
        juce::MidiBuffer midi;
        int recorded = 0;
        const auto render = [&] (bool withInput)
        {
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < block; ++i)
                    buffer.setSample (ch, i, withInput ? sineAt ((recorded + i) / liveRate) : 0.0f);
            looper.processBlock (buffer, midi);
        };

        looper.queueAction (LooperProcessor::Action::record);
        for (int b = 0; b < loopBlocks; ++b, recorded += block)
            render (true);
        looper.queueAction (LooperProcessor::Action::record);
        for (int b = 0; b < playedBlocks; ++b)
            render (false);
        expect (looper.getState() == LooperProcessor::State::playing, "the take plays");

        looper.setNonRealtime (true);
        looper.prepareToPlay (exportRate, block);
        expectWithinAbsoluteError (looper.getLengthSeconds(), (float) (recorded / liveRate), 1.0e-4f,
                                   "the export copy keeps the take's duration");

        const int playedSamples = playedBlocks * block * 2;
        float worst = 0.0f;
        for (int b = 0; b < 80; ++b)
        {
            render (false);
            for (int i = 0; i < block; ++i)
            {
                const auto expected = sineAt ((playedSamples + b * block + i) / exportRate);
                worst = juce::jmax (worst, std::abs (buffer.getSample (0, i) - expected));
            }
        }
        expectLessThan (worst, 1.0e-3f, "the export plays the loop at pitch, from the live position");

        looper.setNonRealtime (false);
        looper.prepareToPlay (liveRate, block);
        render (false);
        float restored = 0.0f;
        for (int i = 0; i < block; ++i)
            restored = juce::jmax (restored, std::abs (buffer.getSample (0, i)
                                                       - sineAt ((playedBlocks * block + i) / liveRate)));
        expectLessThan (restored, 1.0e-5f, "the live take resumes untouched where it stood");
    }

    void runGainUnityTest()
    {
        juce::AudioProcessorGraph graph;
        auto* sine = graph.addNode (std::make_unique<SineSourceProcessor> (440.0f, 0.5f)).get();
        auto* gain = graph.addNode (std::make_unique<GainProcessor>()).get();
        auto* out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode)).get();

        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        for (int ch = 0; ch < 2; ++ch)
        {
            graph.addConnection ({ { sine->nodeID, ch }, { gain->nodeID, ch } });
            graph.addConnection ({ { gain->nodeID, ch }, { out->nodeID, ch } });
        }

        dynamic_cast<ParameterizedNode*> (gain->getProcessor())->setParamValue (1, juce::Decibels::gainToDecibels (1.0f));

        const auto buffer = runSettled (graph);
        const auto rms = buffer.getRMSLevel (0, 0, blockSize);

        expectWithinAbsoluteError (rms, sineRms (0.5f), 0.01f,
                                   "gain=1.0 should leave the sine's amplitude unchanged");
    }

    void runMixerTest()
    {
        juce::AudioProcessorGraph graph;
        auto* sine1 = graph.addNode (std::make_unique<SineSourceProcessor> (440.0f, 0.4f)).get();
        auto* sine2 = graph.addNode (std::make_unique<SineSourceProcessor> (440.0f, 0.4f)).get();
        auto* mixer = graph.addNode (std::make_unique<MixerProcessor>()).get();
        auto* out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode)).get();

        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        // Matches the Mixer's port layout.
        for (int ch = 0; ch < 2; ++ch)
        {
            graph.addConnection ({ { sine1->nodeID, ch }, { mixer->nodeID, ch } });
            graph.addConnection ({ { sine2->nodeID, ch }, { mixer->nodeID, ch + 2 } });
            graph.addConnection ({ { mixer->nodeID, ch }, { out->nodeID, ch } });
        }

        auto* param = dynamic_cast<ParameterizedNode*> (mixer->getProcessor());
        // Levels are dB; the minimum is effectively silent.
        param->setParamValue (1, 0.0f);                       // 0dB, unity
        param->setParamValue (2, MixerProcessor::minLevelDb);  // effectively muted

        const auto buffer = runSettled (graph);
        const auto rms = buffer.getRMSLevel (0, 0, blockSize);

        // Proves ports read distinct channel ranges.
        expectWithinAbsoluteError (rms, sineRms (0.4f), 0.01f,
                                   "muting input 2 should leave exactly input 1's level");

        param->setParamValue (MixerProcessor::outputLevelParamId, -6.0f);
        const auto scaled = runSettled (graph);
        expectWithinAbsoluteError (scaled.getRMSLevel (0, 0, blockSize),
                                   sineRms (0.4f) * juce::Decibels::decibelsToGain (-6.0f), 0.01f,
                                   "Output Level should scale the summed mix");

        // The router delivers automated Mute as a ramp.
        const auto deliverMute = [param] (float v)
        {
            const std::array<float, 4> ramp { v, v, v, v };
            param->setParamValueRamp (MixerProcessor::muteParamBase + 1, ramp.data(), (int) ramp.size());
        };
        deliverMute (1.0f);
        expectLessThan (runSettled (graph).getRMSLevel (0, 0, blockSize), 1.0e-3f, "an automated Mute silences");
        deliverMute (0.0f);
        expectWithinAbsoluteError (runSettled (graph).getRMSLevel (0, 0, blockSize),
                                   sineRms (0.4f) * juce::Decibels::decibelsToGain (-6.0f), 0.01f,
                                   "an automated unmute restores the level");
    }

    // Peak of an instant Attack, per Velocity amount.
    void runEnvelopeVelocityTest()
    {
        const auto peakFor = [] (float amount, juce::uint8 velocity)
        {
            EnvelopeProcessor env;
            SourceValueBlock cell;
            env.setOutputCell (&cell);
            env.prepareToPlay (sampleRate, blockSize);
            env.setParamValue (EnvelopeProcessor::attackMsParamId, 0.0f);
            env.setParamValue (EnvelopeProcessor::decayMsParamId, 5000.0f);
            env.setParamValue (EnvelopeProcessor::velocityParamId, amount);

            juce::AudioBuffer<float> buffer (1, blockSize);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 60, velocity), 0);
            env.processBlock (buffer, midi);
            return cell.samples[0];
        };

        expectWithinAbsoluteError (peakFor (0.0f, 32), 1.0f, 1.0e-3f, "Velocity 0 ignores velocity");
        expectWithinAbsoluteError (peakFor (1.0f, 127), 1.0f, 1.0e-3f, "full velocity peaks at 1");
        expectWithinAbsoluteError (peakFor (1.0f, 32), 32.0f / 127.0f, 1.0e-3f, "Velocity 1 peaks at velocity");
        expectWithinAbsoluteError (peakFor (0.5f, 0x40), 1.0f - 0.5f * (1.0f - 64.0f / 127.0f), 1.0e-3f,
                                   "half amount blends");
    }

    /**
        §4.2 acceptance: wired as GraphModel wires it.
        Each pass's RMS must halve the previous one.
    */
    void runFeedbackDelayPingPongTest()
    {
        juce::AudioProcessorGraph graph;
        auto* mixer = graph.addNode (std::make_unique<MixerProcessor>()).get();
        auto* feedbackGain = graph.addNode (std::make_unique<GainProcessor>()).get();

        auto state = std::make_shared<FeedbackDelayState>();
        auto* tap = graph.addNode (std::make_unique<FeedbackDelayTapProcessor> (state)).get();
        auto* capture = graph.addNode (std::make_unique<FeedbackDelayCaptureProcessor> (state)).get();

        auto* out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode)).get();

        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        for (int ch = 0; ch < 2; ++ch)
        {
            graph.addConnection ({ { tap->nodeID, ch }, { mixer->nodeID, ch + 2 } });       // tap -> mixer.in2
            graph.addConnection ({ { mixer->nodeID, ch }, { feedbackGain->nodeID, ch } });  // mixer.out -> attenuator
            graph.addConnection ({ { feedbackGain->nodeID, ch }, { capture->nodeID, ch } }); // attenuator -> capture
            graph.addConnection ({ { mixer->nodeID, ch }, { out->nodeID, ch } });           // mixer.out -> observation
        }

        graph.addConnection ({ { tap->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { capture->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });

        // Settle the attenuator before injecting.
        dynamic_cast<ParameterizedNode*> (feedbackGain->getProcessor())->setParamValue (1, juce::Decibels::gainToDecibels (0.5f));
        runSettled (graph);

        // Inject one loop, then remove the source.
        // The sine fits two cycles per pass.
        constexpr int pass = FeedbackDelayState::loopDelaySamples;
        auto* sine = graph.addNode (std::make_unique<SineSourceProcessor> ((float) (sampleRate / (pass / 2)), 0.5f)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { sine->nodeID, ch }, { mixer->nodeID, ch } });

        juce::AudioBuffer<float> buffer (2, pass);
        juce::MidiBuffer midi;

        buffer.clear();
        graph.processBlock (buffer, midi); // block 0: dry, no feedback yet
        const auto rms0 = buffer.getRMSLevel (0, 0, pass);
        expectWithinAbsoluteError (rms0, sineRms (0.5f), 0.01f,
                                   "the first block should be an unattenuated passthrough of the injected sine");

        graph.removeNode (sine->nodeID);

        buffer.clear();
        graph.processBlock (buffer, midi); // block 1: first echo
        const auto rms1 = buffer.getRMSLevel (0, 0, pass);
        expectWithinAbsoluteError (rms1, rms0 * 0.5f, 0.01f,
                                   "one block later, block 0's echo should reappear at half amplitude - "
                                   "proof the loop actually delayed and carried the signal, not dropped it");

        buffer.clear();
        graph.processBlock (buffer, midi); // block 2: attenuated twice
        const auto rms2 = buffer.getRMSLevel (0, 0, pass);
        expectWithinAbsoluteError (rms2, rms0 * 0.25f, 0.01f,
                                   "each further block should halve again, not collapse to silence or noise");

        buffer.clear();
        graph.processBlock (buffer, midi); // block 3
        const auto rms3 = buffer.getRMSLevel (0, 0, pass);
        expect (std::isfinite (rms3), "a feedback loop must stay finite - no NaN/Inf runaway");
        expectWithinAbsoluteError (rms3, rms0 * 0.125f, 0.01f,
                                   "decay should keep following the expected geometric pattern, not diverge");
    }

    // Varying pass lengths must keep the delay exact.
    // whatever the prepared block size.
    void runFeedbackDelayVaryingPassTest (int preparedBlockSize)
    {
        constexpr int delay = FeedbackDelayState::loopDelaySamples;
        auto state = std::make_shared<FeedbackDelayState>();
        FeedbackDelayTapProcessor tap (state);
        FeedbackDelayCaptureProcessor capture (state);
        tap.prepareToPlay (sampleRate, preparedBlockSize);
        capture.prepareToPlay (sampleRate, preparedBlockSize);

        const int passLengths[] = { 64, 57, 64, 100, 128, 1, 31, 128, 64, 127, 128, 3 };
        juce::MidiBuffer midi;
        int64_t time = 0;
        int mismatches = 0;

        for (const int n : passLengths)
        {
            juce::AudioBuffer<float> out (2, n);
            out.clear();
            tap.processBlock (out, midi);

            for (int i = 0; i < n; ++i)
            {
                const auto t = time + i;
                const float expected = t < delay ? 0.0f : (float) (t - delay + 1);
                if (out.getSample (0, i) != expected || out.getSample (1, i) != -expected)
                    ++mismatches;
            }

            // A counting signal exposes repeats and drops.
            juce::AudioBuffer<float> in (2, n);
            for (int i = 0; i < n; ++i)
            {
                in.setSample (0, i, (float) (time + i + 1));
                in.setSample (1, i, -(float) (time + i + 1));
            }
            capture.processBlock (in, midi);

            time += n;
        }

        expectEquals (mismatches, 0, "the tap should replay the capture exactly loopDelaySamples late, prepared at "
                                     + juce::String (preparedBlockSize));
    }

    void runFilterTest()
    {
        // Lowpass passes below cutoff, kills above.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f); // lowpass

            const auto lowRms = renderSineThrough (filter, 100.0f, 0.5f);
            expectWithinAbsoluteError (lowRms, sineRms (0.5f), sineRms (0.5f) * 0.25f,
                                       "lowpass should leave a tone well below cutoff close to unchanged");
        }
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f); // lowpass

            const auto highRms = renderSineThrough (filter, 8000.0f, 0.5f);
            expect (highRms < sineRms (0.5f) * 0.2f,
                    "lowpass should strongly attenuate a tone well above cutoff");
        }

        // Highpass: roles flip.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
            filter.setParamValue (FilterProcessor::modeParamId, 1.0f); // highpass

            const auto lowRms = renderSineThrough (filter, 100.0f, 0.5f);
            expect (lowRms < sineRms (0.5f) * 0.2f,
                    "highpass should strongly attenuate a tone well below cutoff");
        }

        // Low shelf boosts only below its corner.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 200.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 3.0f); // low-shelf
            filter.setParamValue (FilterProcessor::gainParamId, 12.0f);

            const auto boostedRms = renderSineThrough (filter, 60.0f, 0.1f);
            expect (boostedRms > sineRms (0.1f) * 1.5f,
                    "low-shelf with positive gain should boost a tone well below the corner frequency");

            const auto untouchedRms = renderSineThrough (filter, 8000.0f, 0.1f);
            expectWithinAbsoluteError (untouchedRms, sineRms (0.1f), sineRms (0.1f) * 0.25f,
                                       "low-shelf should leave a tone well above the corner frequency close to unchanged");
        }

        // High shelf: roles flip.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 4000.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 4.0f); // high-shelf
            filter.setParamValue (FilterProcessor::gainParamId, 12.0f);

            const auto boostedRms = renderSineThrough (filter, 12000.0f, 0.1f);
            expect (boostedRms > sineRms (0.1f) * 1.5f,
                    "high-shelf with positive gain should boost a tone well above the corner frequency");
        }

        // Peak boosts only near center.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 1.0f);
            filter.setParamValue (FilterProcessor::modeParamId, 5.0f); // peak
            filter.setParamValue (FilterProcessor::gainParamId, 12.0f);

            const auto centerRms = renderSineThrough (filter, 1000.0f, 0.1f);
            expect (centerRms > sineRms (0.1f) * 1.5f,
                    "peak with positive gain should boost a tone at the center frequency");

            const auto farRms = renderSineThrough (filter, 80.0f, 0.1f);
            expectWithinAbsoluteError (farRms, sineRms (0.1f), sineRms (0.1f) * 0.25f,
                                       "peak should leave a tone well away from the center frequency close to unchanged");
        }

        // LowPass to shelf must reach the shelf path.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 200.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f); // lowpass
            renderSineThrough (filter, 60.0f, 0.1f);

            filter.setParamValue (FilterProcessor::modeParamId, 3.0f); // low-shelf
            filter.setParamValue (FilterProcessor::gainParamId, 12.0f);

            const auto boostedRms = renderSineThrough (filter, 60.0f, 0.1f);
            expect (boostedRms > sineRms (0.1f) * 1.5f,
                    "a live switch from lowpass to low-shelf should boost below the corner");

            const auto untouchedRms = renderSineThrough (filter, 8000.0f, 0.1f);
            expectWithinAbsoluteError (untouchedRms, sineRms (0.1f), sineRms (0.1f) * 0.25f,
                                       "a live switch from lowpass to low-shelf should stop low-passing");
        }

        // A mid-block cutoff ramp must act within the block.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f);   // lowpass
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);

            // Settle low first, so an ignored ramp shows.
            filter.setParamValue (FilterProcessor::cutoffParamId, 300.0f);
            {
                SineSourceProcessor settle (12000.0f, 0.5f);
                settle.prepareToPlay (sampleRate, blockSize);
                juce::AudioBuffer<float> settleBuffer (2, blockSize);
                juce::MidiBuffer settleMidi;
                for (int i = 0; i < 10; ++i)
                {
                    settleBuffer.clear();
                    settle.processBlock (settleBuffer, settleMidi);
                    filter.processBlock (settleBuffer, settleMidi);
                }
            }

            std::array<float, (size_t) blockSize> ramp {};
            for (int i = 0; i < blockSize; ++i)
                ramp[(size_t) i] = i < blockSize / 2 ? 300.0f : 18000.0f;
            filter.setParamValueRamp (FilterProcessor::cutoffParamId, ramp.data(), blockSize);

            SineSourceProcessor sine (12000.0f, 0.5f);
            sine.prepareToPlay (sampleRate, blockSize);
            juce::AudioBuffer<float> sineBuffer (2, blockSize);
            juce::MidiBuffer midi;
            sineBuffer.clear();
            sine.processBlock (sineBuffer, midi);

            juce::AudioBuffer<float> buffer (2, blockSize);
            buffer.copyFrom (0, 0, sineBuffer, 0, 0, blockSize);
            buffer.copyFrom (1, 0, sineBuffer, 1, 0, blockSize);
            filter.processBlock (buffer, midi);

            const auto firstHalfRms = buffer.getRMSLevel (0, 0, blockSize / 2);
            const auto secondHalfRms = buffer.getRMSLevel (0, blockSize / 2, blockSize / 2);

            expect (secondHalfRms > firstHalfRms * 2.0f,
                    "a per-sample cutoff ramp from low to high within ONE block should make the SECOND half of "
                    "that same block's output measurably louder than the first, proving the filter genuinely "
                    "responded mid-block rather than only reacting at the next block boundary");
        }

        // Steeper Slope attenuates more.
        {
            auto measureLowpassAt = [] (int slope) -> float
            {
                FilterProcessor filter;
                filter.prepareToPlay (sampleRate, blockSize);
                filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
                filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
                filter.setParamValue (FilterProcessor::modeParamId, 0.0f); // lowpass
                filter.setParamValue (FilterProcessor::slopeParamId, (float) slope);
                return renderSineThrough (filter, 4000.0f, 0.5f);   // 2 octaves above
            };

            const auto slope6Rms = measureLowpassAt (0);
            const auto slope12Rms = measureLowpassAt (1);
            const auto slope24Rms = measureLowpassAt (2);

            expect (slope6Rms > slope12Rms * 1.5f,
                    "lowpass Slope6 (first-order) should attenuate a tone above cutoff less than Slope12 (the default)");
            expect (slope12Rms > slope24Rms * 1.5f,
                    "lowpass Slope24 (2 cascaded stages) should attenuate a tone above cutoff more than Slope12 (the default)");
        }

        // Highpass: same, tone below cutoff.
        {
            auto measureHighpassAt = [] (int slope) -> float
            {
                FilterProcessor filter;
                filter.prepareToPlay (sampleRate, blockSize);
                filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
                filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
                filter.setParamValue (FilterProcessor::modeParamId, 1.0f); // highpass
                filter.setParamValue (FilterProcessor::slopeParamId, (float) slope);
                return renderSineThrough (filter, 250.0f, 0.5f);   // 2 octaves below
            };

            const auto slope6Rms = measureHighpassAt (0);
            const auto slope12Rms = measureHighpassAt (1);
            const auto slope24Rms = measureHighpassAt (2);

            expect (slope6Rms > slope12Rms * 1.5f,
                    "highpass Slope6 (first-order) should attenuate a tone below cutoff less than Slope12 (the default)");
            expect (slope12Rms > slope24Rms * 1.5f,
                    "highpass Slope24 (2 cascaded stages) should attenuate a tone below cutoff more than Slope12 (the default)");
        }

        // BandPass cascades 1, 2 or 4 stages.
        {
            auto measureBandpassAt = [] (int slope) -> float
            {
                FilterProcessor filter;
                filter.prepareToPlay (sampleRate, blockSize);
                filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
                filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
                filter.setParamValue (FilterProcessor::modeParamId, 2.0f); // bandpass
                filter.setParamValue (FilterProcessor::slopeParamId, (float) slope);
                return renderSineThrough (filter, 4000.0f, 0.5f);   // 2 octaves above
            };

            const auto slope6Rms = measureBandpassAt (0);
            const auto slope12Rms = measureBandpassAt (1);
            const auto slope24Rms = measureBandpassAt (2);

            expect (slope6Rms > slope12Rms * 1.5f,
                    "bandpass Slope6 (1 stage) should attenuate a tone far from center less than Slope12 (2 stages)");
            expect (slope12Rms > slope24Rms * 1.5f,
                    "bandpass Slope24 (4 stages) should attenuate a tone far from center more than Slope12 (2 stages)");
        }

        // Shelf and Peak ignore Slope.
        {
            auto measureLowShelfAt = [] (int slope) -> float
            {
                FilterProcessor filter;
                filter.prepareToPlay (sampleRate, blockSize);
                filter.setParamValue (FilterProcessor::cutoffParamId, 200.0f);
                filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
                filter.setParamValue (FilterProcessor::modeParamId, 3.0f); // low-shelf
                filter.setParamValue (FilterProcessor::gainParamId, 12.0f);
                filter.setParamValue (FilterProcessor::slopeParamId, (float) slope);
                return renderSineThrough (filter, 60.0f, 0.1f);
            };

            expectWithinAbsoluteError (measureLowShelfAt (0), measureLowShelfAt (2), 0.0001f,
                                       "Slope should have no effect on a shelf/peak mode's response");
        }

        // Input and output spectra: 24 log bands.
        // Block size equals FFT size: one transform per block.
        const double bandRatio = juce::jmin (20000.0, sampleRate * 0.5) / 20.0;
        auto bandOf = [bandRatio] (double freqHz)
        {
            const int b = (int) std::floor ((double) FilterProcessor::spectrumBandCount
                                                * std::log (freqHz / 20.0) / std::log (bandRatio));
            return juce::jlimit (0, FilterProcessor::spectrumBandCount - 1, b);
        };
        auto loudestBand = [] (const std::array<float, (size_t) FilterProcessor::spectrumBandCount>& bands)
        {
            int loudest = 0;
            for (int i = 1; i < FilterProcessor::spectrumBandCount; ++i)
                if (bands[(size_t) i] > bands[(size_t) loudest])
                    loudest = i;
            return loudest;
        };

        // Open lowpass: 1kHz shows in both analyzers.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f);       // lowpass
            filter.setParamValue (FilterProcessor::cutoffParamId, 20000.0f); // wide open
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);

            renderSineThrough (filter, 1000.0f, 0.5f, 80);

            std::array<float, (size_t) FilterProcessor::spectrumBandCount> inBands {}, outBands {};
            filter.copyInputSpectrumBands (inBands.data());
            filter.copyOutputSpectrumBands (outBands.data());

            expect (inBands[(size_t) loudestBand (inBands)] > 0.6f && outBands[(size_t) loudestBand (outBands)] > 0.6f,
                    "a sustained 0.5-amplitude tone should drive both analyzers' bands well up the normalised range");
            expect (std::abs (loudestBand (inBands) - bandOf (1000.0)) <= 1
                        && std::abs (loudestBand (outBands) - bandOf (1000.0)) <= 1,
                    "the loudest band of both the pre- and post-filter spectrum should contain the 1kHz tone");
            expect (inBands[0] < 0.35f && inBands[(size_t) FilterProcessor::spectrumBandCount - 1] < 0.35f,
                    "a single 1kHz tone should leave the pre-filter spectrum's lowest and highest bands near the floor");

            juce::AudioBuffer<float> silence (2, blockSize);
            juce::MidiBuffer midi;
            for (int i = 0; i < 120; ++i)
            {
                silence.clear();
                filter.processBlock (silence, midi);
            }
            filter.copyInputSpectrumBands (inBands.data());
            filter.copyOutputSpectrumBands (outBands.data());

            float maxAfterSilence = 0.0f;
            for (int i = 0; i < FilterProcessor::spectrumBandCount; ++i)
                maxAfterSilence = juce::jmax (maxAfterSilence, inBands[(size_t) i], outBands[(size_t) i]);
            expect (maxAfterSilence < 0.05f,
                    "every band of both spectra should decay back toward the floor once the input is silent");
        }

        // Steep lowpass: output reads far below input.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f);      // lowpass
            filter.setParamValue (FilterProcessor::cutoffParamId, 300.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);

            renderSineThrough (filter, 8000.0f, 0.5f, 80);

            std::array<float, (size_t) FilterProcessor::spectrumBandCount> inBands {}, outBands {};
            filter.copyInputSpectrumBands (inBands.data());
            filter.copyOutputSpectrumBands (outBands.data());

            const auto toneBand = (size_t) bandOf (8000.0);
            expect (inBands[toneBand] > 0.6f,
                    "the pre-filter spectrum should show the 8kHz tone at near-full level");
            expect (outBands[toneBand] < inBands[toneBand] - 0.25f,
                    "a steep lowpass 4+ octaves below the tone should pull the post-filter spectrum's "
                    "tone band well below the pre-filter one's");
        }
    }

    // One block holds an Inf sample.
    template <typename Processor>
    void feedInfBlock (Processor& processor)
    {
        juce::AudioBuffer<float> buffer (juce::jmax (2, processor.getTotalNumInputChannels()), blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        buffer.setSample (0, 10, std::numeric_limits<float>::infinity());
        buffer.setSample (1, 10, -std::numeric_limits<float>::infinity());
        processor.processBlock (buffer, midi);
    }

    void runNonFiniteRecoveryTest()
    {
        // At 32 kHz the cutoff ceiling exceeds Nyquist.
        for (const float mode : { 0.0f, 1.0f })
        {
            for (const float slope : { 0.0f, 1.0f, 2.0f })
            {
                FilterProcessor filter;
                filter.prepareToPlay (32000.0, blockSize);
                filter.setParamValue (FilterProcessor::modeParamId, mode);
                filter.setParamValue (FilterProcessor::slopeParamId, slope);
                filter.setParamValue (FilterProcessor::cutoffParamId, 20000.0f);

                juce::AudioBuffer<float> buffer (2, blockSize);
                juce::MidiBuffer midi;
                bool finite = true;
                double phase = 0.0;

                for (int b = 0; b < 100; ++b)
                {
                    for (int i = 0; i < blockSize; ++i)
                    {
                        const float s = 0.5f * (float) std::sin (phase);
                        phase += juce::MathConstants<double>::twoPi * 1000.0 / 32000.0;
                        buffer.setSample (0, i, s);
                        buffer.setSample (1, i, s);
                    }
                    filter.processBlock (buffer, midi);
                    for (int i = 0; i < blockSize; ++i)
                        finite = finite && std::isfinite (buffer.getSample (0, i)) && std::isfinite (buffer.getSample (1, i));
                }

                expect (finite, "Filter mode " + juce::String (mode) + " slope " + juce::String (slope)
                                    + " must stay finite at a 20 kHz cutoff on a 32 kHz device");
            }
        }

        const auto expectRecovered = [this] (float rms, const juce::String& what)
        {
            expect (std::isfinite (rms) && rms > sineRms (0.5f) * 0.05f,
                    what + " must pass audio again after one Inf block, got RMS " + juce::String (rms));
        };

        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 2000.0f);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f);
            feedInfBlock (filter);
            expectRecovered (renderSineThrough (filter, 200.0f, 0.5f), "Filter");
        }
        {
            DelayProcessor delay;
            delay.prepareToPlay (sampleRate, blockSize);
            feedInfBlock (delay);
            expectRecovered (renderSineThrough (delay, 200.0f, 0.5f), "Delay");
        }
        for (const float detection : { 0.0f, 1.0f })
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::detectionModeParamId, detection);
            feedInfBlock (comp);
            expectRecovered (renderSineThrough (comp, 200.0f, 0.5f, 40),
                             detection == 0.0f ? "Compressor (Peak)" : "Compressor (RMS)");
        }
    }

    void runCompressorTest()
    {
        // Above threshold: reduced.
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            const auto outputRms = renderSineThrough (comp, 440.0f, 0.9f, 20);
            expect (outputRms < sineRms (0.9f) * 0.9f,
                    "a sine well above threshold should come out measurably gain-reduced");
        }

        // Below threshold: near unity.
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            const auto outputRms = renderSineThrough (comp, 440.0f, 0.02f, 20);
            expectWithinAbsoluteError (outputRms, sineRms (0.02f), sineRms (0.02f) * 0.2f,
                                       "a sine well below threshold should pass through close to unity gain");
        }

        // Same cases via the gain reduction readout.
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            renderSineThrough (comp, 440.0f, 0.02f, 20);
            expectWithinAbsoluteError (comp.getCurrentGainReductionDb(), 0.0f, 0.5f,
                                       "a signal below threshold should read ~0dB gain reduction");

            renderSineThrough (comp, 440.0f, 0.9f, 20);
            expect (comp.getCurrentGainReductionDb() > 3.0f,
                    "a signal well above threshold at ratio 4:1 should read a real gain reduction");
        }

        // RMS detection also catches a sustained tone.
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);
            comp.setParamValue (CompressorProcessor::detectionModeParamId,
                                 (float) CompressorProcessor::DetectionMode::Rms);

            const auto outputRms = renderSineThrough (comp, 440.0f, 0.9f, 60);
            expect (outputRms < sineRms (0.9f) * 0.9f,
                    "Detect=RMS should still measurably gain-reduce a sustained tone well above threshold");
        }

        // A loud Sidechain compresses a quiet main.
        {
            CompressorProcessor comp;
            comp.setKeyInputWired (true);
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            SineSourceProcessor mainSine (440.0f, 0.02f);    // below threshold
            SineSourceProcessor sideSine (220.0f, 0.9f);     // above threshold
            mainSine.prepareToPlay (sampleRate, blockSize);
            sideSine.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> mainBuf (2, blockSize), sideBuf (2, blockSize);
            juce::AudioBuffer<float> buffer (4, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 20; ++i)
            {
                buffer.clear();
                mainBuf.clear();
                sideBuf.clear();
                mainSine.processBlock (mainBuf, midi);
                sideSine.processBlock (sideBuf, midi);
                buffer.copyFrom (0, 0, mainBuf, 0, 0, blockSize);
                buffer.copyFrom (1, 0, mainBuf, 1, 0, blockSize);
                buffer.copyFrom (2, 0, sideBuf, 0, 0, blockSize);
                buffer.copyFrom (3, 0, sideBuf, 1, 0, blockSize);
                comp.processBlock (buffer, midi);
            }

            expect (comp.getCurrentGainReductionDb() > 3.0f,
                    "a loud sidechain should gate the compressor shut even though the quiet main input never "
                    "crosses threshold on its own");
        }

        // Unwired Sidechain: self-detection.
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            SineSourceProcessor mainSine (440.0f, 0.02f);
            mainSine.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> mainBuf (2, blockSize);
            juce::AudioBuffer<float> buffer (4, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 20; ++i)
            {
                buffer.clear();
                mainBuf.clear();
                mainSine.processBlock (mainBuf, midi);
                buffer.copyFrom (0, 0, mainBuf, 0, 0, blockSize);
                buffer.copyFrom (1, 0, mainBuf, 1, 0, blockSize);
                // Sidechain channels 2/3 left silent
                comp.processBlock (buffer, midi);
            }

            expectWithinAbsoluteError (comp.getCurrentGainReductionDb(), 0.0f, 0.5f,
                                       "an unwired Sidechain must not affect the compressor - self-detection on "
                                       "a below-threshold main signal should still read ~0dB gain reduction");
        }

        // A wired but silent Sidechain ducks nothing.
        {
            CompressorProcessor comp;
            comp.setKeyInputWired (true);
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            SineSourceProcessor mainSine (440.0f, 0.9f);   // far above threshold
            mainSine.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> mainBuf (2, blockSize);
            juce::AudioBuffer<float> buffer (4, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 20; ++i)
            {
                buffer.clear();
                mainBuf.clear();
                mainSine.processBlock (mainBuf, midi);
                buffer.copyFrom (0, 0, mainBuf, 0, 0, blockSize);
                buffer.copyFrom (1, 0, mainBuf, 1, 0, blockSize);
                comp.processBlock (buffer, midi);
            }

            expectWithinAbsoluteError (comp.getCurrentGainReductionDb(), 0.0f, 0.01f,
                                       "a wired but silent Sidechain must not fall back to self-detection");
        }
    }

    // Appends every published sample to `out`.
    static void renderNoise (NoiseModulatorProcessor& noise, TransportState& transport, SourceValueBlock& cell,
                             int blocks, std::vector<float>& out)
    {
        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        for (int b = 0; b < blocks; ++b)
        {
            noise.processBlock (buffer, midi); midi.clear();
            for (int i = 0; i < cell.numSamples; ++i)
                out.push_back (cell.samples[(size_t) i]);
            transport.advance (blockSize);
        }
    }

    static void configureNoise (NoiseModulatorProcessor& noise, float seed, float smooth)
    {
        noise.setParamValue (NoiseModulatorProcessor::syncEnabledParamId, 1.0f);
        noise.setParamValue (NoiseModulatorProcessor::syncDivisionParamId, 0.25f);   // many cycles per test
        noise.setParamValue (NoiseModulatorProcessor::seedParamId, seed);
        noise.setParamValue (NoiseModulatorProcessor::smoothParamId, smooth);
    }

    // See NoiseModulatorProcessor.h's "deterministic noise" DESIGN NOTE.
    void runNoiseDeterminismTests()
    {
        // Same Seed, same output.
        std::vector<float> first, second, otherSeed;
        for (auto* out : { &first, &second, &otherSeed })
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();

            NoiseModulatorProcessor noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            configureNoise (noise, out == &otherSeed ? 4321.0f : 1234.0f, 0.5f);
            renderNoise (noise, transport, cell, 60, *out);
        }
        expect (first == second, "the same Seed must replay the exact same output on every pass");
        expect (first != otherSeed, "a different Seed must give a different sequence");

        // Mid-song start matches a pass from the top.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();
            constexpr int skippedBlocks = 25;
            transport.advance (skippedBlocks * blockSize);

            NoiseModulatorProcessor noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            configureNoise (noise, 1234.0f, 0.5f);

            std::vector<float> lateStart;
            renderNoise (noise, transport, cell, 60 - skippedBlocks, lateStart);

            float worst = 0.0f;
            for (size_t i = 0; i < lateStart.size(); ++i)
                worst = juce::jmax (worst, std::abs (lateStart[i] - first[(size_t) skippedBlocks * blockSize + i]));
            expectLessThan (worst, 1.0e-3f, "a node placed mid-song must land on the values that position always has");
        }

        // Free-running without transport is still seeded.
        {
            NoiseModulatorProcessor a, b;
            SourceValueBlock cellA, cellB;
            a.setOutputCell (&cellA);
            b.setOutputCell (&cellB);
            a.prepareToPlay (sampleRate, blockSize);
            b.prepareToPlay (sampleRate, blockSize);
            for (auto* n : { &a, &b })
                n->setParamValue (NoiseModulatorProcessor::rateHzParamId, 7.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;
            bool same = true;
            for (int i = 0; i < 40; ++i)
            {
                a.processBlock (buffer, midi); midi.clear();
                b.processBlock (buffer, midi); midi.clear();
                same = same && cellA.last() == cellB.last();
            }
            expect (same, "two free-running nodes with the same Seed must agree sample for sample");
        }
    }

    void runNoiseShapeTests()
    {
        using Noise = NoiseModulatorProcessor;

        // Pure target function: Steps, Bias, Chance.
        {
            Noise::Shape shape;
            shape.seed = 77;
            shape.steps = 3;
            bool onLevels = true;
            for (int64_t k = -50; k < 500; ++k)
            {
                const float v = Noise::targetValue (shape, k);
                onLevels = onLevels && (v == -1.0f || v == 0.0f || v == 1.0f);
            }
            expect (onLevels, "Steps 3 must quantize every target to -1, 0 or +1");

            Noise::Shape up;
            up.seed = 77;
            up.bias = 1.0f;
            double sum = 0.0;
            for (int64_t k = 0; k < 2000; ++k)
                sum += Noise::targetValue (up, k);
            expectGreaterThan (sum / 2000.0, 0.4, "Bias +1 must push the targets well above zero");

            Noise::Shape never;
            never.seed = 77;
            never.chance = 0.0f;
            const float base = Noise::targetValue (never, 0);
            bool constant = true;
            for (int64_t k = 1; k < 300; ++k)
                constant = constant && Noise::targetValue (never, k) == base;
            expect (constant, "Chance 0 must hold one value forever");

            Noise::Shape half;
            half.seed = 77;
            half.chance = 0.5f;
            int changes = 0;
            for (int64_t k = 1; k < 1001; ++k)
                if (Noise::targetValue (half, k) != Noise::targetValue (half, k - 1))
                    ++changes;
            expect (changes > 350 && changes < 650, "Chance 50% must re-roll about every other cycle");
        }

        // Smooth 0 holds inside a cycle, Smooth 1 never holds.
        {
            expectEquals (Noise::rawCurve (-0.5f, 0.5f, 0.0f, 0.99), -0.5f, "Smooth 0 holds to the end of the cycle");
            expectEquals (Noise::rawCurve (-0.5f, 0.5f, 0.5f, 0.25), -0.5f, "Smooth 0.5 holds the first half");
            expectWithinAbsoluteError (Noise::rawCurve (-0.5f, 0.5f, 0.5f, 0.75), 0.0f, 1.0e-6f,
                                       "and is halfway through its glide at three quarters");
            expectWithinAbsoluteError (Noise::rawCurve (-0.5f, 0.5f, 1.0f, 0.5), 0.0f, 1.0e-6f,
                                       "Smooth 1 glides across the whole cycle");
        }

        // Output stage: Unipolar, Amount, Offset, clamp.
        {
            Noise::Shape s;
            s.unipolar = true;
            expectEquals (Noise::outputStage (s, -1.0f), 0.0f, "Unipolar maps -1 to 0");
            expectEquals (Noise::outputStage (s, 1.0f), 1.0f, "and +1 to 1");
            s.unipolar = false;
            s.amount = -1.0f;
            expectEquals (Noise::outputStage (s, 0.25f), -0.25f, "negative Amount inverts");
            s.amount = 1.0f;
            s.offset = 0.75f;
            expectEquals (Noise::outputStage (s, 0.5f), 1.0f, "Offset past the range clamps to +1");
        }

        // Scope: covers the window and agrees with the live output.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();

            Noise noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            configureNoise (noise, 99.0f, 0.0f);   // stepped: flat across cycle
            std::vector<float> rendered;
            renderNoise (noise, transport, cell, 30, rendered);

            Noise::Scope scope;
            noise.computeScope (scope);
            const int expected = (Noise::scopeCyclesBefore + Noise::scopeCyclesAfter) * Noise::scopeSamplesPerCycle;
            expect ((int) scope.a.size() >= expected && (int) scope.a.size() <= expected + 2,
                    "the scope must cover the whole window on its fixed grid");
            expect (scope.b.size() == scope.a.size(), "Out B shares the grid");

            const auto liveIndex = (int64_t) std::floor (noise.getCurrentPosition() * Noise::scopeSamplesPerCycle);
            const auto j = (size_t) (liveIndex - scope.first);
            expect (j < scope.a.size(), "the live position must sit inside the window");
            if (j < scope.a.size())
                expectWithinAbsoluteError (scope.a[j], rendered.back(), 1.0e-6f,
                                           "the scope at the live position must match the published output");
        }

        // Retrigger: stepped jumps to the next cycle's value at once.
        {
            Noise noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 64.0f);
            noise.setParamValue (Noise::smoothParamId, 0.0f);
            noise.setParamValue (Noise::seedParamId, 5.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer none;
            noise.processBlock (buffer, none);
            const float before = cell.last();

            juce::MidiBuffer retrigger;
            retrigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 100);
            noise.processBlock (buffer, retrigger);

            Noise::Shape shape;
            shape.seed = 5;
            shape.smooth = 0.0f;
            expectEquals (cell.samples[99], before, "the value holds up to the Note On");
            expectEquals (cell.samples[100], Noise::targetValue (shape, 1), "and takes cycle 1's value at it");
        }
    }

    // Records one playing run. `skipBlocks` starts later.
    struct NoiseRun
    {
        std::vector<float> a, b;
        std::vector<juce::MidiMessage> events;
        std::vector<int64_t> eventSamples;
    };

    template <typename Configure>
    static NoiseRun renderNoiseRun (Configure&& configure, int blocks, int skipBlocks = 0)
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (120.0);
        transport.play();
        transport.advance (skipBlocks * blockSize);

        NoiseModulatorProcessor noise;
        noise.setPlayHead (&transport);
        auto cellA = std::make_unique<SourceValueBlock>();
        auto cellB = std::make_unique<SourceValueBlock>();
        noise.setOutputCell (cellA.get());
        noise.setOutputCellB (cellB.get());
        noise.prepareToPlay (sampleRate, blockSize);
        configure (noise);

        juce::AudioBuffer<float> buffer (0, blockSize);
        NoiseRun run;
        for (int blk = 0; blk < blocks; ++blk)
        {
            juce::MidiBuffer midi;
            noise.processBlock (buffer, midi);
            for (int i = 0; i < cellA->numSamples; ++i)
            {
                run.a.push_back (cellA->samples[(size_t) i]);
                run.b.push_back (cellB->samples[(size_t) i]);
            }
            for (const auto m : midi)
            {
                run.events.push_back (m.getMessage());
                run.eventSamples.push_back ((int64_t) (skipBlocks + blk) * blockSize + m.samplePosition);
            }
            transport.advance (blockSize);
        }
        return run;
    }

    // Every stage of NoiseModulatorProcessor.h's "chain" DESIGN NOTE at once.
    static void configureFullChain (NoiseModulatorProcessor& noise)
    {
        using Noise = NoiseModulatorProcessor;
        noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
        noise.setParamValue (Noise::syncDivisionParamId, 0.25f);
        noise.setParamValue (Noise::seedParamId, 321.0f);
        noise.setParamValue (Noise::smoothParamId, 0.5f);
        noise.setParamValue (Noise::chanceParamId, 0.7f);
        noise.setParamValue (Noise::loopLengthParamId, 8.0f);
        noise.setParamValue (Noise::mutateParamId, 0.2f);
        noise.setParamValue (Noise::spreadParamId, 0.3f);
        noise.setParamValue (Noise::jitterParamId, 0.5f);
        noise.setParamValue (Noise::curveParamId, 2.0f);
        noise.setParamValue (Noise::riseFallParamId, 0.4f);
        noise.setParamValue (Noise::octavesParamId, 3.0f);
        noise.setParamValue (Noise::roughParamId, 0.6f);
        noise.setParamValue (Noise::corrBParamId, 0.3f);
    }

    void runNoiseChainTests()
    {
        using Noise = NoiseModulatorProcessor;

        // Mutate 0 replays; 100% is plain noise.
        {
            Noise::Shape plain;
            plain.seed = 31;
            Noise::Shape loop = plain;
            loop.loopLength = 8;
            loop.mutate = 0.0f;
            bool repeats = true;
            for (int64_t k = 0; k < 200; ++k)
                repeats = repeats && Noise::targetValue (loop, k) == Noise::targetValue (loop, k + 8);
            expect (repeats, "Mutate 0 must replay the loop exactly");

            loop.mutate = 1.0f;
            bool same = true;
            for (int64_t k = -20; k < 200; ++k)
                same = same && Noise::targetValue (loop, k) == Noise::targetValue (plain, k);
            expect (same, "Mutate 100% must be the plain noise");

            loop.mutate = 0.2f;
            int changed = 0;
            for (int64_t k = 1; k <= 2000; ++k)
                if (Noise::targetValue (loop, k) != Noise::targetValue (loop, k - 8))
                    ++changed;
            expect (changed > 250 && changed < 550, "Mutate 20% must re-draw about a fifth of the cycles");
        }

        // Freeze plays the stored pass, whatever the position.
        {
            Noise::Shape live;
            live.seed = 31;
            live.loopLength = 8;
            live.mutate = 0.3f;
            Noise::Shape frozen = live;
            frozen.frozen = true;
            frozen.freezePass = 5;
            bool keeps = true;
            for (int64_t k = 0; k < 120; ++k)
                keeps = keeps && Noise::targetValue (frozen, k) == Noise::targetValue (live, 5 * 8 + k % 8);
            expect (keeps, "Freeze must keep the pattern of its pass");
        }

        // Spread: 0% collapses to the centre, 100% pushes out.
        {
            Noise::Shape flat;
            flat.seed = 12;
            flat.spread = 0.0f;
            Noise::Shape wide = flat;
            wide.spread = 1.0f;
            bool centred = true;
            double wideMean = 0.0;
            for (int64_t k = 0; k < 1000; ++k)
            {
                centred = centred && std::abs (Noise::targetValue (flat, k)) < 1.0e-6f;
                wideMean += std::abs (Noise::targetValue (wide, k));
            }
            expect (centred, "Spread 0% must hold the centre");
            expectGreaterThan (wideMean / 1000.0, 0.7, "Spread 100% must push values toward the extremes");
        }

        // Jitter keeps boundaries ordered.
        {
            Noise::Shape s;
            s.seed = 9;
            s.jitter = Noise::maxJitter;
            bool ordered = true, located = true;
            for (int64_t k = -50; k < 500; ++k)
            {
                const double b0 = (double) k + Noise::boundaryOffset (s, Noise::branchA, k);
                const double b1 = (double) (k + 1) + Noise::boundaryOffset (s, Noise::branchA, k + 1);
                ordered = ordered && b1 - b0 >= 0.1 - 1.0e-9;
                const double p = b0 + 0.04;
                const double whole = std::floor (p);
                located = located && Noise::locateCycle (s, Noise::branchA, (int64_t) whole, p - whole) == k;
            }
            expect (ordered, "Jitter must keep every cycle at least a tenth long");
            expect (located, "a position must locate the jittered cycle it lies in");
        }

        // The whole chain stays deterministic and seekable.
        {
            const auto first = renderNoiseRun (configureFullChain, 120);
            const auto second = renderNoiseRun (configureFullChain, 120);
            expect (first.a == second.a && first.b == second.b, "the full chain must replay the same output");
            bool sameEvents = first.events.size() == second.events.size() && first.eventSamples == second.eventSamples;
            for (size_t i = 0; sameEvents && i < first.events.size(); ++i)
                sameEvents = first.events[i].getRawDataSize() == second.events[i].getRawDataSize()
                          && std::memcmp (first.events[i].getRawData(), second.events[i].getRawData(),
                                          (size_t) first.events[i].getRawDataSize()) == 0;
            expect (sameEvents, "Gate Out must replay the same notes");

            constexpr int skipped = 40;
            const auto late = renderNoiseRun (configureFullChain, 120 - skipped, skipped);
            float worstA = 0.0f, worstB = 0.0f;
            for (size_t i = 0; i < late.a.size(); ++i)
            {
                worstA = juce::jmax (worstA, std::abs (late.a[i] - first.a[(size_t) skipped * blockSize + i]));
                worstB = juce::jmax (worstB, std::abs (late.b[i] - first.b[(size_t) skipped * blockSize + i]));
            }
            expectLessThan (worstA, 1.0e-3f, "a node placed mid-song must land on the full chain's values");
            expectLessThan (worstB, 1.0e-3f, "and so must Out B");
        }

        // Scope matches the live output with every feature on.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();

            Noise noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            configureNoise (noise, 99.0f, 0.0f);
            noise.setParamValue (Noise::loopLengthParamId, 8.0f);
            noise.setParamValue (Noise::mutateParamId, 0.3f);
            noise.setParamValue (Noise::chanceParamId, 0.6f);
            noise.setParamValue (Noise::spreadParamId, 0.2f);
            noise.setParamValue (Noise::octavesParamId, 2.0f);
            std::vector<float> rendered;
            renderNoise (noise, transport, cell, 30, rendered);

            Noise::Scope scope;
            noise.computeScope (scope);
            const auto liveIndex = (int64_t) std::floor (noise.getCurrentPosition() * scope.samplesPerCycle);
            const auto j = (size_t) (liveIndex - scope.first);
            expect (j < scope.a.size(), "the live position must sit inside the window");
            if (j < scope.a.size())
                expectWithinAbsoluteError (scope.a[j], rendered.back(), 1.0e-6f,
                                           "the scope must run the same chain as the live output");
            expect (! scope.loopStarts.empty(), "Length on must mark the loop pass starts");
        }

        // Old projects gain v2 params and ports.
        {
            NodeDescriptor d;
            d.kind = NodeKind::NoiseModulator;
            d.id = 7;
            d.ports.push_back ({ Noise::modOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
            d.ports.push_back ({ Noise::retriggerPortId, "Retrigger", PortKind::Midi, PortDirection::In, 0 });
            d.ports.push_back ({ 3, "Smooth", PortKind::Control, PortDirection::In, 0 });
            d.params.push_back ({ Noise::syncEnabledParamId, "Sync", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
            nodeKindTraits (NodeKind::NoiseModulator).loadState (d, juce::ValueTree {});

            const auto hasPort = [&d] (PortId id) {
                return std::any_of (d.ports.begin(), d.ports.end(), [id] (const PortDescriptor& p) { return p.id == id; });
            };
            expect (hasPort (3) && hasPort (Noise::outBPortId) && hasPort (Noise::gateOutPortId) && hasPort (Noise::sampleInPortId),
                    "loading must add Out B, Gate Out and Sample In and keep the old mod port");

            bool allParams = true;
            for (uint32_t id = Noise::loopLengthParamId; id <= Noise::freezePassParamId; ++id)
                allParams = allParams && std::any_of (d.params.begin(), d.params.end(), [id] (const ParamDescriptor& p) { return p.id == id; });
            expect (allParams, "loading must add every v2 param");

            for (const auto& p : d.params)
            {
                if (p.id == Noise::sampleInParamId)
                    expect (p.mappedControlPort == std::optional<PortId> (Noise::sampleInPortId), "Sample In maps its port");
                if (p.id == Noise::loopLengthParamId)
                    expect (p.stepped && p.defaultValue == 1.0f, "Length loads stepped and Off");
            }
        }
    }

    void runNoiseOutputTests()
    {
        using Noise = NoiseModulatorProcessor;

        const auto synced16th = [] (Noise& noise) {
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 0.25f);
            noise.setParamValue (Noise::seedParamId, 55.0f);
            noise.setParamValue (Noise::smoothParamId, 0.5f);
        };

        // Out B: Corr -100% mirrors Mod Out. +100% copies it. 0 is its own.
        {
            const auto mirror = renderNoiseRun ([&] (Noise& n) { synced16th (n); n.setParamValue (Noise::corrBParamId, -1.0f); }, 40);
            const auto copy = renderNoiseRun ([&] (Noise& n) { synced16th (n); n.setParamValue (Noise::corrBParamId, 1.0f); }, 40);
            const auto own = renderNoiseRun (synced16th, 40);
            float worstMirror = 0.0f;
            for (size_t i = 0; i < mirror.a.size(); ++i)
                worstMirror = juce::jmax (worstMirror, std::abs (mirror.a[i] + mirror.b[i]));
            expectLessThan (worstMirror, 1.0e-6f, "Corr B -100% must mirror Mod Out");
            expect (copy.a == copy.b, "Corr B +100% must copy Mod Out");
            expect (own.a != own.b, "Corr B 0 must be its own stream");
            expect (own.a == mirror.a, "Corr B must never touch Mod Out");
        }

        // One note per cycle, each released.
        {
            const auto run = renderNoiseRun ([&] (Noise& n) {
                synced16th (n);
                n.setParamValue (Noise::rootParamId, 60.0f);
                n.setParamValue (Noise::rangeParamId, 12.0f);
            }, 200);

            int ons = 0;
            bool paired = true, inRange = true, halfLong = true;
            bool sounding = false;
            int64_t onAt = 0;
            const double cycleSamples = sampleRate * 60.0 / 120.0 * 0.25;
            for (size_t i = 0; i < run.events.size(); ++i)
            {
                const auto& m = run.events[i];
                if (m.isNoteOn())
                {
                    paired = paired && ! sounding;
                    sounding = true;
                    onAt = run.eventSamples[i];
                    inRange = inRange && m.getNoteNumber() >= 60 && m.getNoteNumber() <= 72;
                    ++ons;
                }
                else if (m.isNoteOff())
                {
                    paired = paired && sounding;
                    sounding = false;
                    halfLong = halfLong && std::abs ((double) (run.eventSamples[i] - onAt) - cycleSamples * 0.5) <= 2.0;
                }
            }
            const double cycles = 200.0 * blockSize / cycleSamples;
            expect (std::abs (ons - (int) std::ceil (cycles)) <= 1, "Gate Out must play one note per cycle at Chance 100%");
            expect (paired, "every Gate Out note must be released before the next one");
            expect (inRange, "Gate Out pitches must stay in Root..Root + Range");
            expect (halfLong, "a note must last Gate Len of its cycle");

            const auto sparse = renderNoiseRun ([&] (Noise& n) { synced16th (n); n.setParamValue (Noise::chanceParamId, 0.3f); }, 200);
            int sparseOns = 0;
            for (const auto& m : sparse.events)
                sparseOns += m.isNoteOn() ? 1 : 0;
            expect (sparseOns > 0 && sparseOns < ons, "Chance must thin out the gates");
        }

        // Stop releases a sounding gate and stays silent.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();
            Noise noise;
            noise.setPlayHead (&transport);
            noise.prepareToPlay (sampleRate, blockSize);
            synced16th (noise);
            juce::AudioBuffer<float> buffer (0, blockSize);

            juce::MidiBuffer first;
            noise.processBlock (buffer, first);
            expect (! first.isEmpty(), "Play starts with the first cycle's gate");
            transport.advance (blockSize);

            transport.stop();
            juce::MidiBuffer stopped;
            noise.processBlock (buffer, stopped);
            bool released = false;
            for (const auto m : stopped)
                released = released || m.getMessage().isNoteOff();
            expect (released, "Stop must release the sounding gate");

            juce::MidiBuffer still;
            noise.processBlock (buffer, still);
            expect (still.isEmpty(), "Gate Out stays silent while stopped");
        }

        // Retrig Hold freezes the clock while a note is held.
        {
            Noise noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::rateHzParamId, 5.0f);
            noise.setParamValue (Noise::retrigParamId, 2.0f);
            juce::AudioBuffer<float> buffer (0, blockSize);
            for (int i = 0; i < 5; ++i)
            {
                juce::MidiBuffer none;
                noise.processBlock (buffer, none);
            }
            const double before = noise.getCurrentPosition();

            juce::MidiBuffer press;
            press.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            noise.processBlock (buffer, press);
            expectEquals (noise.getCurrentPosition(), before, "Hold must freeze the clock while a note is held");

            juce::MidiBuffer release;
            release.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
            noise.processBlock (buffer, release);
            expectGreaterThan (noise.getCurrentPosition(), before, "and run again once it is released");
        }

        // Retrig Reset jumps to the next loop pass.
        {
            Noise noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::rateHzParamId, 5.0f);
            noise.setParamValue (Noise::loopLengthParamId, 4.0f);
            noise.setParamValue (Noise::retrigParamId, 1.0f);
            juce::AudioBuffer<float> buffer (0, blockSize);
            for (int i = 0; i < 7; ++i)
            {
                juce::MidiBuffer none;
                noise.processBlock (buffer, none);
            }
            juce::MidiBuffer note;
            note.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            noise.processBlock (buffer, note);
            const double position = noise.getCurrentPosition();
            const double oneBlock = 5.0 * blockSize / sampleRate;
            expect ((int64_t) std::floor (position) % 4 == 0 && position - std::floor (position) <= oneBlock + 1.0e-9,
                    "Reset must land on the first cycle of a loop pass");
        }

        // Sample In: the input replaces the hash at each cycle start.
        {
            Noise noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::rateHzParamId, 20.0f);
            noise.setParamValue (Noise::smoothParamId, 0.0f);
            noise.setParamModulated (Noise::sampleInParamId, 2);
            juce::AudioBuffer<float> buffer (0, blockSize);
            std::vector<float> ramp ((size_t) blockSize, -0.4f);
            for (int i = 0; i < 10; ++i)
            {
                noise.setParamValueRamp (Noise::sampleInParamId, ramp.data(), blockSize);
                juce::MidiBuffer none;
                noise.processBlock (buffer, none);
            }
            expect (noise.isSampling(), "a modulated Sample In must switch the node to sampling");
            expectWithinAbsoluteError (cell.last(), -0.4f, 1.0e-5f, "Sample & Hold must hold the sampled input");

            Noise::Scope scope;
            noise.computeScope (scope);
            expect (scope.pastOnly, "the scope must draw the past only while sampling");
        }

        runNoiseTransportEdgeTests();
    }

    // Regressions: Stop, seeks, wraps and chords.
    void runNoiseTransportEdgeTests()
    {
        using Noise = NoiseModulatorProcessor;
        juce::AudioBuffer<float> buffer (0, blockSize);
        const auto noteOn = [] (juce::MidiBuffer& m, int note) {
            m.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 100), 0);
        };

        // A Note On while stopped keeps its jump. Jitter on.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.stop();   // starts out playing
            Noise noise;
            noise.setPlayHead (&transport);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 0.25f);
            noise.setParamValue (Noise::jitterParamId, Noise::maxJitter);
            noise.setParamValue (Noise::seedParamId, 77.0f);

            juce::MidiBuffer none;
            noise.processBlock (buffer, none);
            juce::MidiBuffer note;
            noteOn (note, 60);
            noise.processBlock (buffer, note);
            const double jumped = noise.getCurrentPosition();
            juce::MidiBuffer after;
            noise.processBlock (buffer, after);
            expectEquals (noise.getCurrentPosition(), jumped, "a stopped retrigger must survive the next block");
        }

        // A seek while stopped moves the stopped clock.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.stop();
            Noise noise;
            noise.setPlayHead (&transport);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 0.25f);

            juce::MidiBuffer none;
            noise.processBlock (buffer, none);
            transport.requestSeekBeats (8.0);
            transport.applyPendingSeek();
            juce::MidiBuffer again;
            noise.processBlock (buffer, again);
            expectWithinAbsoluteError (noise.getCurrentPosition(), 32.0, 1.0e-6, "a stopped seek must relock the clock");
        }

        // A loop shorter than a cycle gates every pass.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();
            Noise noise;
            noise.setPlayHead (&transport);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 4.0f);

            int ons = 0, offs = 0;
            for (int blk = 0; blk < 40; ++blk)
            {
                if (blk > 0 && blk % 8 == 0)
                {
                    transport.requestSeek (0);
                    transport.applyPendingSeek();
                }
                juce::MidiBuffer midi;
                noise.processBlock (buffer, midi);
                for (const auto m : midi)
                {
                    ons += m.getMessage().isNoteOn() ? 1 : 0;
                    offs += m.getMessage().isNoteOff() ? 1 : 0;
                }
                transport.advance (blockSize);
            }
            expectEquals (ons, 5, "every wrap into the same cycle must fire its gate again");
            expectEquals (offs, 4, "and release the note the last pass left on");
        }

        // A chord on Retrigger advances one cycle. Like a single note.
        {
            const auto positionAfter = [&] (int notes) {
                Noise noise;
                noise.prepareToPlay (sampleRate, blockSize);
                noise.setParamValue (Noise::rateHzParamId, 5.0f);
                juce::MidiBuffer none;
                noise.processBlock (buffer, none);
                juce::MidiBuffer chord;
                for (int n = 0; n < notes; ++n)
                    noteOn (chord, 60 + n * 4);
                noise.processBlock (buffer, chord);
                return noise.getCurrentPosition();
            };
            expectEquals (positionAfter (3), positionAfter (1), "a chord must retrigger once");
        }

        // Chance 0 never draws: one fixed value, the one the walk found.
        {
            Noise::Shape s;
            s.seed = 41;
            s.chance = 0.0f;
            Noise::Shape almost = s;
            almost.chance = 1.0e-9f;
            bool fixed = true;
            for (int64_t k = -5; k < 300; ++k)
                fixed = fixed && Noise::targetValue (s, k) == Noise::targetValue (almost, k);
            expect (fixed, "Chance 0 must hold the base value");
        }
    }

    void runDelayTest()
    {
        // Feedback 0: one echo at 8820 samples.
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 200.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 0.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            const auto result = renderImpulseResponse (delay, 10240, blockSize, 1.0f, 1.0f);
            expectEquals (indexOfPeak (result, 0), 8820,
                          "a single impulse with no feedback should reproduce at exactly the configured delay time and nowhere else");
            expectWithinAbsoluteError (result.getSample (0, 8820), 1.0f, 0.02f,
                                       "the single echo should be near-unity amplitude with Feedback=0, Wet=1");
            expectWithinAbsoluteError (result.getSample (0, 4410), 0.0f, 0.02f,
                                       "no energy should appear anywhere except at the configured delay time");
        }

        // Repeats attenuate by Feedback each time.
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 100.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 50.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            const auto result = renderImpulseResponse (delay, 15360, blockSize, 1.0f, 1.0f);
            expectWithinAbsoluteError (result.getSample (0, 4410), 1.0f, 0.02f, "first repeat should be unattenuated");
            expectWithinAbsoluteError (result.getSample (0, 8820), 0.5f, 0.02f, "second repeat should be attenuated by one Feedback factor");
            expectWithinAbsoluteError (result.getSample (0, 13230), 0.25f, 0.02f, "third repeat should be attenuated by Feedback squared");
        }

        // Ping Pong: mono sum enters Left, bounces.
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 100.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 80.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 1.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            const auto result = renderImpulseResponse (delay, 14000, blockSize, 1.0f, 0.0f);
            expectWithinAbsoluteError (result.getSample (0, 4410), 0.5f, 0.02f,
                                       "ping-pong: the first echo should appear on the Left channel (where the mono-summed input entered)");
            expectWithinAbsoluteError (result.getSample (1, 4410), 0.0f, 0.02f,
                                       "ping-pong: Right channel should be silent at the first echo's position");
            expectWithinAbsoluteError (result.getSample (1, 8820), 0.4f, 0.02f,
                                       "ping-pong: the second echo should bounce to the Right channel, attenuated by Feedback");
            expectWithinAbsoluteError (result.getSample (0, 8820), 0.0f, 0.02f,
                                       "ping-pong: Left channel should be silent at the second echo's position");
        }

        // Freeze loops without decay, ignoring input.
        // One block is exactly one delay time.
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 50.0f);   // 2205 samples at 44100Hz
            delay.setParamValue (DelayProcessor::feedbackParamId, 90.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);

            constexpr int cycleSamples = 2205;
            delay.prepareToPlay (sampleRate, cycleSamples);

            SineSourceProcessor sine (440.0f, 0.5f);
            sine.prepareToPlay (sampleRate, cycleSamples);
            juce::AudioBuffer<float> buffer (2, cycleSamples);
            juce::MidiBuffer midi;

            // Cycle 0: burst enters, nothing audible.
            buffer.clear();
            sine.processBlock (buffer, midi);
            delay.processBlock (buffer, midi);

            std::vector<float> cycleRms;
            for (int cycle = 1; cycle <= 6; ++cycle)
            {
                if (cycle == 4)
                {
                    delay.setParamValue (DelayProcessor::freezeParamId, 1.0f);
                    // A loud burst Freeze must ignore.
                    buffer.clear();
                    SineSourceProcessor loudSine (440.0f, 5.0f);
                    loudSine.prepareToPlay (sampleRate, cycleSamples);
                    loudSine.processBlock (buffer, midi);
                }
                else
                {
                    buffer.clear();
                }
                delay.processBlock (buffer, midi);
                cycleRms.push_back (buffer.getRMSLevel (0, 0, cycleSamples));
            }

            // Cycles 1 to 4 still decay.
            expect (cycleRms[0] > cycleRms[1] * 1.02f, "without freeze, RMS should keep decaying cycle to cycle (1->2)");
            expect (cycleRms[1] > cycleRms[2] * 1.02f, "without freeze, RMS should keep decaying cycle to cycle (2->3)");
            expect (cycleRms[2] > cycleRms[3] * 1.02f, "without freeze, RMS should keep decaying cycle to cycle (3->4)");

            // Cycles 4 to 6 are frozen.
            expectWithinAbsoluteError (cycleRms[3], cycleRms[4], cycleRms[3] * 0.15f,
                                       "once frozen, RMS should stop decaying (cycle 4 ~= cycle 5)");
            expectWithinAbsoluteError (cycleRms[4], cycleRms[5], cycleRms[4] * 0.15f,
                                       "once frozen, RMS should stay constant (cycle 5 ~= cycle 6), even with new input fed in while frozen");
        }

        // Band-pass feedback keeps center tones longer.
        {
            auto measureFilteredTailRms = [] (float toneHz) -> float
            {
                DelayProcessor delay;
                delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
                delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
                delay.setParamValue (DelayProcessor::leftTimeMsParamId, 50.0f);
                delay.setParamValue (DelayProcessor::feedbackParamId, 80.0f);
                delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
                delay.setParamValue (DelayProcessor::filterOnParamId, 1.0f);
                delay.setParamValue (DelayProcessor::filterFreqParamId, 2000.0f);
                delay.setParamValue (DelayProcessor::filterWidthParamId, 3.0f);
                delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
                delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);

                constexpr int cycleSamples = 2205;
                delay.prepareToPlay (sampleRate, cycleSamples);

                SineSourceProcessor sine (toneHz, 0.8f);
                sine.prepareToPlay (sampleRate, cycleSamples);
                juce::AudioBuffer<float> buffer (2, cycleSamples);
                juce::MidiBuffer midi;
                buffer.clear();
                sine.processBlock (buffer, midi);
                delay.processBlock (buffer, midi);   // burst enters

                float lastRms = 0.0f;
                for (int cycle = 0; cycle < 10; ++cycle)
                {
                    buffer.clear();
                    delay.processBlock (buffer, midi);
                    lastRms = buffer.getRMSLevel (0, 0, cycleSamples);
                }
                return lastRms;
            };

            const auto nearCenterTail = measureFilteredTailRms (2000.0f);
            const auto farFromCenterTail = measureFilteredTailRms (80.0f);
            expect (nearCenterTail > farFromCenterTail * 3.0f,
                    "a feedback-loop band-pass filter should leave far more tail energy for a tone near its "
                    "center frequency than one well away from it");
        }

        // Dry passthrough is exact; wet has no dry.
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 50.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 0.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 0.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (2, blockSize);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < blockSize; ++i)
                    buffer.setSample (ch, i, (float) std::sin (i * 0.1));

            juce::AudioBuffer<float> original;
            original.makeCopyOf (buffer);

            juce::MidiBuffer midi;
            delay.processBlock (buffer, midi);

            for (int i = 0; i < blockSize; ++i)
                expectWithinAbsoluteError (buffer.getSample (0, i), original.getSample (0, i), 1.0e-5f,
                                           "Dry/Wet = 0 should be a bit-identical passthrough");
        }
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 50.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 0.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (2, blockSize);
            buffer.clear();
            buffer.setSample (0, 0, 1.0f);
            buffer.setSample (1, 0, 1.0f);

            juce::MidiBuffer midi;
            delay.processBlock (buffer, midi);

            expectWithinAbsoluteError (buffer.getSample (0, 0), 0.0f, 1.0e-5f,
                                       "Dry/Wet = 1 should have no dry impulse energy at time 0 - its echo hasn't arrived yet");
        }

        // 1/4 at 120 BPM is 22050 samples.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);

            DelayProcessor delay;
            delay.setPlayHead (&transport);
            delay.setParamValue (DelayProcessor::syncParamId, 1.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftDivisionParamId, 3.0f);   // 1/4
            delay.setParamValue (DelayProcessor::leftNoteModParamId, 0.0f);    // Straight
            delay.setParamValue (DelayProcessor::feedbackParamId, 0.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            const auto result = renderImpulseResponse (delay, 24576, blockSize, 1.0f, 1.0f);
            expectEquals (indexOfPeak (result, 0), 22050,
                          "120 BPM, a synced 1/4 (Straight) division should resolve to exactly one beat (500ms)");
        }
    }
};

static NodeProcessorTests nodeProcessorTests;

} // namespace loom
