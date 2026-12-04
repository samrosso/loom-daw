#include "MeterProcessor.h"
#include "../Graph/TransportState.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace loom
{

/**
    Focused, isolated tests for MeterProcessor's own analysis (peak/RMS/true
    peak/clip count/View param), driven directly rather than through a full
    GraphModel graph — GraphModelTests.cpp's runMeterNodePassthroughTest
    already covers the live-graph wiring half (NodeKindTraits::createProcessor now
    returning a MeterProcessor, audio actually reaching it). This file only
    needs to prove the processor's own atomics behave correctly given a
    buffer, which needs no graph at all — same split LevelTapProcessorTests.cpp
    already establishes for its own tap.
*/
class MeterProcessorTests final : public juce::UnitTest
{
public:
    MeterProcessorTests() : juce::UnitTest ("MeterProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("Audio in equals audio out, bit for bit - a spy, never a transform");
        runPassthroughBitExactTest();

        beginTest ("Tracks per-channel peak independently, instant attack, same ballistics as LevelTapProcessor");
        runPerChannelPeakTest();

        beginTest ("Tracks per-channel RMS independently via a ~300ms EMA");
        runPerChannelRmsTest();

        beginTest ("Loudness and correlation/width advance regardless of the active view; Scope/Stereo only "
                   "advance on their own view");
        runPhase4ViewGatingTest();

        beginTest ("Turning ScopeSync off restores the ScopeWindow knob's length");
        runScopeWindowAfterSyncOffTest();

        beginTest ("A block holding NaN/Inf is skipped, so no reading stays NaN afterwards");
        runNonFiniteBlockTest();

        beginTest ("True-peak max latches the loudest block; a reset request clears it with integrated loudness");
        runTruePeakMaxAndResetTest();

        beginTest ("Reset On Play resets on the stop-to-play edge only, and only while on");
        runResetOnPlayTest();

        beginTest ("Ballistics are real: VU reads a sine's RMS, PPM under-reads a 2 ms burst, Digital is the peak");
        runBallisticsTest();

        beginTest ("Mid/Side meters Mid and Side, counts clips on L/R, and feeds a Side spectrum");
        runMidSideTest();
    }

    // `blocks` 512-sample blocks: left = a 1kHz sine at `amplitude`, right =
    // the same sine times `rightGain`.
    static void feedStereoTone (MeterProcessor& meter, float amplitude, float rightGain, int blocks)
    {
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> tone (2, 512);
        double phase = 0.0;
        const double delta = 2.0 * juce::MathConstants<double>::pi * 1000.0 / 48000.0;
        for (int block = 0; block < blocks; ++block)
        {
            for (int n = 0; n < tone.getNumSamples(); ++n)
            {
                const float s = amplitude * (float) std::sin (phase);
                tone.setSample (0, n, s);
                tone.setSample (1, n, s * rightGain);
                phase += delta;
            }
            meter.processBlock (tone, midi);
        }
    }

    void runBallisticsTest()
    {
        {
            MeterProcessor meter;
            meter.prepareToPlay (48000.0, 512);
            meter.setParamValue (kMeterBallisticsParamId, 1.0f);   // VU
            feedTone (meter, 0.5f, 100);
            expectWithinAbsoluteError (meter.getLevelLeft(), 0.5f / std::sqrt (2.0f), 0.01f,
                                       "VU settles on a steady sine's RMS");
        }
        {
            MeterProcessor meter;
            meter.prepareToPlay (48000.0, 512);
            meter.setParamValue (kMeterBallisticsParamId, 2.0f);   // PPM
            feedTone (meter, 0.5f, 100);
            expectWithinAbsoluteError (meter.getLevelLeft(), 0.5f, 0.03f, "PPM settles near a steady sine's peak");
        }
        // A 2 ms full-scale burst, then silence, in one block.
        const auto burstLevel = [] (int mode)
        {
            MeterProcessor meter;
            meter.prepareToPlay (48000.0, 512);
            meter.setParamValue (kMeterBallisticsParamId, (float) mode);
            juce::MidiBuffer midi;
            juce::AudioBuffer<float> block (2, 512);
            block.clear();
            for (int n = 0; n < 96; ++n)
            {
                block.setSample (0, n, 1.0f);
                block.setSample (1, n, 1.0f);
            }
            meter.processBlock (block, midi);
            return meter.getLevelLeft();
        };
        expectWithinAbsoluteError (burstLevel (0), 1.0f, 0.001f, "Digital shows the burst's peak");
        const auto ppm = burstLevel (2);
        expect (ppm < 0.95f && ppm > 0.3f, "PPM under-reads a burst shorter than its 5 ms integration, got " + juce::String (ppm));
    }

    void runMidSideTest()
    {
        {
            MeterProcessor meter;
            meter.prepareToPlay (48000.0, 512);
            meter.setParamValue (kMeterChannelModeParamId, 1.0f);
            feedStereoTone (meter, 0.5f, 1.0f, 8);   // mono: all Mid, no Side
            expectWithinAbsoluteError (meter.getPeakLeft(), 0.5f, 0.01f, "Mid of identical channels is the signal");
            expectWithinAbsoluteError (meter.getPeakRight(), 0.0f, 0.001f, "Side of identical channels is silent");
        }
        {
            MeterProcessor meter;
            meter.prepareToPlay (48000.0, 512);
            meter.setParamValue (kMeterChannelModeParamId, 1.0f);
            feedStereoTone (meter, 1.0f, -1.0f, 1);   // full scale, inverted: Mid 0, Side full
            expectWithinAbsoluteError (meter.getPeakLeft(), 0.0f, 0.001f, "Mid of inverted channels is silent");
            expect (meter.getClipCount() > 0, "clips are counted on L/R even when Mid is silent");
        }
        {
            MeterProcessor meter;
            meter.prepareToPlay (48000.0, 512);
            meter.setParamValue (kMeterViewParamId, (float) MeterProcessor::View::Spectrum);
            meter.setParamValue (kMeterChannelModeParamId, 1.0f);
            feedStereoTone (meter, 0.5f, -1.0f, 16);   // all Side
            std::vector<float> mid (kMeterSpectrumBandCount), side (kMeterSpectrumBandCount);
            meter.copySpectrumBands (mid.data());
            meter.copySpectrumBandsSide (side.data());
            const auto midPeak = *std::max_element (mid.begin(), mid.end());
            const auto sidePeak = *std::max_element (side.begin(), side.end());
            expect (sidePeak > 0.5f && sidePeak > midPeak + 0.3f, "the Side spectrum carries an all-Side signal");
        }
    }

    // `blocks` 512-sample blocks of a 1kHz stereo sine at `amplitude`.
    static void feedTone (MeterProcessor& meter, float amplitude, int blocks)
    {
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> tone (2, 512);
        double phase = 0.0;
        const double delta = 2.0 * juce::MathConstants<double>::pi * 1000.0 / 48000.0;
        for (int block = 0; block < blocks; ++block)
        {
            for (int n = 0; n < tone.getNumSamples(); ++n)
            {
                const float s = amplitude * (float) std::sin (phase);
                tone.setSample (0, n, s);
                tone.setSample (1, n, s);
                phase += delta;
            }
            meter.processBlock (tone, midi);
        }
    }

    void runTruePeakMaxAndResetTest()
    {
        MeterProcessor meter;
        meter.prepareToPlay (48000.0, 512);
        expectEquals (meter.getTruePeakMax(), 0.0f, "starts at silence");

        feedTone (meter, 0.5f, 190);   // ~2s, enough for integrated loudness
        const auto loudMax = meter.getTruePeakMax();
        expectWithinAbsoluteError (loudMax, 0.5f, 0.02f, "latches the tone's true peak");
        expect (meter.getIntegratedLufs() > -60.0f, "integrated loudness has a reading");

        feedTone (meter, 0.1f, 40);
        expect (meter.getTruePeakMax() >= loudMax, "a quieter stretch never lowers the max");

        meter.requestLoudnessReset();
        feedTone (meter, 0.1f, 1);
        expectWithinAbsoluteError (meter.getTruePeakMax(), 0.1f, 0.02f, "after a reset the max restarts from the next block");
        expectEquals (meter.getIntegratedLufs(), -100.0f, "a reset clears integrated loudness");
        expectEquals (meter.getLoudnessRange(), 0.0f, "a reset clears LRA");
    }

    void runResetOnPlayTest()
    {
        TransportState transport;
        transport.setSampleRate (48000.0);
        transport.setTempo (120.0);
        transport.stop();

        MeterProcessor meter;
        meter.setPlayHead (&transport);
        meter.prepareToPlay (48000.0, 512);

        // Off: a stop-to-play edge resets nothing.
        feedTone (meter, 0.5f, 4);
        transport.play();
        feedTone (meter, 0.1f, 4);
        expectWithinAbsoluteError (meter.getTruePeakMax(), 0.5f, 0.02f, "Reset On Play off keeps the max across play");

        meter.setParamValue (kMeterResetOnPlayParamId, 1.0f);
        // Still playing (a loop wrap or a seek looks the same): no reset.
        feedTone (meter, 0.1f, 4);
        expectWithinAbsoluteError (meter.getTruePeakMax(), 0.5f, 0.02f, "no reset while the transport keeps playing");

        transport.stop();
        feedTone (meter, 0.5f, 4);
        // Stopped, the source goes quiet: a silent block also clears the
        // true-peak oversampler, whose filter would otherwise carry the loud
        // tone's last samples into the first block after Play.
        feedTone (meter, 0.0f, 2);
        transport.play();
        feedTone (meter, 0.1f, 4);
        expectWithinAbsoluteError (meter.getTruePeakMax(), 0.1f, 0.02f, "stop then play resets the max");
    }

    void runNonFiniteBlockTest()
    {
        MeterProcessor meter;
        meter.prepareToPlay (48000.0, 512);
        juce::MidiBuffer midi;

        juce::AudioBuffer<float> bad (2, 512);
        bad.clear();
        bad.setSample (0, 10, std::numeric_limits<float>::quiet_NaN());
        bad.setSample (1, 20, std::numeric_limits<float>::infinity());
        meter.processBlock (bad, midi);

        // Two seconds of a steady tone: enough for momentary loudness.
        juce::AudioBuffer<float> tone (2, 512);
        double phase = 0.0;
        const double delta = 2.0 * juce::MathConstants<double>::pi * 1000.0 / 48000.0;
        for (int block = 0; block < 190; ++block)
        {
            for (int n = 0; n < tone.getNumSamples(); ++n)
            {
                const float s = 0.5f * (float) std::sin (phase);
                tone.setSample (0, n, s);
                tone.setSample (1, n, s);
                phase += delta;
            }
            meter.processBlock (tone, midi);
        }

        for (const auto v : { meter.getPeakLeft(), meter.getPeakRight(), meter.getRmsLeft(), meter.getRmsRight(),
                              meter.getTruePeakLeft(), meter.getTruePeakRight(), meter.getMomentaryLufs(),
                              meter.getShortTermLufs(), meter.getCorrelation(), meter.getWidth() })
            expect (std::isfinite (v), "every reading stays finite after a NaN/Inf block");
        expect (meter.getMomentaryLufs() > -20.0f, "loudness reads the tone, not a stuck value");
    }

    void runScopeWindowAfterSyncOffTest()
    {
        MeterProcessor meter;
        meter.prepareToPlay (48000.0, 512);
        juce::MidiBuffer midi;

        meter.setParamValue (kMeterViewParamId, (float) MeterProcessor::View::Scope);
        meter.setParamValue (kMeterScopeWindowParamId, 30.0f);
        meter.setParamValue (kMeterScopeSyncParamId, 1.0f);

        // One synced block: the capture's window becomes 1/4 at the 120 bpm
        // fallback (500 ms). Silence, so no capture starts at that length.
        juce::AudioBuffer<float> silence (2, 512);
        silence.clear();
        meter.processBlock (silence, midi);

        // Sync off: the 30 ms knob must own the window again, so about
        // 64 ms of tone completes a capture. Still at 500 ms, none would.
        meter.setParamValue (kMeterScopeSyncParamId, 0.0f);
        juce::AudioBuffer<float> tone (2, 512);
        double phase = 0.0;
        const double delta = 2.0 * juce::MathConstants<double>::pi * 200.0 / 48000.0;
        for (int i = 0; i < 6; ++i)
        {
            for (int n = 0; n < tone.getNumSamples(); ++n)
            {
                const float s = 0.6f * (float) std::sin (phase);
                tone.setSample (0, n, s);
                tone.setSample (1, n, s);
                phase += delta;
            }
            meter.processBlock (tone, midi);
        }

        std::vector<float> mins (kMeterScopeFrameCount, 0.0f), maxs (kMeterScopeFrameCount, 0.0f);
        meter.copyScopeFrame (mins.data(), maxs.data());
        expect (std::any_of (maxs.begin(), maxs.end(), [] (float v) { return v != 0.0f; }),
                "a 30 ms capture should have completed once Sync was turned off");
    }

private:
    void runPassthroughBitExactTest()
    {
        MeterProcessor meter;
        meter.prepareToPlay (44100.0, 512);

        juce::AudioBuffer<float> buffer (2, 512);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, 0.31f * ((i % 7) - 3));
            buffer.setSample (1, i, -0.42f * ((i % 5) - 2));
        }
        juce::AudioBuffer<float> reference;
        reference.makeCopyOf (buffer);

        juce::MidiBuffer midi;
        meter.processBlock (buffer, midi);

        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < buffer.getNumSamples(); ++i)
                expectEquals (buffer.getSample (ch, i), reference.getSample (ch, i),
                              "MeterProcessor must never alter the signal it observes");
    }

    void runPerChannelPeakTest()
    {
        MeterProcessor meter;
        meter.prepareToPlay (44100.0, 512);

        constexpr float leftValue = 0.3f;
        constexpr float rightValue = 0.9f;
        juce::AudioBuffer<float> buffer (2, 512);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, leftValue);
            buffer.setSample (1, i, rightValue);
        }
        juce::MidiBuffer midi;
        meter.processBlock (buffer, midi);

        expectWithinAbsoluteError (meter.getPeakLeft(), leftValue, 0.001f,
                                   "left channel's own peak should read its true instantaneous value on the "
                                   "very first block (instant attack)");
        expectWithinAbsoluteError (meter.getPeakRight(), rightValue, 0.001f,
                                   "right channel's own peak should read independently of the left channel's");
    }

    void runPerChannelRmsTest()
    {
        MeterProcessor meter;
        meter.prepareToPlay (44100.0, 512);

        constexpr float leftValue = 0.2f;
        constexpr float rightValue = 0.7f;
        juce::AudioBuffer<float> buffer (2, 512);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, leftValue);
            buffer.setSample (1, i, rightValue);
        }
        juce::MidiBuffer midi;

        // Enough blocks for the ~300ms RMS EMA to settle near the true
        // constant value, not just its first-block partial rise.
        for (int i = 0; i < 40; ++i)
            meter.processBlock (buffer, midi);

        expectWithinAbsoluteError (meter.getRmsLeft(), leftValue, 0.02f,
                                   "left channel's own RMS should settle near its true constant value");
        expectWithinAbsoluteError (meter.getRmsRight(), rightValue, 0.02f,
                                   "right channel's own RMS should settle near its true constant value, "
                                   "independent of the left channel's");
    }

    void runPhase4ViewGatingTest()
    {
        MeterProcessor meter;
        meter.prepareToPlay (48000.0, 512);

        juce::AudioBuffer<float> content (2, 512);
        for (int i = 0; i < content.getNumSamples(); ++i)
        {
            content.setSample (0, i, 0.4f);
            content.setSample (1, i, -0.4f);   // L != R, so correlation/width are both non-trivial
        }
        juce::MidiBuffer midi;

        // Level (0, the default) - loudness and correlation/width must still
        // advance, since the design spec's own gating table marks both
        // "always", unlike Spectrum/Scope/Stereo. LoudnessMeter's own first
        // gating-block histogram entry needs a full 400ms (subBlockSamples
        // * 4 = 19200 samples at 48kHz) to complete before it advances past
        // its own -100 LUFS silence floor - see LoudnessMeter.cpp's own
        // "n >= 4" guard - so this needs more than one processBlock's worth.
        for (int i = 0; i < 40; ++i)
            meter.processBlock (content, midi);

        expect (meter.getIntegratedLufs() > -100.0f,
                "integrated loudness should advance even while the Level view is active");
        expect (meter.getCorrelation() < 0.9f,
                "correlation should reflect the L != R content even while the Level view is active");
        expect (meter.getWidth() > 0.0f,
                "width should reflect the L != R content even while the Level view is active");

        std::vector<float> scopeMinAtLevel (kMeterScopeFrameCount, -1.0f), scopeMaxAtLevel (kMeterScopeFrameCount, -1.0f);
        meter.copyScopeFrame (scopeMinAtLevel.data(), scopeMaxAtLevel.data());
        expect (std::all_of (scopeMaxAtLevel.begin(), scopeMaxAtLevel.end(), [] (float v) { return v == 0.0f; }),
                "the scope frame must stay untouched (all zero) while the Level view is active");

        std::vector<float> gonioXAtLevel (kMeterGoniometerPointCount, -1.0f), gonioYAtLevel (kMeterGoniometerPointCount, -1.0f);
        meter.copyGoniometerPoints (gonioXAtLevel.data(), gonioYAtLevel.data());
        expect (std::all_of (gonioXAtLevel.begin(), gonioXAtLevel.end(), [] (float v) { return v == 0.0f; }),
                "the goniometer point ring must stay untouched (all zero) while the Level view is active");

        // Switch to Scope - the scope frame should now populate; the
        // goniometer ring should stay untouched. `content` is constant DC
        // (its own mono sum never crosses zero), which would only ever
        // trigger a capture via ScopeCapture's 500ms free-run fallback - a
        // real oscillating tone triggers immediately via the ordinary
        // rising zero-cross path instead, so this needs its own fixture.
        // ScopeSync defaults On (see MeterProcessor.h's own field default) -
        // switched Off here so this test exercises the free-running
        // ScopeWindow default (30ms) rather than the tempo-synced one
        // (1/4 at the 120bpm fallback = 500ms, too long to complete within
        // the 10 blocks below); tempo-sync resolution gets its own test.
        meter.setParamValue (kMeterScopeSyncParamId, 0.0f);
        meter.setParamValue (kMeterViewParamId, (float) MeterProcessor::View::Scope);
        juce::AudioBuffer<float> tone (2, 512);
        double phase = 0.0;
        const double delta = 2.0 * juce::MathConstants<double>::pi * 200.0 / 48000.0;
        for (int i = 0; i < 10; ++i)
        {
            for (int n = 0; n < tone.getNumSamples(); ++n)
            {
                const float s = 0.6f * (float) std::sin (phase);
                tone.setSample (0, n, s);
                tone.setSample (1, n, s);
                phase += delta;
            }
            meter.processBlock (tone, midi);
        }

        std::vector<float> scopeMinAtScope (kMeterScopeFrameCount, -1.0f), scopeMaxAtScope (kMeterScopeFrameCount, -1.0f);
        meter.copyScopeFrame (scopeMinAtScope.data(), scopeMaxAtScope.data());
        expect (std::any_of (scopeMaxAtScope.begin(), scopeMaxAtScope.end(), [] (float v) { return v != 0.0f; }),
                "the scope frame should populate once the Scope view is active");

        std::vector<float> gonioXAtScope (kMeterGoniometerPointCount, -1.0f), gonioYAtScope (kMeterGoniometerPointCount, -1.0f);
        meter.copyGoniometerPoints (gonioXAtScope.data(), gonioYAtScope.data());
        expect (std::all_of (gonioXAtScope.begin(), gonioXAtScope.end(), [] (float v) { return v == 0.0f; }),
                "the goniometer ring must stay untouched while the Scope view (not Stereo) is active");

        // Switch to Stereo - the goniometer ring should now populate.
        meter.setParamValue (kMeterViewParamId, (float) MeterProcessor::View::Stereo);
        for (int i = 0; i < 10; ++i)
            meter.processBlock (content, midi);

        std::vector<float> gonioXAtGonio (kMeterGoniometerPointCount, -1.0f), gonioYAtGonio (kMeterGoniometerPointCount, -1.0f);
        meter.copyGoniometerPoints (gonioXAtGonio.data(), gonioYAtGonio.data());
        expect (std::any_of (gonioXAtGonio.begin(), gonioXAtGonio.end(), [] (float v) { return v != 0.0f; }),
                "the goniometer ring should populate once the Stereo view is active");

        // ScopeWindow (kMeterScopeWindowParamId) is the one Phase-4 param
        // with real backend behaviour - forwarded straight to
        // ScopeCapture::setWindowMs, must not disturb activeView.
        meter.setParamValue (kMeterScopeWindowParamId, 80.0f);
        meter.setParamValue (kMeterLoudnessTargetParamId, 1.0f);
        expectEquals (meter.getActiveView(), (int) MeterProcessor::View::Stereo,
                      "ScopeWindow/LoudnessTarget must not disturb activeView");
    }

};

static MeterProcessorTests meterProcessorTests;

} // namespace loom
