#include "GranularProcessor.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <functional>
#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    using G = GranularProcessor;

    juce::AudioBuffer<float> sineSample (double hz, double seconds)
    {
        const int n = (int) (seconds * sampleRate);
        juce::AudioBuffer<float> buffer (1, n);
        for (int i = 0; i < n; ++i)
            buffer.setSample (0, i, (float) std::sin (2.0 * juce::MathConstants<double>::pi * hz * i / sampleRate));
        return buffer;
    }

    // 0 at the start, 1 at the end: lets a test read back where a grain is.
    juce::AudioBuffer<float> rampSample (double seconds)
    {
        const int n = (int) (seconds * sampleRate);
        juce::AudioBuffer<float> buffer (1, n);
        for (int i = 0; i < n; ++i)
            buffer.setSample (0, i, (float) i / (float) (n - 1));
        return buffer;
    }

    struct Input
    {
        int64_t at = 0;
        juce::MidiMessage message;
    };

    // Drives one processor block by block, recording the left output and
    // optionally feeding a live input signal.
    struct Harness
    {
        G granular;
        int64_t rendered = 0;
        std::vector<float> left, right;
        std::function<float (int64_t)> liveInput;

        Harness()
        {
            granular.prepareToPlay (sampleRate, blockSize);
            // 0 dB, flat envelope, centred: a test sees the grains themselves.
            granular.setParamValue (G::gainParamId, 0.0f);
            granular.setParamValue (G::attackParamId, 0.0f);
            granular.setParamValue (G::sustainParamId, 1.0f);
            granular.setParamValue (G::panSpreadParamId, 0.0f);
            granular.setParamValue (G::sprayParamId, 0.0f);
        }

        bool settled = false;

        // Lets every smoothed param reach the value a test set, with no
        // voice sounding and nothing recorded. Call it before switching
        // Drone on; run() calls it once by itself otherwise.
        void settle()
        {
            settled = true;
            juce::AudioBuffer<float> buffer (2, blockSize);
            for (int b = 0; b < 4; ++b)
            {
                buffer.clear();
                juce::MidiBuffer midi;
                granular.processBlock (buffer, midi);
            }
        }

        void run (int64_t totalSamples, const std::vector<Input>& inputs = {})
        {
            if (! settled)
                settle();

            juce::AudioBuffer<float> buffer (2, blockSize);
            const int64_t end = rendered + totalSamples;
            while (rendered < end)
            {
                const int n = (int) juce::jmin<int64_t> (blockSize, end - rendered);
                buffer.setSize (2, n, false, false, true);
                buffer.clear();
                if (liveInput)
                    for (int i = 0; i < n; ++i)
                        buffer.setSample (0, i, liveInput (rendered + i)), buffer.setSample (1, i, liveInput (rendered + i));

                juce::MidiBuffer midi;
                for (const auto& in : inputs)
                    if (in.at >= rendered && in.at < rendered + n)
                        midi.addEvent (in.message, (int) (in.at - rendered));

                granular.processBlock (buffer, midi);
                for (int i = 0; i < n; ++i)
                {
                    left.push_back (buffer.getSample (0, i));
                    right.push_back (buffer.getSample (1, i));
                }
                rendered += n;
            }
        }

        float peak (int64_t from, int64_t to) const
        {
            float p = 0.0f;
            for (auto i = from; i < to && i < (int64_t) left.size(); ++i)
                p = juce::jmax (p, std::abs (left[(size_t) i]), std::abs (right[(size_t) i]));
            return p;
        }

        int zeroCrossings (int64_t from, int64_t to) const
        {
            int count = 0;
            for (auto i = juce::jmax<int64_t> (1, from); i < to; ++i)
                if ((left[(size_t) i - 1] < 0.0f) != (left[(size_t) i] < 0.0f) && left[(size_t) i] != 0.0f && left[(size_t) i - 1] != 0.0f)
                    ++count;
            return count;
        }
    };

    Input noteOn (int64_t at, int note, float velocity = 1.0f) { return { at, juce::MidiMessage::noteOn (1, note, velocity) }; }
    Input noteOff (int64_t at, int note) { return { at, juce::MidiMessage::noteOff (1, note) }; }
}

class GranularProcessorTests final : public juce::UnitTest
{
public:
    GranularProcessorTests() : juce::UnitTest ("GranularProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("a note plays grains, release fades them to silence");
        {
            Harness h;
            h.granular.setSample (sineSample (440.0, 2.0), sampleRate);
            h.granular.setParamValue (G::releaseParamId, 100.0f);
            h.run (24000, { noteOn (0, 60), noteOff (12000, 60) });
            expectGreaterThan (h.peak (0, 12000), 0.1f, "sounds while held");
            h.run (12000);
            expectEquals (h.peak (24000 + 6000, h.rendered), 0.0f, "silent after a 100 ms release");
        }

        beginTest ("the note speaks on its own sample");
        {
            Harness h;
            h.granular.setSample (rampSample (1.0), sampleRate);
            h.granular.setParamValue (G::positionParamId, 0.5f);
            h.run (2000, { noteOn (1000, 60) });
            expectEquals (h.peak (0, 1000), 0.0f, "nothing before the note");
            expectGreaterThan (h.peak (1000, 1200), 0.0f, "grain starts at the note");
        }

        beginTest ("Drone plays with no MIDI, and stops when switched off");
        {
            Harness h;
            h.granular.setSample (sineSample (440.0, 1.0), sampleRate);
            h.granular.setParamValue (G::releaseParamId, 50.0f);
            h.settle();
            h.granular.setParamValue (G::droneParamId, 1.0f);
            h.run (12000);
            expectGreaterThan (h.peak (0, 12000), 0.1f);
            h.granular.setParamValue (G::droneParamId, 0.0f);
            h.run (12000);
            expectEquals (h.peak (12000 + 4800, h.rendered), 0.0f, "silent after the drone's release");
        }

        beginTest ("Live mode granulates the input");
        {
            Harness h;
            h.granular.setParamValue (G::sourceParamId, 1.0f);
            h.granular.setParamValue (G::positionParamId, 0.0f);
            h.liveInput = [] (int64_t t) { return (float) std::sin (2.0 * juce::MathConstants<double>::pi * 300.0 * t / sampleRate); };
            h.settle();
            h.granular.setParamValue (G::droneParamId, 1.0f);
            h.run (24000);
            expectGreaterThan (h.peak (12000, 24000), 0.1f);
        }

        beginTest ("a MIDI note shifts pitch from the root");
        {
            const auto crossings = [] (int note)
            {
                Harness h;
                h.granular.setSample (sineSample (500.0, 2.0), sampleRate);
                h.granular.setParamValue (G::positionParamId, 0.1f);
                h.granular.setParamValue (G::densityParamId, 5.0f);
                h.granular.setParamValue (G::grainSizeParamId, 150.0f);
                h.run ((int64_t) sampleRate, { noteOn (0, note) });
                return h.zeroCrossings (0, h.rendered);
            };

            const double ratio = (double) crossings (G::rootNote - 12) / (double) juce::jmax (1, crossings (G::rootNote));
            expectWithinAbsoluteError (ratio, 0.5, 0.05);
        }

        beginTest ("Live mode, extreme pitch and size: finite, bounded output");
        {
            Harness h;
            h.granular.setParamValue (G::sourceParamId, 1.0f);
            h.granular.setParamValue (G::pitchParamId, G::maxPitch);
            h.granular.setParamValue (G::pitchSpreadParamId, G::maxPitchSpread);
            h.granular.setParamValue (G::grainSizeParamId, G::maxGrainSizeMs);
            h.granular.setParamValue (G::densityParamId, G::maxDensity);
            h.granular.setParamValue (G::positionParamId, 1.0f);
            h.granular.setParamValue (G::reverseParamId, 0.5f);
            h.liveInput = [] (int64_t t) { return (float) std::sin (t * 0.01); };
            h.settle();
            h.granular.setParamValue (G::droneParamId, 1.0f);
            for (int note = 40; note < 48; ++note)
                h.run (blockSize, { noteOn (h.rendered, note) });
            h.run ((int64_t) sampleRate);

            bool finite = true;
            for (const auto v : h.left)
                finite = finite && std::isfinite (v);
            expect (finite);
            expectLessThan (h.peak (0, h.rendered), 20.0f);
        }

        beginTest ("loading a new sample mid-note is safe");
        {
            Harness h;
            h.granular.setSample (sineSample (440.0, 2.0), sampleRate);
            h.granular.setParamValue (G::positionParamId, 0.9f);
            h.run (4800, { noteOn (0, 60) });
            h.granular.setSample (sineSample (440.0, 0.05), sampleRate);
            h.run (9600);
            expectGreaterThan (h.peak (4800 + 2400, h.rendered), 0.0f, "keeps playing from the new sample");
        }

        beginTest ("stealing a voice does not click");
        {
            Harness h;
            h.granular.setSample (sineSample (100.0, 2.0), sampleRate);
            // One grain at a time per voice keeps each voice at most 1.0, so
            // a hard cut would step far past the bound below.
            h.granular.setParamValue (G::densityParamId, 10.0f);
            std::vector<Input> notes;
            for (int i = 0; i <= G::numVoices; ++i)
                notes.push_back (noteOn (i * 2400, 50 + i));
            h.run (48000, notes);

            float maxStep = 0.0f;
            for (size_t i = 1; i < h.left.size(); ++i)
                maxStep = juce::jmax (maxStep, std::abs (h.left[i] - h.left[i - 1]));
            expectLessThan (maxStep, 0.2f);
        }
    }
};

static GranularProcessorTests granularProcessorTests;

} // namespace loom
