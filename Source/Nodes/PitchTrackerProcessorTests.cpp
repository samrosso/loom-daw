#include "PitchTrackerProcessor.h"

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

    using Tracker = PitchTrackerProcessor;

    struct Event
    {
        int64_t at = 0;
        bool on = false;
        int note = 0;
        float velocity = 0.0f;
    };

    float gainFor (float db) { return std::pow (10.0f, db / 20.0f); }

    // A signal as a function of the absolute sample index.
    using Signal = std::function<float (int64_t)>;

    Signal sine (double hz, float db)
    {
        const float g = gainFor (db);
        return [hz, g] (int64_t n) { return g * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) n / sampleRate); };
    }

    // Band-unlimited sawtooth: strong harmonics, the classic octave-error trap.
    Signal saw (double hz, float db)
    {
        const float g = gainFor (db);
        return [hz, g] (int64_t n)
        {
            const double phase = std::fmod (hz * (double) n / sampleRate, 1.0);
            return g * (float) (2.0 * phase - 1.0);
        };
    }

    Signal silence() { return [] (int64_t) { return 0.0f; }; }

    struct Harness
    {
        Tracker tracker;
        int64_t rendered = 0;
        std::vector<Event> events;

        Harness() { tracker.prepareToPlay (sampleRate, blockSize); }

        void run (int64_t totalSamples, const Signal& signal)
        {
            juce::AudioBuffer<float> buffer (2, blockSize);
            const int64_t end = rendered + totalSamples;
            while (rendered < end)
            {
                const int n = (int) juce::jmin<int64_t> (blockSize, end - rendered);
                buffer.setSize (2, n, false, false, true);
                for (int i = 0; i < n; ++i)
                {
                    const float v = signal (rendered + i);
                    buffer.setSample (0, i, v);
                    buffer.setSample (1, i, v);
                }

                juce::MidiBuffer midi;
                tracker.processBlock (buffer, midi);
                for (const auto metadata : midi)
                {
                    const auto msg = metadata.getMessage();
                    if (msg.isNoteOn())
                        events.push_back ({ rendered + metadata.samplePosition, true, msg.getNoteNumber(), msg.getFloatVelocity() });
                    else if (msg.isNoteOff())
                        events.push_back ({ rendered + metadata.samplePosition, false, msg.getNoteNumber(), 0.0f });
                }
                rendered += n;
            }
        }

        std::vector<Event> ons() const
        {
            std::vector<Event> result;
            for (const auto& e : events)
                if (e.on)
                    result.push_back (e);
            return result;
        }
    };

    int64_t ms (double milliseconds) { return (int64_t) (milliseconds * 0.001 * sampleRate); }
}

class PitchTrackerProcessorTests final : public juce::UnitTest
{
public:
    PitchTrackerProcessorTests() : juce::UnitTest ("PitchTrackerProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("estimatePitch: sines across the range land within 10 cents (20 at the top)");
        runEstimateSineTest();

        beginTest ("a held tone emits one On at its nearest semitone, silence one matching Off");
        runSingleNoteTest();

        beginTest ("a pitch change sends Off then On at the same sample");
        runPitchChangeTest();

        beginTest ("Min Length: a blip shorter than it emits nothing, a long one commits");
        runMinLengthTest();

        beginTest ("Range: no note outside Range Low..High is ever emitted");
        runRangeTest();

    }

private:
    void runEstimateSineTest()
    {
        constexpr double rate = 12000.0;
        const int minLag = (int) std::floor (rate / Tracker::noteToHz (Tracker::maxNote + 0.5));
        const int maxLag = (int) std::ceil (rate / Tracker::noteToHz (Tracker::minNote - 0.5));
        std::vector<float> x ((size_t) (2 * maxLag));
        std::vector<float> scratch ((size_t) (2 * (maxLag + 1)));

        for (const double note : { 30.0, 45.0, 57.0, 69.0, 81.5, 93.0 })
        {
            const double hz = Tracker::noteToHz (note);
            for (size_t i = 0; i < x.size(); ++i)
                x[i] = (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) i / rate);

            const auto e = Tracker::estimatePitch (x.data(), minLag, maxLag, rate, scratch.data());
            expectWithinAbsoluteError ((double) e.note, note, note > 90.0 ? 0.2 : 0.1, "note " + juce::String (note));
            expect (e.confidence > 0.9f);
        }
    }

    void runSingleNoteTest()
    {
        Harness h;
        h.run (ms (500), sine (440.0, -12.0f));
        h.run (ms (300), silence());

        expectEquals ((int) h.events.size(), 2);
        if (h.events.size() == 2)
        {
            expect (h.events[0].on);
            expectEquals (h.events[0].note, 69);
            expect (! h.events[1].on);
            expectEquals (h.events[1].note, 69);
            // Analysis window plus Min Length: well under 100 ms.
            expect (h.events[0].at < ms (100), "onset latency " + juce::String (h.events[0].at));
            expect (h.events[1].at > ms (500));
        }
    }

    void runPitchChangeTest()
    {
        Harness h;
        h.run (ms (400), sine (Tracker::noteToHz (57.0), -12.0f));
        h.run (ms (400), saw (Tracker::noteToHz (60.0), -12.0f));

        std::vector<Event> notes = h.events;
        expectEquals ((int) notes.size(), 3);
        if (notes.size() == 3)
        {
            expect (notes[0].on && notes[0].note == 57);
            expect (! notes[1].on && notes[1].note == 57);
            expect (notes[2].on && notes[2].note == 60);
            expectEquals (notes[1].at, notes[2].at, "Off and On share a sample");
        }
    }

    void runMinLengthTest()
    {
        Harness h;
        h.tracker.setParamValue (Tracker::minLengthParamId, 150.0f);
        h.run (ms (80), sine (440.0, -12.0f));
        h.run (ms (300), silence());
        expect (h.events.empty(), "an 80 ms blip under a 150 ms Min Length");

        h.run (ms (400), sine (440.0, -12.0f));
        expectEquals ((int) h.ons().size(), 1);
    }

    void runRangeTest()
    {
        Harness h;
        h.tracker.setParamValue (Tracker::rangeLowParamId, 40.0f);
        h.tracker.setParamValue (Tracker::rangeHighParamId, 60.0f);
        h.run (ms (400), sine (Tracker::noteToHz (72.0), -12.0f));
        h.run (ms (400), sine (Tracker::noteToHz (30.0), -12.0f));
        h.run (ms (400), sine (Tracker::noteToHz (50.0), -12.0f));

        for (const auto& e : h.ons())
            expect (e.note >= 40 && e.note <= 60, "note " + juce::String (e.note));
        bool sawInRange = false;
        for (const auto& e : h.ons())
            sawInRange = sawInRange || e.note == 50;
        expect (sawInRange);
    }

};

static PitchTrackerProcessorTests pitchTrackerProcessorTests;

} // namespace loom
