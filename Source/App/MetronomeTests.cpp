#include "LoomAudioEngine.h"
#include "Metronome.h"
#include "../Graph/GraphModel.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <vector>

namespace loom
{

namespace
{
    // 48 kHz at 120 BPM: exactly 24000 samples a beat.
    constexpr double sampleRate = 48000.0;
    constexpr int samplesPerBeat = 24000;

    struct Click
    {
        int onset = 0;      // the sample the click starts on
        float peak = 0.0f;  // its loudest sample
    };

    // Clicks start on a zero-crossing (sine phase 0), so the onset is the
    // sample before the first non-silent one after a silent gap.
    std::vector<Click> findClicks (const juce::AudioBuffer<float>& buffer)
    {
        std::vector<Click> clicks;
        const auto* data = buffer.getReadPointer (0);
        int silentRun = 1 << 20;
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const float v = std::abs (data[i]);
            if (v > 1.0e-6f)
            {
                if (silentRun > 1000)
                    clicks.push_back ({ juce::jmax (0, i - 1), 0.0f });
                clicks.back().peak = juce::jmax (clicks.back().peak, v);
                silentRun = 0;
            }
            else
            {
                ++silentRun;
            }
        }
        return clicks;
    }

    // Drives one Metronome against a bare TransportState the way
    // renderGraphPasses does: render the pass, then advance, then handle
    // loop and song-end boundaries. `pass` is the pass length.
    juce::AudioBuffer<float> renderThrough (Metronome& metronome, TransportState& transport, int total, int pass)
    {
        juce::AudioBuffer<float> out (2, total);
        out.clear();
        auto* const* channels = out.getArrayOfWritePointers();

        for (int offset = 0; offset < total;)
        {
            transport.applyPendingSeek();
            const int n = transport.samplesUntilBoundary (juce::jmin (pass, total - offset));
            const auto before = transport.getSamplePosition();
            metronome.renderPass (transport, before, channels, 2, offset, n);
            transport.advance (n);
            transport.handleBoundaryAfterAdvance (before);
            offset += n;
        }
        return out;
    }

    void prepareTransport (TransportState& t)
    {
        t.setSampleRate (sampleRate);
        t.setTempo (120.0);
        t.play();
    }
}

class MetronomeTests final : public juce::UnitTest
{
public:
    MetronomeTests() : juce::UnitTest ("Metronome", "Loom") {}

    void runTest() override
    {
        beginTest ("one click per beat on its exact sample, accented on the downbeat");
        {
            Metronome m;
            m.setEnabled (true);
            TransportState t;
            prepareTransport (t);
            const auto out = renderThrough (m, t, samplesPerBeat * 5 + 100, 512);
            const auto clicks = findClicks (out);

            expectEquals ((int) clicks.size(), 6, "beats 0..5 in 5 beats plus a bit");
            for (size_t i = 0; i < clicks.size(); ++i)
                expectEquals (clicks[i].onset, (int) i * samplesPerBeat, "click " + juce::String ((int) i) + " onset");

            expectWithinAbsoluteError (clicks[0].peak, Metronome::accentGain, 0.02f, "bar 1 downbeat is accented");
            expectWithinAbsoluteError (clicks[1].peak, Metronome::clickGain, 0.02f);
            expectWithinAbsoluteError (clicks[3].peak, Metronome::clickGain, 0.02f);
            expectWithinAbsoluteError (clicks[4].peak, Metronome::accentGain, 0.02f, "bar 2 downbeat is accented");
            expectEquals (out.getMagnitude (1, 0, out.getNumSamples()), out.getMagnitude (0, 0, out.getNumSamples()),
                          "both channels carry the click");
        }

        beginTest ("pass size never changes the output: no beat fires twice or goes missing at a pass edge");
        {
            const int total = samplesPerBeat * 6;
            juce::AudioBuffer<float> reference;
            for (const int pass : { 32, 100, 512, 4096, samplesPerBeat, total })
            {
                Metronome m;
                m.setEnabled (true);
                TransportState t;
                prepareTransport (t);
                auto out = renderThrough (m, t, total, pass);
                if (reference.getNumSamples() == 0)
                {
                    reference.makeCopyOf (out);
                    continue;
                }
                bool same = true;
                for (int i = 0; i < total && same; ++i)
                    same = out.getSample (0, i) == reference.getSample (0, i);
                expect (same, "pass " + juce::String (pass) + " must match the 32-sample render bit for bit");
            }
        }

        beginTest ("a meter change moves the accent with the bar line");
        {
            Metronome m;
            m.setEnabled (true);
            TransportState t;
            t.setTempoMap ({}, 4, { MeterChange { 1, 2 } });   // bar 0 is 4/4, then 2/4
            prepareTransport (t);
            const auto clicks = findClicks (renderThrough (m, t, samplesPerBeat * 8 + 100, 512));
            expectEquals ((int) clicks.size(), 9);
            const bool accents[] = { true, false, false, false, true, false, true, false, true };
            for (size_t i = 0; i < clicks.size(); ++i)
                expectWithinAbsoluteError (clicks[i].peak, accents[i] ? Metronome::accentGain : Metronome::clickGain, 0.02f,
                                           "beat " + juce::String ((int) i));
        }

        beginTest ("7/8 clicks seven eighths a bar, accented on each bar line, whatever the pass size");
        {
            for (const int pass : { 100, 512, 4096 })
            {
                Metronome m;
                m.setEnabled (true);
                TransportState t;
                t.setTempoMap ({}, 7, 8, {});
                prepareTransport (t);
                // Two 7/8 bars are 7 beats; the click after them opens bar 3.
                const auto clicks = findClicks (renderThrough (m, t, samplesPerBeat * 7 + 100, pass));
                expectEquals ((int) clicks.size(), 15, "pass " + juce::String (pass));
                for (size_t i = 0; i < clicks.size(); ++i)
                {
                    expectEquals (clicks[i].onset, (int) i * samplesPerBeat / 2, "eighth " + juce::String ((int) i));
                    expectWithinAbsoluteError (clicks[i].peak, i % 7 == 0 ? Metronome::accentGain : Metronome::clickGain, 0.02f,
                                               "eighth " + juce::String ((int) i));
                }
            }
        }

        beginTest ("the play head reports the odd meter to plugins");
        {
            TransportState t;
            t.setTempoMap ({}, 4, { MeterChange { 1, 7, 8 } });
            prepareTransport (t);
            t.requestSeekBeats (5.0);
            t.applyPendingSeek();
            const auto pos = t.getPosition();
            expect (pos.hasValue());
            const auto sig = pos->getTimeSignature();
            expect (sig.hasValue());
            expectEquals (sig->numerator, 7);
            expectEquals (sig->denominator, 8);
            expectEquals (*pos->getPpqPositionOfLastBarStart(), 4.0);
        }

        beginTest ("stopped renders no clicks, and Stop lets a sounding click ring out");
        {
            Metronome m;
            m.setEnabled (true);
            TransportState t;
            prepareTransport (t);
            t.stop();
            auto out = renderThrough (m, t, samplesPerBeat * 2, 512);
            expectEquals (out.getMagnitude (0, out.getNumSamples()), 0.0f, "nothing while stopped");

            t.play();
            juce::AudioBuffer<float> first (2, 512);
            first.clear();
            m.renderPass (t, t.getSamplePosition(), first.getArrayOfWritePointers(), 2, 0, 512);
            t.stop();
            juce::AudioBuffer<float> tail (2, 512);
            tail.clear();
            m.renderPass (t, t.getSamplePosition(), tail.getArrayOfWritePointers(), 2, 0, 512);
            expect (first.getMagnitude (0, 512) > 0.1f, "Play clicks beat 0 at once");
            expect (tail.getMagnitude (0, 512) > 0.0f, "the click keeps decaying after Stop rather than cutting off");
        }
    }
};

static MetronomeTests metronomeTests;

} // namespace loom
