#include "DrumKitProcessor.h"
#include "DrumKitLayout.h"
#include "NodeKindTraits.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace loom
{

namespace
{
    using DK = DrumKitProcessor;

    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 256;

    std::shared_ptr<const juce::AudioBuffer<float>> constantSample (float level, int length)
    {
        auto buffer = std::make_shared<juce::AudioBuffer<float>> (1, length);
        for (int i = 0; i < length; ++i)
            buffer->setSample (0, i, level);
        return buffer;
    }

    struct TimedMessage
    {
        int samplePosition;
        juce::MidiMessage message;
    };

    // Every channel of the render, as one flat run per channel.
    using Render = std::vector<std::vector<float>>;

    Render render (DK& kit, int totalSamples, const std::vector<TimedMessage>& events = {})
    {
        Render out ((size_t) DK::numOutputChannels);
        juce::AudioBuffer<float> buffer (DK::numOutputChannels, blockSize);

        for (int blockStart = 0; blockStart < totalSamples; blockStart += blockSize)
        {
            const int n = juce::jmin (blockSize, totalSamples - blockStart);
            juce::MidiBuffer midi;
            for (const auto& e : events)
                if (e.samplePosition >= blockStart && e.samplePosition < blockStart + n)
                    midi.addEvent (e.message, e.samplePosition - blockStart);

            buffer.setSize (DK::numOutputChannels, n, false, false, true);
            kit.processBlock (buffer, midi);

            for (int c = 0; c < DK::numOutputChannels; ++c)
                for (int i = 0; i < n; ++i)
                    out[(size_t) c].push_back (buffer.getSample (c, i));
        }
        return out;
    }

    float peak (const std::vector<float>& x, int from = 0, int to = -1)
    {
        if (to < 0)
            to = (int) x.size();
        float m = 0.0f;
        for (int i = juce::jmax (0, from); i < juce::jmin (to, (int) x.size()); ++i)
            m = juce::jmax (m, std::abs (x[(size_t) i]));
        return m;
    }

    float maxStep (const std::vector<float>& x, int from = 1, int to = -1)
    {
        if (to < 0)
            to = (int) x.size();
        float m = 0.0f;
        for (int i = juce::jmax (1, from); i < juce::jmin (to, (int) x.size()); ++i)
            m = juce::jmax (m, std::abs (x[(size_t) i] - x[(size_t) i - 1]));
        return m;
    }

    int ms (double milliseconds) { return (int) std::round (milliseconds * sampleRate / 1000.0); }

    juce::MidiMessage on (int pad, juce::uint8 velocity = 127) { return juce::MidiMessage::noteOn (1, DK::firstNote + pad, velocity); }
    juce::MidiMessage off (int pad) { return juce::MidiMessage::noteOff (1, DK::firstNote + pad); }

    void setPad (DK& kit, int pad, uint32_t local, float value) { kit.setParamValue (DK::paramId (pad, local), value); }

    // Prepared, every gain ramp settled.
    void prepare (DK& kit)
    {
        kit.prepareToPlay (sampleRate, blockSize);
        render (kit, blockSize * 8);
    }
}

class DrumKitProcessorTests final : public juce::UnitTest
{
public:
    DrumKitProcessorTests() : juce::UnitTest ("DrumKitProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("note 36 + i plays pad i only; 35 and 52 play nothing");
        runNoteMapTest();

        beginTest ("a pad on Mix writes channels 0/1 only; on Port, 2 + 2i and 3 + 2i only");
        runOutputRoutingTest();

        beginTest ("choke silences the group within 5 ms of the note-on; other groups ring on");
        runChokeTest();

        beginTest ("retriggering a pad fades the old voice without a jump");
        runRetriggerTest();

        beginTest ("40 rapid hits: no NaN, no click, 32 voices at most");
        runPoolExhaustionTest();

        beginTest ("Trigger mode ignores note-off; Gate mode releases on it");
        runModeTest();

    }

private:
    void runNoteMapTest()
    {
        DK kit;
        for (int pad = 0; pad < DK::numPads; ++pad)
            kit.setPadSample (pad, constantSample (0.1f * (float) (pad % 8 + 1), 4410), sampleRate);
        prepare (kit);

        for (int pad = 0; pad < DK::numPads; ++pad)
        {
            const auto before = kit.getPadTriggerCount (pad);
            const auto out = render (kit, 512, { { 0, on (pad) } });
            expectEquals ((int) (kit.getPadTriggerCount (pad) - before), 1, "pad " + juce::String (pad) + " fired once");
            expectWithinAbsoluteError (out[0][100], 0.1f * (float) (pad % 8 + 1), 1.0e-4f);
            render (kit, ms (10), { { 0, juce::MidiMessage::allSoundOff (1) } });
        }

        DK silent;
        for (int pad = 0; pad < DK::numPads; ++pad)
            silent.setPadSample (pad, constantSample (0.5f, 4410), sampleRate);
        prepare (silent);
        const auto out = render (silent, 512, { { 0, juce::MidiMessage::noteOn (1, 35, (juce::uint8) 127) },
                                               { 0, juce::MidiMessage::noteOn (1, 52, (juce::uint8) 127) } });
        expectEquals (peak (out[0]), 0.0f, "notes 35 and 52 are outside the kit");
    }

    void runOutputRoutingTest()
    {
        DK kit;
        kit.setPadSample (3, constantSample (0.5f, 44100), sampleRate);
        prepare (kit);

        auto out = render (kit, 1024, { { 0, on (3) } });
        expect (peak (out[0]) > 0.4f && peak (out[1]) > 0.4f, "Mix writes the main pair");
        for (int c = 2; c < DK::numOutputChannels; ++c)
            expectEquals (peak (out[(size_t) c]), 0.0f, "Mix leaves channel " + juce::String (c) + " silent");

        render (kit, ms (10), { { 0, juce::MidiMessage::allSoundOff (1) } });
        setPad (kit, 3, DK::outputLocal, 1.0f);
        out = render (kit, 1024, { { 0, on (3) } });
        const int left = 2 + 2 * 3;
        expect (peak (out[(size_t) left]) > 0.4f && peak (out[(size_t) left + 1]) > 0.4f, "Port writes its own pair");
        for (int c = 0; c < DK::numOutputChannels; ++c)
            if (c != left && c != left + 1)
                expectEquals (peak (out[(size_t) c]), 0.0f, "Port leaves channel " + juce::String (c) + " silent");
    }

    void runChokeTest()
    {
        DK kit;
        for (int pad : { 0, 1, 2 })
            kit.setPadSample (pad, constantSample (0.5f, 44100), sampleRate);
        // Each pad on its own port, so each voice can be read alone.
        for (int pad : { 0, 1, 2 })
            setPad (kit, pad, DK::outputLocal, 1.0f);
        setPad (kit, 0, DK::chokeLocal, 1.0f);   // open hat
        setPad (kit, 1, DK::chokeLocal, 1.0f);   // closed hat
        setPad (kit, 2, DK::chokeLocal, 2.0f);   // other group
        prepare (kit);

        const int chokeAt = 3000;
        const auto out = render (kit, 8000, { { 0, on (0) }, { 0, on (2) }, { chokeAt, on (1) } });
        const auto& pad0 = out[2];
        const auto& pad2 = out[6];

        expect (pad0[(size_t) chokeAt - 1] > 0.4f, "the choked voice still sounds right before the note-on");
        expectEquals (peak (pad0, chokeAt + ms (5) + 1), 0.0f, "silent 5 ms after the choking note-on");
        expect (maxStep (pad0, chokeAt - 2, chokeAt + ms (6)) < 0.01f, "the choke fades rather than cuts");
        expect (pad2[(size_t) chokeAt + ms (20)] > 0.4f, "group 2 rings on");
        expect (out[4][(size_t) chokeAt + 100] > 0.4f, "the choking pad itself plays");
    }

    void runRetriggerTest()
    {
        DK kit;
        kit.setPadSample (0, constantSample (0.5f, 44100), sampleRate);
        setPad (kit, 0, DK::attackLocal, 5.0f);
        prepare (kit);

        const auto out = render (kit, 6000, { { 0, on (0) }, { 2000, on (0) }, { 2500, on (0) } });
        expect (maxStep (out[0], ms (6), 6000) < 0.02f, "no jump at either retrigger");
        expect (out[0][5000] > 0.4f, "the retriggered pad still plays");
    }

    void runPoolExhaustionTest()
    {
        DK kit;
        for (int pad = 0; pad < DK::numPads; ++pad)
            kit.setPadSample (pad, constantSample (0.02f, 44100), sampleRate);
        for (int pad = 0; pad < DK::numPads; ++pad)
            setPad (kit, pad, DK::attackLocal, 5.0f);
        prepare (kit);

        std::vector<TimedMessage> events;
        for (int hit = 0; hit < 40; ++hit)
            events.push_back ({ hit * 4, on (hit % DK::numPads) });

        int maxVoices = 0;
        Render all ((size_t) DK::numOutputChannels);
        juce::AudioBuffer<float> buffer (DK::numOutputChannels, 32);
        for (int start = 0; start < 4000; start += 32)
        {
            juce::MidiBuffer midi;
            for (const auto& e : events)
                if (e.samplePosition >= start && e.samplePosition < start + 32)
                    midi.addEvent (e.message, e.samplePosition - start);
            kit.processBlock (buffer, midi);
            maxVoices = juce::jmax (maxVoices, kit.getActiveVoiceCount());
            for (int i = 0; i < 32; ++i)
                all[0].push_back (buffer.getSample (0, i));
        }

        bool finite = true;
        for (auto v : all[0])
            finite = finite && std::isfinite (v);

        expect (finite, "no NaN or inf");
        expect (maxVoices <= DK::numVoices, "never more than the pool");
        expect (maxStep (all[0]) < 0.05f, "no click above threshold");
    }

    void runModeTest()
    {
        DK kit;
        kit.setPadSample (0, constantSample (0.5f, 44100), sampleRate);
        kit.setPadSample (1, constantSample (0.5f, 44100), sampleRate);
        setPad (kit, 1, DK::modeLocal, 1.0f);   // Gate
        setPad (kit, 1, DK::releaseLocal, 10.0f);
        setPad (kit, 1, DK::outputLocal, 1.0f);
        prepare (kit);

        const auto out = render (kit, 8000, { { 0, on (0) }, { 0, on (1) }, { 1000, off (0) }, { 1000, off (1) } });
        expect (out[0][5000] > 0.4f, "Trigger mode rings past its note-off");
        expectEquals (peak (out[4], 1000 + ms (11)), 0.0f, "Gate mode is silent after its Release");
        expect (out[4][999] > 0.4f, "Gate mode sounded while held");
    }

};

static DrumKitProcessorTests drumKitProcessorTests;

} // namespace loom
