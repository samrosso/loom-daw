#include "ReverbProcessor.h"
#include "NodeKindTraits.h"
#include "Reverb/FdnReverb.h"

#include "../Graph/GraphModel.h"
#include "../Persistence/ProjectState.h"
#include "../Persistence/ProjectStateIds.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    // Renders `numSamples` of the tank's impulse response, both sides.
    void renderImpulse (FdnReverb& tank, int numSamples, std::vector<float>& outL, std::vector<float>& outR)
    {
        outL.assign ((size_t) numSamples, 0.0f);
        outR.assign ((size_t) numSamples, 0.0f);
        outL[0] = 1.0f;
        outR[0] = 1.0f;

        for (int start = 0; start < numSamples; start += blockSize)
        {
            const int n = juce::jmin (blockSize, numSamples - start);
            tank.process (outL.data() + start, outR.data() + start, outL.data() + start, outR.data() + start, n);
        }
    }

    // RT60 from the Schroeder energy decay curve, extrapolated from the
    // -5..-25 dB span (T20), the usual way a measured reverb is quoted.
    double measureRt60 (const std::vector<float>& l, const std::vector<float>& r, double rate)
    {
        const auto n = l.size();
        std::vector<double> edc (n + 1, 0.0);
        for (size_t i = n; i-- > 0;)
            edc[i] = edc[i + 1] + (double) l[i] * l[i] + (double) r[i] * r[i];

        const double total = edc[0];
        if (total <= 0.0)
            return 0.0;

        size_t at5 = 0, at25 = 0;
        for (size_t i = 0; i < n; ++i)
        {
            const double db = 10.0 * std::log10 (juce::jmax (1.0e-30, edc[i] / total));
            if (at5 == 0 && db <= -5.0)
                at5 = i;
            if (db <= -25.0)
            {
                at25 = i;
                break;
            }
        }

        if (at5 == 0 || at25 <= at5)
            return 0.0;
        return 3.0 * (double) (at25 - at5) / rate;
    }

    int firstAudibleSample (const std::vector<float>& x, float threshold)
    {
        for (size_t i = 0; i < x.size(); ++i)
            if (std::abs (x[i]) > threshold)
                return (int) i;
        return -1;
    }
}

class ReverbProcessorTests final : public juce::UnitTest
{
public:
    ReverbProcessorTests() : juce::UnitTest ("ReverbProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("Tank: measured RT60 follows Decay at several sample rates");
        runRt60Test();

        beginTest ("Tank: long noise at maximum decay stays finite and bounded");
        runStabilityTest();

        beginTest ("Processor: tail persists after the input stops");
        runTailTest();

        beginTest ("Processor: Pre-Delay shifts the wet onset by exactly its length");
        runPreDelayTest();

        beginTest ("Processor: a Mix jump glides instead of stepping");
        runMixGlideTest();

        beginTest ("Processor: tail length follows Decay, infinite when frozen");
        runTailLengthTest();

        beginTest ("Processor: legacy settings render the pre-v2 output bit for bit");
        runLegacyFingerprintTest();

        beginTest ("Tank: every mode's measured RT60 follows Decay");
        runModeRt60Test();

        beginTest ("Tank: Bass Decay lengthens the low band only");
        runBassDecayTest();

        beginTest ("Tank: Shimmer at maximum stays bounded and adds the octave");
        runShimmerTest();

        beginTest ("Tank: a mode change mid-tail stays finite and continuous");
        runModeChangeTest();

        beginTest ("Processor: early reflections arrive before the tank");
        runEarlyReflectionsTest();

        beginTest ("Processor: synced Pre-Delay resolves from the tempo");
        runSyncedPreDelayTest();

        beginTest ("Processor: Duck lowers the wet signal while the detector is loud");
        runDuckTest();

        beginTest ("Processor: Wet Out carries the wet signal, Mix 0 keeps the dry exact");
        runWetOutTest();

        beginTest ("Migration: a pre-v2 Reverb gains the v2 params at legacy values and both ports");
        runMigrationTest();
    }

private:
    // FNV-1a over the bit pattern of every output sample on the first two
    // channels, for a fixed render touching every pre-v2 param, a mid-render
    // Decay change and a Freeze on and off. The constant below was captured
    // from the engine as it stood before the v2 features landed: with every
    // new param at its legacy value, the node must still render exactly that.
    static uint64_t renderLegacyFingerprint (int numChannels)
    {
        ReverbProcessor reverb;
        reverb.setParamValue (ReverbProcessor::roomSizeParamId, 0.7f);
        reverb.setParamValue (ReverbProcessor::decayParamId, 3.0f);
        reverb.setParamValue (ReverbProcessor::dampingParamId, 0.4f);
        reverb.setParamValue (ReverbProcessor::mixParamId, 0.5f);
        reverb.setParamValue (ReverbProcessor::widthParamId, 0.8f);
        reverb.setParamValue (ReverbProcessor::preDelayMsParamId, 23.0f);
        reverb.setParamValue (ReverbProcessor::lowCutParamId, 120.0f);
        reverb.setParamValue (ReverbProcessor::highCutParamId, 9000.0f);
        reverb.setParamValue (ReverbProcessor::modulationParamId, 0.5f);
        reverb.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (numChannels, blockSize);
        juce::MidiBuffer midi;
        juce::Random random (1234);
        uint64_t hash = 1469598103934665603ull;

        for (int b = 0; b < 200; ++b)
        {
            if (b == 60)
                reverb.setParamValue (ReverbProcessor::decayParamId, 1.2f);
            if (b == 100)
                reverb.setParamValue (ReverbProcessor::freezeParamId, 1.0f);
            if (b == 150)
                reverb.setParamValue (ReverbProcessor::freezeParamId, 0.0f);

            buffer.clear();
            if (b < 80)
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < blockSize; ++i)
                        buffer.setSample (ch, i, (random.nextFloat() - 0.5f) * 0.5f);

            reverb.processBlock (buffer, midi);

            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < blockSize; ++i)
                {
                    uint32_t bits;
                    const float v = buffer.getSample (ch, i);
                    std::memcpy (&bits, &v, sizeof (bits));
                    hash = (hash ^ bits) * 1099511628211ull;
                }
        }
        return hash;
    }

    void runLegacyFingerprintTest()
    {
        constexpr uint64_t preV2Fingerprint = 0x922dc324b46cb426ull;
        const auto stereo = renderLegacyFingerprint (2);
        logMessage ("Legacy fingerprint: " + juce::String::toHexString ((juce::int64) stereo));
        expect (stereo == preV2Fingerprint, "legacy settings must render exactly as before v2");
        expect (renderLegacyFingerprint (4) == preV2Fingerprint, "the second bus must not change the main output");
    }

    static FdnReverb::Settings plainSettings (FdnReverb::Mode mode, float decay)
    {
        FdnReverb::Settings s;
        s.mode = mode;
        s.decaySeconds = decay;
        s.damping = 0.0f;
        return s;
    }

    void runModeRt60Test()
    {
        for (int m = 0; m < FdnReverb::numModes; ++m)
        {
            FdnReverb tank;
            tank.prepare (sampleRate);
            tank.setSettings (plainSettings ((FdnReverb::Mode) m, 2.0f));

            std::vector<float> l, r;
            renderImpulse (tank, (int) (sampleRate * 3.0), l, r);
            const auto measured = measureRt60 (l, r, sampleRate);
            logMessage ("Mode " + juce::String (m) + " RT60 " + juce::String (measured, 3) + " s");
            expectWithinAbsoluteError (measured, 2.0, 0.2, "mode " + juce::String (m) + " RT60");
        }
    }

    // RT60 of the impulse response after a band filter.
    static double bandRt60 (const std::vector<float>& l, const std::vector<float>& r, const juce::IIRCoefficients& c)
    {
        juce::IIRFilter fl, fr;
        fl.setCoefficients (c);
        fr.setCoefficients (c);
        auto bl = l;
        auto br = r;
        fl.processSamples (bl.data(), (int) bl.size());
        fr.processSamples (br.data(), (int) br.size());
        return measureRt60 (bl, br, sampleRate);
    }

    void runBassDecayTest()
    {
        auto render = [] (float bass, std::vector<float>& l, std::vector<float>& r)
        {
            FdnReverb tank;
            tank.prepare (sampleRate);
            auto s = plainSettings (FdnReverb::Mode::Hall, 1.0f);
            s.bassMultiplier = bass;
            s.crossoverHz = 250.0f;
            tank.setSettings (s);
            renderImpulse (tank, (int) (sampleRate * 4.0), l, r);
        };

        const auto low = juce::IIRCoefficients::makeLowPass (sampleRate, 80.0);
        const auto mid = juce::IIRCoefficients::makeBandPass (sampleRate, 2000.0, 1.0);

        std::vector<float> l, r;
        render (2.0f, l, r);
        const auto bassLow = bandRt60 (l, r, low);
        const auto bassMid = bandRt60 (l, r, mid);
        render (0.5f, l, r);
        const auto shortLow = bandRt60 (l, r, low);

        logMessage ("Bass x2: low " + juce::String (bassLow, 3) + " s, mid " + juce::String (bassMid, 3)
                    + " s. Bass x0.5: low " + juce::String (shortLow, 3) + " s");
        expect (bassLow > 1.6, "x2 should stretch the low band toward 2 s");
        expectWithinAbsoluteError (bassMid, 1.0, 0.2, "the mid band keeps Decay");
        expect (shortLow < 0.75, "x0.5 should shorten the low band toward 0.5 s");
    }

    static double goertzelPower (const std::vector<float>& x, size_t from, size_t to, double hz)
    {
        const double w = 6.283185307179586 * hz / sampleRate;
        const double c = 2.0 * std::cos (w);
        double s1 = 0.0, s2 = 0.0;
        for (size_t i = from; i < to; ++i)
        {
            const double s0 = x[i] + c * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        return s1 * s1 + s2 * s2 - c * s1 * s2;
    }

    void runShimmerTest()
    {
        // Bounded: maximum shimmer, longest Ambient decay, 30 s of noise.
        {
            FdnReverb tank;
            tank.prepare (sampleRate);
            auto s = plainSettings (FdnReverb::Mode::Ambient, FdnReverb::maxDecaySeconds);
            s.shimmer = 1.0f;
            tank.setSettings (s);

            juce::Random random (3);
            std::vector<float> l ((size_t) blockSize), r ((size_t) blockSize);
            float peak = 0.0f;
            bool finite = true;
            for (int b = 0; b < (int) (30.0 * sampleRate / blockSize); ++b)
            {
                for (int i = 0; i < blockSize; ++i)
                {
                    l[(size_t) i] = random.nextFloat() - 0.5f;
                    r[(size_t) i] = random.nextFloat() - 0.5f;
                }
                tank.process (l.data(), r.data(), l.data(), r.data(), blockSize);
                for (int i = 0; i < blockSize; ++i)
                {
                    finite = finite && std::isfinite (l[(size_t) i]) && std::isfinite (r[(size_t) i]);
                    peak = juce::jmax (peak, std::abs (l[(size_t) i]), std::abs (r[(size_t) i]));
                }
            }
            logMessage ("Shimmer peak after 30 s: " + juce::String (peak, 2));
            expect (finite, "shimmer output stays finite");
            expect (peak < 100.0f, "shimmer output stays bounded");
        }

        // It dies away: a 2 s shimmer tail is gone 10 s after the input.
        {
            FdnReverb tank;
            tank.prepare (sampleRate);
            auto s = plainSettings (FdnReverb::Mode::Hall, 2.0f);
            s.shimmer = 1.0f;
            tank.setSettings (s);

            juce::Random random (4);
            std::vector<float> l ((size_t) blockSize), r ((size_t) blockSize);
            float lastRms = 0.0f;
            for (int b = 0; b < (int) (12.0 * sampleRate / blockSize); ++b)
            {
                const bool noise = b < (int) (2.0 * sampleRate / blockSize);
                for (int i = 0; i < blockSize; ++i)
                {
                    l[(size_t) i] = noise ? random.nextFloat() - 0.5f : 0.0f;
                    r[(size_t) i] = noise ? random.nextFloat() - 0.5f : 0.0f;
                }
                tank.process (l.data(), r.data(), l.data(), r.data(), blockSize);
                double sum = 0.0;
                for (int i = 0; i < blockSize; ++i)
                    sum += (double) l[(size_t) i] * l[(size_t) i];
                lastRms = (float) std::sqrt (sum / blockSize);
            }
            logMessage ("Shimmer tail RMS 10 s after the input: " + juce::String (lastRms, 8));
            expect (lastRms < 1.0e-4f, "the shimmer tail decays instead of sustaining itself");
        }

        // The octave: a 440 Hz burst leaves more 880 Hz in the tail with
        // shimmer than without.
        auto octaveRatio = [] (float shimmer)
        {
            FdnReverb tank;
            tank.prepare (sampleRate);
            auto s = plainSettings (FdnReverb::Mode::Hall, 4.0f);
            s.modulation = 0.0f;
            s.shimmer = shimmer;
            tank.setSettings (s);

            const int total = (int) (sampleRate * 2.5);
            std::vector<float> l ((size_t) total, 0.0f), r ((size_t) total, 0.0f);
            for (int i = 0; i < (int) (sampleRate * 0.5); ++i)
                l[(size_t) i] = r[(size_t) i] = 0.3f * (float) std::sin (6.283185307179586 * 440.0 * i / sampleRate);
            for (int start = 0; start < total; start += blockSize)
            {
                const int n = juce::jmin (blockSize, total - start);
                tank.process (l.data() + start, r.data() + start, l.data() + start, r.data() + start, n);
            }
            const auto from = (size_t) (sampleRate * 1.0);
            const auto to = (size_t) total;
            // Bands, not single bins: the shifter's window and the tank's
            // modes spread the octave over a few tens of Hz.
            auto band = [&] (double lo, double hi)
            {
                double sum = 0.0;
                for (double hz = lo; hz <= hi; hz += 1.0)
                    sum += goertzelPower (l, from, to, hz);
                return sum;
            };
            return band (820.0, 940.0) / juce::jmax (1.0e-20, band (410.0, 470.0));
        };

        const auto dry = octaveRatio (0.0f);
        const auto shimmered = octaveRatio (1.0f);
        logMessage ("880/440 Hz band power: " + juce::String (dry, 6) + " without shimmer, "
                    + juce::String (shimmered, 6) + " with");
        expect (shimmered > dry * 10.0, "shimmer should put the octave in the tail");
    }

    void runModeChangeTest()
    {
        FdnReverb tank;
        tank.prepare (sampleRate);
        auto s = plainSettings (FdnReverb::Mode::Hall, 3.0f);
        tank.setSettings (s);

        juce::Random random (11);
        std::vector<float> l ((size_t) 32), r ((size_t) 32);
        float last = 0.0f, stepBefore = 0.0f, stepAfter = 0.0f;
        bool finite = true;
        const int changeAt = (int) (0.5 * sampleRate);
        for (int c = 0; c < (int) (2.0 * sampleRate / 32); ++c)
        {
            if (c == (int) (0.5 * sampleRate / 32))
            {
                s.mode = FdnReverb::Mode::Room;
                tank.setSettings (s);
            }
            for (int i = 0; i < 32; ++i)
                l[(size_t) i] = r[(size_t) i] = c * 32 < (int) (0.4 * sampleRate) ? 0.2f * (random.nextFloat() - 0.5f) : 0.0f;
            tank.process (l.data(), r.data(), l.data(), r.data(), 32);
            for (int i = 0; i < 32; ++i)
            {
                const int n = c * 32 + i;
                const float step = std::abs (l[(size_t) i] - last);
                finite = finite && std::isfinite (l[(size_t) i]);
                // The tail's own sample-to-sample movement just before the
                // change, against the movement across the glide.
                if (n >= changeAt - (int) (0.08 * sampleRate) && n < changeAt)
                    stepBefore = juce::jmax (stepBefore, step);
                if (n >= changeAt && n < changeAt + (int) (0.15 * sampleRate))
                    stepAfter = juce::jmax (stepAfter, step);
                last = l[(size_t) i];
            }
        }
        logMessage ("Mode change: largest step " + juce::String (stepAfter, 4) + ", before it "
                    + juce::String (stepBefore, 4));
        expect (finite, "a mode change stays finite");
        expect (stepAfter < 2.0f * stepBefore, "a mode change glides instead of jumping");
    }

    // First audible sample of a Mix 1 impulse render, left side.
    static int wetOnset (float earlyLevel)
    {
        ReverbProcessor reverb;
        reverb.setParamValue (ReverbProcessor::mixParamId, 1.0f);
        reverb.setParamValue (ReverbProcessor::modulationParamId, 0.0f);
        reverb.setParamValue (ReverbProcessor::modeParamId, (float) FdnReverb::Mode::Room);
        reverb.setParamValue (ReverbProcessor::earlyParamId, earlyLevel);
        reverb.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        for (int b = 0; b < 8; ++b)
        {
            buffer.clear();
            if (b == 0)
            {
                buffer.setSample (0, 0, 1.0f);
                buffer.setSample (1, 0, 1.0f);
            }
            reverb.processBlock (buffer, midi);
            for (int i = 0; i < blockSize; ++i)
                if (std::abs (buffer.getSample (0, i)) > 1.0e-3f)
                    return b * blockSize + i;
        }
        return -1;
    }

    void runEarlyReflectionsTest()
    {
        const auto tankOnly = wetOnset (0.0f);
        const auto withEarly = wetOnset (1.0f);
        logMessage ("Onset: tank " + juce::String (tankOnly) + ", with early reflections " + juce::String (withEarly));
        expect (withEarly > 0 && withEarly < tankOnly, "early reflections should arrive first");
    }

    void runSyncedPreDelayTest()
    {
        expectWithinAbsoluteError (ReverbProcessor::resolveSyncedPreDelayMs (1, 0, 120.0), 125.0f, 1.0e-3f, "1/16 at 120");
        expectWithinAbsoluteError (ReverbProcessor::resolveSyncedPreDelayMs (2, 1, 120.0), 375.0f, 1.0e-3f, "dotted 1/8 at 120");
        expectWithinAbsoluteError (ReverbProcessor::resolveSyncedPreDelayMs (0, 2, 100.0), 50.0f, 1.0e-3f, "triplet 1/32 at 100");
        expectWithinAbsoluteError (ReverbProcessor::resolveSyncedPreDelayMs (3, 0, 60.0), ReverbProcessor::maxSyncedPreDelayMs,
                                   1.0e-3f, "capped at the synced maximum");

        // With no host, 120 BPM: a 1/16 Pre-Delay moves the onset 125 ms
        // once the switch into Sync has glided.
        auto onset = [] (bool synced)
        {
            ReverbProcessor reverb;
            reverb.setParamValue (ReverbProcessor::mixParamId, 1.0f);
            reverb.setParamValue (ReverbProcessor::modulationParamId, 0.0f);
            reverb.setParamValue (ReverbProcessor::syncParamId, synced ? 1.0f : 0.0f);
            reverb.setParamValue (ReverbProcessor::divisionParamId, 1.0f);
            reverb.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (2, blockSize);
            juce::MidiBuffer midi;
            for (int b = 0; b < 20; ++b)
            {
                buffer.clear();
                reverb.processBlock (buffer, midi);
            }
            for (int b = 0; b < 40; ++b)
            {
                buffer.clear();
                if (b == 0)
                {
                    buffer.setSample (0, 0, 1.0f);
                    buffer.setSample (1, 0, 1.0f);
                }
                reverb.processBlock (buffer, midi);
                for (int i = 0; i < blockSize; ++i)
                    if (std::abs (buffer.getSample (0, i)) > 1.0e-4f)
                        return b * blockSize + i;
            }
            return -1;
        };

        const auto shift = onset (true) - onset (false);
        logMessage ("Synced 1/16 onset shift: " + juce::String (shift) + " samples");
        expect (std::abs (shift - (int) (0.125 * sampleRate)) <= 2, "1/16 at 120 BPM is 6000 samples");

        // Switching Sync off glides back to the free 0 ms instead of
        // jumping, so a burst sent right after the switch still arrives
        // late. A jump would read it at the free onset.
        auto burstOnset = [] (bool leaveSync)
        {
            ReverbProcessor reverb;
            reverb.setParamValue (ReverbProcessor::mixParamId, 1.0f);
            reverb.setParamValue (ReverbProcessor::modulationParamId, 0.0f);
            reverb.setParamValue (ReverbProcessor::syncParamId, leaveSync ? 1.0f : 0.0f);
            reverb.setParamValue (ReverbProcessor::divisionParamId, 1.0f);
            reverb.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (2, blockSize);
            juce::MidiBuffer midi;
            for (int b = 0; b < 20; ++b)
            {
                buffer.clear();
                reverb.processBlock (buffer, midi);
            }

            reverb.setParamValue (ReverbProcessor::syncParamId, 0.0f);
            for (int b = 0; b < 40; ++b)
            {
                buffer.clear();
                if (b == 0)
                    for (int ch = 0; ch < 2; ++ch)
                        juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), 0.5f, blockSize);
                reverb.processBlock (buffer, midi);
                for (int i = 0; i < blockSize; ++i)
                    if (std::abs (buffer.getSample (0, i)) > 1.0e-4f)
                        return b * blockSize + i;
            }
            return -1;
        };

        const auto glideDelay = burstOnset (true) - burstOnset (false);
        logMessage ("Onset delay while leaving Sync: " + juce::String (glideDelay) + " samples");
        expect (glideDelay > (int) (0.02 * sampleRate), "leaving Sync glides the Pre-Delay, it does not jump");
    }

    // Wet RMS of the last block after 1 s of a steady -6 dBFS sine.
    static float duckedWetRms (float duckDb, bool useSidechain, float sidechainLevel, ReverbProcessor* keep = nullptr)
    {
        ReverbProcessor local;
        auto& reverb = keep != nullptr ? *keep : local;
        reverb.setParamValue (ReverbProcessor::mixParamId, 0.0f);
        reverb.setParamValue (ReverbProcessor::duckParamId, duckDb);
        reverb.setKeyInputWired (useSidechain);
        reverb.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (4, blockSize);
        juce::MidiBuffer midi;
        double phase = 0.0;
        float rms = 0.0f;
        for (int b = 0; b < (int) (sampleRate / blockSize); ++b)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const auto x = (float) (0.5 * std::sin (phase));
                phase += 6.283185307179586 * 220.0 / sampleRate;
                buffer.setSample (0, i, x);
                buffer.setSample (1, i, x);
                buffer.setSample (2, i, sidechainLevel * x);
                buffer.setSample (3, i, sidechainLevel * x);
            }
            reverb.processBlock (buffer, midi);
            rms = buffer.getRMSLevel (2, 0, blockSize);
        }
        return rms;
    }

    void runDuckTest()
    {
        const auto open = duckedWetRms (0.0f, false, 0.0f);
        ReverbProcessor ducked;
        const auto down = duckedWetRms (12.0f, false, 0.0f, &ducked);
        const auto expectedDb = 12.0f * (40.0f - 6.02f) / 40.0f;
        const auto measuredDb = 20.0f * std::log10 (open / juce::jmax (1.0e-9f, down));
        logMessage ("Duck 12 dB on a -6 dBFS input: " + juce::String (measuredDb, 2) + " dB, meter "
                    + juce::String (ducked.getCurrentGainReductionDb(), 2) + " dB");
        expectWithinAbsoluteError (measuredDb, expectedDb, 1.0f, "the wet drops by the mapped amount");
        expectWithinAbsoluteError (ducked.getCurrentGainReductionDb(), expectedDb, 0.5f, "the meter reports it");

        const auto quietKey = duckedWetRms (12.0f, true, 0.0f);
        const auto loudKey = duckedWetRms (12.0f, true, 1.0f);
        expectWithinAbsoluteError (quietKey, open, open * 0.02f, "a wired, silent sidechain does not duck");
        expect (loudKey < open * 0.5f, "a loud sidechain ducks");
    }

    void runWetOutTest()
    {
        ReverbProcessor reverb;
        reverb.setParamValue (ReverbProcessor::mixParamId, 0.0f);
        reverb.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (4, blockSize);
        juce::MidiBuffer midi;
        juce::Random random (5);
        bool dryExact = true;
        float wetRms = 0.0f;
        for (int b = 0; b < 20; ++b)
        {
            std::vector<float> dry ((size_t) blockSize);
            for (int i = 0; i < blockSize; ++i)
            {
                dry[(size_t) i] = random.nextFloat() - 0.5f;
                buffer.setSample (0, i, dry[(size_t) i]);
                buffer.setSample (1, i, dry[(size_t) i]);
                buffer.setSample (2, i, 0.0f);
                buffer.setSample (3, i, 0.0f);
            }
            reverb.processBlock (buffer, midi);
            for (int i = 0; i < blockSize; ++i)
                dryExact = dryExact && buffer.getSample (0, i) == dry[(size_t) i];
            wetRms = buffer.getRMSLevel (2, 0, blockSize);
        }
        expect (dryExact, "Mix 0 leaves the main output exactly dry");
        expect (wetRms > 0.01f, "Wet Out carries the tail");
    }

    void runMigrationTest()
    {
        // A Reverb as a pre-v2 build saved it: two ports, params 1..10.
        NodeDescriptor old;
        old.id = 1;
        old.kind = NodeKind::Reverb;
        old.ports.push_back ({ ReverbProcessor::audioInPortId, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        old.ports.push_back ({ ReverbProcessor::audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        for (auto p : ReverbProcessor::makeParams())
            if (p.id <= ReverbProcessor::modulationParamId)
                old.params.push_back (p);

        ProjectState saved;
        saved.addNode (old);
        auto tree = juce::ValueTree::fromXml (saved.toXmlString());
        const auto converted = ProjectState::migrateLegacyParams (tree);
        expectEquals (converted, 14, "twelve params and two ports are appended");
        expectEquals (ProjectState::migrateLegacyParams (tree), 0, "a second pass is a no-op");

        NodeDescriptor loaded;
        for (const auto& child : tree)
            if (child.hasType (VT::Node))
                if (const auto d = ProjectState::nodeDescriptorFromValueTree (child); d.kind == NodeKind::Reverb)
                    loaded = d;

        auto valueOf = [&loaded] (uint32_t id)
        {
            for (const auto& p : loaded.params)
                if (p.id == id)
                    return p.defaultValue;
            return -1.0f;
        };
        expectEquals (valueOf (ReverbProcessor::earlyParamId), 0.0f, "Early off: the old tank alone");
        expectEquals (valueOf (ReverbProcessor::modeParamId), (float) FdnReverb::legacyMode, "Hall, the old table");
        expectEquals (valueOf (ReverbProcessor::bassDecayParamId), 1.0f, "Bass Decay x1");
        expectEquals (valueOf (ReverbProcessor::diffusionParamId), 1.0f, "Diffusion at the old gains");
        expectEquals (valueOf (ReverbProcessor::shimmerParamId), 0.0f, "no Shimmer");
        expectEquals (valueOf (ReverbProcessor::duckParamId), 0.0f, "no Duck");

        std::vector<PortId> ports;
        for (const auto& p : loaded.ports)
            ports.push_back (p.id);
        expect (ports == std::vector<PortId> { ReverbProcessor::audioInPortId, ReverbProcessor::audioOutPortId,
                                               ReverbProcessor::sidechainPortId, ReverbProcessor::wetOutPortId },
                "both v2 ports appended after the old two");
    }

    void runRt60Test()
    {
        for (const double rate : { 44100.0, 48000.0, 96000.0 })
        {
            for (const float decay : { 1.0f, 3.0f })
            {
                FdnReverb tank;
                tank.prepare (rate);
                FdnReverb::Settings s;
                s.decaySeconds = decay;
                s.damping = 0.0f;
                tank.setSettings (s);

                std::vector<float> l, r;
                renderImpulse (tank, (int) (rate * decay * 1.5), l, r);
                const auto measured = measureRt60 (l, r, rate);

                logMessage ("RT60 at " + juce::String (rate) + " Hz, Decay " + juce::String (decay) + " s: "
                            + juce::String (measured, 3) + " s");
                expect (std::abs (measured - decay) < 0.05 * decay,
                        "RT60 " + juce::String (measured, 3) + " should be within 5% of " + juce::String (decay));
            }
        }
    }

    void runStabilityTest()
    {
        FdnReverb tank;
        tank.prepare (sampleRate);
        FdnReverb::Settings s;
        s.size = 1.0f;
        s.decaySeconds = FdnReverb::maxDecaySeconds;
        s.damping = 0.0f;
        s.modulation = 1.0f;
        tank.setSettings (s);

        juce::Random random (1234);
        std::vector<float> l (blockSize), r (blockSize);
        float peak = 0.0f;
        bool finite = true;

        const int blocks = (int) (30.0 * sampleRate / blockSize);
        for (int b = 0; b < blocks; ++b)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                l[(size_t) i] = random.nextFloat() * 2.0f - 1.0f;
                r[(size_t) i] = random.nextFloat() * 2.0f - 1.0f;
            }
            tank.process (l.data(), r.data(), l.data(), r.data(), blockSize);
            for (int i = 0; i < blockSize; ++i)
            {
                finite = finite && std::isfinite (l[(size_t) i]) && std::isfinite (r[(size_t) i]);
                peak = juce::jmax (peak, std::abs (l[(size_t) i]), std::abs (r[(size_t) i]));
            }
        }

        logMessage ("Peak after 30 s of noise at 20 s decay: " + juce::String (peak, 2));
        expect (finite, "output stays finite");
        expect (peak < 100.0f, "output stays bounded");
    }

    void runTailTest()
    {
        ReverbProcessor reverb;
        reverb.setParamValue (ReverbProcessor::mixParamId, 0.5f);
        reverb.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        juce::Random random (7);

        for (int b = 0; b < 10; ++b)
        {
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < blockSize; ++i)
                    buffer.setSample (ch, i, random.nextFloat() - 0.5f);
            reverb.processBlock (buffer, midi);
        }

        buffer.clear();
        reverb.processBlock (buffer, midi);
        const auto tail = buffer.getRMSLevel (0, 0, blockSize);
        expect (tail > 0.001f, "the tail rings on after the input stops");
        expect (std::isfinite (tail), "the tail stays finite");
    }

    void runPreDelayTest()
    {
        auto render = [] (float preDelayMs)
        {
            ReverbProcessor reverb;
            reverb.setParamValue (ReverbProcessor::mixParamId, 1.0f);
            reverb.setParamValue (ReverbProcessor::preDelayMsParamId, preDelayMs);
            // Modulation moves the read points with time, not with the
            // input, so it would blur an exact onset comparison.
            reverb.setParamValue (ReverbProcessor::modulationParamId, 0.0f);
            reverb.prepareToPlay (sampleRate, blockSize);

            const int total = (int) (sampleRate * 0.3);
            std::vector<float> out ((size_t) total, 0.0f);
            juce::AudioBuffer<float> buffer (2, blockSize);
            juce::MidiBuffer midi;

            for (int start = 0; start < total; start += blockSize)
            {
                buffer.clear();
                if (start == 0)
                {
                    buffer.setSample (0, 0, 1.0f);
                    buffer.setSample (1, 0, 1.0f);
                }
                reverb.processBlock (buffer, midi);
                for (int i = 0; i < blockSize && start + i < total; ++i)
                    out[(size_t) (start + i)] = buffer.getSample (0, i);
            }
            return out;
        };

        const auto none = firstAudibleSample (render (0.0f), 1.0e-4f);
        const auto delayed = firstAudibleSample (render (50.0f), 1.0e-4f);
        const auto shift = delayed - none;
        const auto expected = (int) (0.05 * sampleRate);

        logMessage ("Wet onset: " + juce::String (none) + " samples, with 50 ms pre-delay "
                    + juce::String (delayed));
        expect (none > 0, "the wet signal does arrive");
        expect (std::abs (shift - expected) <= 2,
                "a 50 ms pre-delay should move the onset by " + juce::String (expected) + " samples, got "
                    + juce::String (shift));
    }

    void runMixGlideTest()
    {
        ReverbProcessor reverb;
        reverb.setParamValue (ReverbProcessor::mixParamId, 0.0f);
        reverb.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        double phase = 0.0;
        const double inc = 6.283185307179586 * 110.0 / sampleRate;
        float last = 0.0f;
        float maxStep = 0.0f;

        for (int b = 0; b < 40; ++b)
        {
            if (b == 20)
                reverb.setParamValue (ReverbProcessor::mixParamId, 1.0f);

            for (int i = 0; i < blockSize; ++i)
            {
                const auto x = (float) (0.5 * std::sin (phase));
                phase += inc;
                buffer.setSample (0, i, x);
                buffer.setSample (1, i, x);
            }
            reverb.processBlock (buffer, midi);

            for (int i = 0; i < blockSize; ++i)
            {
                const auto y = buffer.getSample (0, i);
                if (b >= 19)
                    maxStep = juce::jmax (maxStep, std::abs (y - last));
                last = y;
            }
        }

        // A 0.5 sine at 110 Hz moves at most 0.0072 per sample. An unsmoothed
        // 0 -> 1 Mix jump would step by up to the dry level itself.
        logMessage ("Largest sample step across the Mix jump: " + juce::String (maxStep, 4));
        expect (maxStep < 0.05f, "a Mix jump should not produce a step");
    }

    void runTailLengthTest()
    {
        ReverbProcessor reverb;
        reverb.setParamValue (ReverbProcessor::decayParamId, 4.0f);
        reverb.setParamValue (ReverbProcessor::preDelayMsParamId, 100.0f);
        expectWithinAbsoluteError (reverb.getTailLengthSeconds(), 4.1, 1.0e-4, "decay plus pre-delay");

        reverb.setParamValue (ReverbProcessor::freezeParamId, 1.0f);
        expect (reverb.getTailLengthSeconds() == std::numeric_limits<double>::infinity(), "frozen tail is infinite");
    }
};

static ReverbProcessorTests reverbProcessorTests;

} // namespace loom
