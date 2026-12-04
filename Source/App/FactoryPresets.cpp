#include "FactoryPresets.h"
#include "PresetListing.h"

#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/ArpeggiatorProcessor.h"
#include "../Nodes/BandSplitterProcessor.h"
#include "../Nodes/ChorusProcessor.h"
#include "../Nodes/CompressorProcessor.h"
#include "../Nodes/CurveLfoProcessor.h"
#include "../Nodes/DelayProcessor.h"
#include "../Nodes/SaturationProcessor.h"
#include "../Nodes/EnvelopeFollowerProcessor.h"
#include "../Nodes/MidiToControlProcessor.h"
#include "../Nodes/EnvelopeProcessor.h"
#include "../Nodes/FilterProcessor.h"
#include "../Nodes/FlangerProcessor.h"
#include "../Nodes/GateProcessor.h"
#include "../Nodes/GranularProcessor.h"
#include "../Nodes/LfoProcessor.h"
#include "../Nodes/LimiterProcessor.h"
#include "../Nodes/MidiClockProcessor.h"
#include "../Nodes/MidiTransposeProcessor.h"
#include "../Nodes/MidiVelocityProcessor.h"
#include "../Nodes/NoiseModulatorProcessor.h"
#include "../Nodes/OscillatorProcessor.h"
#include "../Nodes/ParametricEqProcessor.h"
#include "../Nodes/PhaserProcessor.h"
#include "../Nodes/PitchTrackerProcessor.h"
#include "../Nodes/ReverbProcessor.h"
#include "../Nodes/SamplerProcessor.h"
#include "../Nodes/ScaleFitProcessor.h"
#include "../Nodes/SequencerProcessor.h"
#include "../Nodes/StereoUtilityProcessor.h"
#include "../Persistence/ProjectState.h"

#include <juce_data_structures/juce_data_structures.h>

#include <algorithm>
#include <array>
#include <set>

namespace loom
{

namespace
{
    // Same root tag/name property PresetListing.cpp and ProjectController's
    // saveNodeAsPreset write; a factory preset file is byte-for-byte the
    // shape of a user-saved one.
    constexpr const char* presetRootTag = "LoomPreset";
    constexpr const char* presetNameProperty = "name";
    constexpr const char* manifestFileName = "factory-presets.txt";

    using Eq = ParametricEqProcessor;
    using EqField = Eq::BandField;

    constexpr uint32_t eq (int band, EqField field) { return Eq::bandParamId (band, field); }

    // Sequencer steps are a fixed-pitch gate list: one note per lit step,
    // pitch fixedPitch (step offset 0), gate half a step, the editor's own
    // DEFAULT_DECAY_FRACTION. `steps` pairs a step index with its velocity.
    std::function<void (NodeDescriptor&)> sequencerPattern (std::vector<std::pair<int, float>> steps,
                                                            int stepCount = 16)
    {
        return [steps = std::move (steps), stepCount] (NodeDescriptor& d)
        {
            constexpr double stepBeats = 0.25;   // Rate index 1 = 1/16
            d.midiNotes.clear();
            for (const auto& [step, velocity] : steps)
            {
                MidiNoteDescriptor n;
                n.pitch = SequencerProcessor::fixedPitch;
                n.startBeat = step * stepBeats;
                n.lengthBeats = stepBeats * 0.5;
                n.velocity = velocity;
                d.midiNotes.push_back (n);
            }
            d.patternLengthBeats = stepCount * stepBeats;
        };
    }

    std::vector<std::pair<int, float>> lit (std::initializer_list<int> steps, float velocity = 100.0f / 127.0f)
    {
        std::vector<std::pair<int, float>> out;
        for (const auto s : steps)
            out.emplace_back (s, velocity);
        return out;
    }

    // One chord per `beatsEach`, every chord tone held for the full slot.
    std::function<void (NodeDescriptor&)> chordProgression (std::vector<std::vector<int>> chords, double beatsEach)
    {
        return [chords = std::move (chords), beatsEach] (NodeDescriptor& d)
        {
            d.midiNotes.clear();
            for (size_t i = 0; i < chords.size(); ++i)
                for (const auto pitch : chords[i])
                {
                    MidiNoteDescriptor n;
                    n.pitch = pitch;
                    n.startBeat = (double) i * beatsEach;
                    n.lengthBeats = beatsEach;
                    n.velocity = 90.0f / 127.0f;
                    d.midiNotes.push_back (n);
                }
            d.patternLengthBeats = (double) chords.size() * beatsEach;
        };
    }

    // A melodic line: (pitch, start beat, length beats).
    std::function<void (NodeDescriptor&)> noteLine (std::vector<std::array<double, 3>> notes, double lengthBeats)
    {
        return [notes = std::move (notes), lengthBeats] (NodeDescriptor& d)
        {
            d.midiNotes.clear();
            for (const auto& [pitch, start, length] : notes)
            {
                MidiNoteDescriptor n;
                n.pitch = (int) pitch;
                n.startBeat = start;
                n.lengthBeats = length;
                n.velocity = 100.0f / 127.0f;
                d.midiNotes.push_back (n);
            }
            d.patternLengthBeats = lengthBeats;
        };
    }

    std::function<void (NodeDescriptor&)> curve (std::vector<CurveLfoPoint> points)
    {
        return [points = std::move (points)] (NodeDescriptor& d) { d.curvePoints = points; };
    }

    // A rhythmic on/off gate: each lit slice holds +1 for most of its
    // length, every other moment sits at -1. Edges are short ramps, since
    // a curve point list can't hold two values at one x.
    std::vector<CurveLfoPoint> gateCurve (std::initializer_list<bool> slices)
    {
        const auto n = (float) slices.size();
        std::vector<CurveLfoPoint> points;
        int i = 0;
        for (const auto on : slices)
        {
            const float x0 = (float) i / n;
            if (on)
            {
                points.push_back ({ x0, 1.0f, 0.0f });
                points.push_back ({ x0 + 0.70f / n, 1.0f, 0.0f });
                points.push_back ({ x0 + 0.74f / n, -1.0f, 0.0f });
                points.push_back ({ x0 + 0.96f / n, -1.0f, 0.0f });
            }
            else
            {
                points.push_back ({ x0, -1.0f, 0.0f });
                points.push_back ({ x0 + 0.96f / n, -1.0f, 0.0f });
            }
            ++i;
        }
        return points;
    }

    // Second batch: presets named for a job (vocals, drums, bass and synths,
    // mix and master, FX) or a sound color (warm, dark, bright, lo-fi),
    // rather than for the effect's own textbook settings. Appended after the
    // first batch so existing installs pick these up through the manifest.
    void addSituationPresets (std::vector<FactoryPreset>& lib)
    {
        const auto add = [&lib] (NodeKind kind, const char* name, std::vector<FactoryPresetParam> params,
                                 std::function<void (NodeDescriptor&)> customize = {})
        {
            lib.push_back ({ kind, name, std::move (params), std::move (customize) });
        };

        // --- Filter
        {
            using F = FilterProcessor;
            const auto k = NodeKind::Filter;
            const auto f = [&] (const char* name, float cutoff, float res, float mode, float slope, float gain = 0.0f)
            {
                add (k, name, { { F::cutoffParamId, cutoff }, { F::resonanceParamId, res }, { F::modeParamId, mode },
                                { F::slopeParamId, slope }, { F::gainParamId, gain } });
            };
            f ("Vocal High-pass", 100.0f, 0.7071f, 1.0f, 1.0f);
            f ("Podcast Rumble Guard", 70.0f, 0.7071f, 1.0f, 2.0f);
            f ("Kick Sub Focus", 120.0f, 0.8f, 0.0f, 2.0f);
            f ("Hi-Hat Isolate", 5000.0f, 0.7071f, 1.0f, 2.0f);
            f ("Bass Mud Notch", 250.0f, 2.0f, 5.0f, 1.0f, -5.0f);
            f ("Acid Squelch", 600.0f, 8.0f, 0.0f, 2.0f);
            f ("Next Room Muffle", 300.0f, 0.7071f, 0.0f, 2.0f);
            f ("Lo-Fi Radio Band", 1800.0f, 2.5f, 2.0f, 2.0f);
            f ("Master Sub Clean", 25.0f, 0.7071f, 1.0f, 2.0f);
            f ("Warm Body", 200.0f, 0.7071f, 3.0f, 1.0f, 3.0f);
            f ("Bright Sheen", 6000.0f, 0.7071f, 4.0f, 1.0f, 3.0f);
            f ("Dark Tilt", 4000.0f, 0.7071f, 4.0f, 1.0f, -5.0f);
        }

        // --- Compressor: Detect 0 Peak, 1 RMS
        {
            using C = CompressorProcessor;
            const auto k = NodeKind::Compressor;
            const auto comp = [&] (const char* name, float thr, float ratio, float att, float rel, float makeup, float detect)
            {
                add (k, name, { { C::thresholdParamId, thr }, { C::ratioParamId, ratio }, { C::attackParamId, att },
                                { C::releaseParamId, rel }, { C::makeupGainParamId, makeup }, { C::detectionModeParamId, detect } });
            };
            comp ("Podcast Voice", -26.0f, 4.0f, 5.0f, 150.0f, 6.0f, 1.0f);
            comp ("Rap Vocal", -22.0f, 5.0f, 3.0f, 80.0f, 5.0f, 0.0f);
            comp ("Choir Smooth", -28.0f, 2.0f, 40.0f, 300.0f, 3.0f, 1.0f);
            comp ("Kick Punch", -16.0f, 4.0f, 30.0f, 60.0f, 2.0f, 0.0f);
            comp ("Snare Crack", -20.0f, 5.0f, 15.0f, 90.0f, 4.0f, 0.0f);
            comp ("Drum Bus Glue", -16.0f, 3.0f, 10.0f, 100.0f, 2.0f, 1.0f);
            comp ("Room Mic Crush", -40.0f, 20.0f, 0.5f, 120.0f, 14.0f, 0.0f);
            comp ("808 Control", -18.0f, 3.0f, 20.0f, 180.0f, 2.0f, 1.0f);
            comp ("Pad Smoother", -24.0f, 2.0f, 60.0f, 400.0f, 2.0f, 1.0f);
            comp ("Master Gentle", -10.0f, 1.5f, 30.0f, 250.0f, 1.0f, 1.0f);
            comp ("Lo-Fi Pump", -30.0f, 8.0f, 5.0f, 250.0f, 8.0f, 0.0f);
        }

        // --- Gate: Mode 0 Gate, 1 Expander
        {
            using G = GateProcessor;
            const auto k = NodeKind::Gate;
            const auto gate = [&] (const char* name, float mode, float thr, float range, float ratio, float att,
                                   float hold, float rel, float hyst)
            {
                add (k, name, { { G::modeParamId, mode }, { G::thresholdParamId, thr }, { G::rangeParamId, range },
                                { G::ratioParamId, ratio }, { G::attackParamId, att }, { G::holdParamId, hold },
                                { G::releaseParamId, rel }, { G::hysteresisParamId, hyst } });
            };
            gate ("Snare Gate", 0.0f, -28.0f, 60.0f, 2.0f, 0.3f, 40.0f, 150.0f, 4.0f);
            gate ("Tom Gate", 0.0f, -32.0f, 50.0f, 2.0f, 1.0f, 80.0f, 250.0f, 4.0f);
            gate ("Podcast Room Tamer", 1.0f, -48.0f, 12.0f, 2.0f, 5.0f, 100.0f, 500.0f, 3.0f);
            gate ("Gated Verb Chop", 0.0f, -35.0f, 80.0f, 2.0f, 0.1f, 120.0f, 30.0f, 2.0f);
            gate ("Guitar Hum Gate", 0.0f, -50.0f, 40.0f, 2.0f, 1.0f, 30.0f, 200.0f, 4.0f);
        }

        // --- Saturation: Mode 0 Soft, 1 Hard, 2 Tube, 3 Fuzz, 4 Fold, 5 Sine Fold, 6 Rectify, 7 Crush
        {
            using D = SaturationProcessor;
            const auto k = NodeKind::Saturation;
            add (k, "Radio Voice", { { D::modeAParamId, 1.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 12.0f },
                                     { D::toneParamId, 4000.0f }, { D::emphasisParamId, 4.0f }, { D::emphasisFreqParamId, 1500.0f } });
            add (k, "808 Distort", { { D::modeAParamId, 0.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 14.0f },
                                     { D::lowKeepParamId, 80.0f }, { D::mixParamId, 0.8f } });
            add (k, "Snare Crunch", { { D::modeAParamId, 1.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 20.0f },
                                      { D::toneParamId, 10000.0f }, { D::mixParamId, 0.6f } });
            add (k, "Reese Grit", { { D::modeAParamId, 2.0f }, { D::modeBParamId, 3.0f }, { D::morphParamId, 0.4f },
                                    { D::driveParamId, 22.0f }, { D::lowKeepParamId, 120.0f } });
            add (k, "Bitcrushed Drums", { { D::modeAParamId, 7.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 4.0f },
                                          { D::crushRateParamId, 4000.0f }, { D::mixParamId, 0.7f } });
            add (k, "Dark Fuzz", { { D::modeAParamId, 3.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 28.0f },
                                   { D::toneParamId, 2500.0f } });
            add (k, "Bright Edge", { { D::modeAParamId, 0.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 10.0f },
                                     { D::emphasisParamId, 6.0f }, { D::emphasisFreqParamId, 4000.0f } });
            add (k, "Gated Fuzz", { { D::modeAParamId, 3.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 30.0f },
                                    { D::gateParamId, -50.0f } });
            add (k, "Dynamic Tube", { { D::modeAParamId, 2.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 12.0f },
                                      { D::dynamicsParamId, 0.6f } });
            add (k, "Feedback Howl", { { D::modeAParamId, 1.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 24.0f },
                                       { D::feedbackParamId, 0.6f }, { D::feedbackToneParamId, 2000.0f } });
        }

        // --- Chorus
        {
            using C = ChorusProcessor;
            const auto k = NodeKind::Chorus;
            const auto chorus = [&] (const char* name, float rate, float depth, float fb, float mix)
            {
                add (k, name, { { C::rateParamId, rate }, { C::depthParamId, depth }, { C::feedbackParamId, fb }, { C::mixParamId, mix } });
            };
            chorus ("Vocal Doubler", 0.4f, 0.2f, 0.0f, 0.35f);
            chorus ("Pad Width", 0.25f, 0.5f, 0.1f, 0.5f);
            chorus ("Bass Chorus", 0.6f, 0.25f, 0.0f, 0.3f);
            chorus ("Seasick Lo-Fi", 0.15f, 0.9f, 0.0f, 0.6f);
            chorus ("Metallic Flange", 0.1f, 0.8f, -0.85f, 0.5f);
            chorus ("Shimmer Chorus", 1.5f, 0.4f, 0.3f, 0.4f);
        }

        // --- Reverb: Room Size is geometry within the Mode, Decay the RT60
        // in seconds. Mode 0 Room, 1 Chamber, 2 Hall, 3 Plate, 4 Ambient.
        {
            using R = ReverbProcessor;
            const auto k = NodeKind::Reverb;
            const auto verb = [&] (const char* name, float mode, float size, float decay, float damp, float mix, float width,
                                   float pre, float lowCut, float highCut, float mod, std::vector<FactoryPresetParam> extra = {})
            {
                std::vector<FactoryPresetParam> params { { R::modeParamId, mode }, { R::roomSizeParamId, size }, { R::decayParamId, decay },
                                                         { R::dampingParamId, damp }, { R::mixParamId, mix }, { R::widthParamId, width },
                                                         { R::preDelayMsParamId, pre }, { R::lowCutParamId, lowCut },
                                                         { R::highCutParamId, highCut }, { R::modulationParamId, mod } };
                params.insert (params.end(), extra.begin(), extra.end());
                add (k, name, std::move (params));
            };
            verb ("Rap Vocal Room", 0.0f, 0.6f, 0.8f, 0.5f, 0.12f, 0.9f, 15.0f, 200.0f, 9000.0f, 0.15f, { { R::duckParamId, 6.0f } });
            verb ("Ballad Vocal Hall", 2.0f, 0.75f, 2.8f, 0.45f, 0.25f, 1.0f, 60.0f, 180.0f, 9000.0f, 0.35f, { { R::duckParamId, 6.0f } });
            verb ("Podcast Touch", 0.0f, 0.4f, 0.4f, 0.6f, 0.08f, 0.6f, 0.0f, 250.0f, 7000.0f, 0.05f, { { R::earlyParamId, 0.6f } });
            verb ("Snare Plate", 3.0f, 0.7f, 1.4f, 0.35f, 0.3f, 1.0f, 5.0f, 250.0f, 12000.0f, 0.2f, { { R::earlyParamId, 0.1f } });
            verb ("Kick Space", 0.0f, 0.5f, 0.7f, 0.7f, 0.1f, 0.6f, 0.0f, 300.0f, 6000.0f, 0.1f, { { R::bassDecayParamId, 0.6f } });
            verb ("Bass Safe Room", 0.0f, 0.7f, 1.2f, 0.5f, 0.15f, 1.0f, 10.0f, 400.0f, 10000.0f, 0.2f, { { R::bassDecayParamId, 0.5f } });
            verb ("Pad Cathedral", 4.0f, 0.8f, 10.0f, 0.5f, 0.45f, 1.0f, 80.0f, 150.0f, 9000.0f, 0.5f, { { R::earlyParamId, 0.2f } });
            verb ("Bright Shimmer Hall", 2.0f, 0.85f, 5.0f, 0.15f, 0.4f, 1.0f, 30.0f, 300.0f, 18000.0f, 0.5f, { { R::shimmerParamId, 0.5f } });
            verb ("Lo-Fi Wobble Verb", 1.0f, 0.3f, 1.6f, 0.8f, 0.3f, 0.5f, 0.0f, 400.0f, 4000.0f, 0.8f, { { R::diffusionParamId, 0.5f } });
            verb ("Cinematic Abyss", 4.0f, 1.0f, 15.0f, 0.6f, 0.55f, 1.0f, 100.0f, 60.0f, 6000.0f, 0.4f, { { R::bassDecayParamId, 1.4f } });
            verb ("Ducked Vocal Hall", 2.0f, 0.7f, 2.4f, 0.5f, 0.3f, 1.0f, 0.0f, 200.0f, 9000.0f, 0.3f,
                  { { R::duckParamId, 12.0f }, { R::duckReleaseParamId, 300.0f }, { R::syncParamId, 1.0f }, { R::divisionParamId, 1.0f } });
            verb ("Shimmer Pad", 4.0f, 0.8f, 8.0f, 0.3f, 0.5f, 1.0f, 40.0f, 200.0f, 14000.0f, 0.5f,
                  { { R::shimmerParamId, 0.8f }, { R::earlyParamId, 0.0f } });
            verb ("Fifth Shimmer", 4.0f, 0.7f, 6.0f, 0.35f, 0.45f, 1.0f, 30.0f, 250.0f, 12000.0f, 0.4f,
                  { { R::shimmerParamId, 0.6f }, { R::intervalParamId, 1.0f }, { R::earlyParamId, 0.0f } });
            verb ("Grainy Plate", 3.0f, 0.6f, 2.0f, 0.3f, 0.3f, 1.0f, 10.0f, 200.0f, 12000.0f, 0.2f,
                  { { R::diffusionParamId, 0.2f }, { R::earlyParamId, 0.0f } });
            verb ("Slap Room 1/16", 0.0f, 0.5f, 0.9f, 0.5f, 0.2f, 1.0f, 0.0f, 150.0f, 9000.0f, 0.15f,
                  { { R::syncParamId, 1.0f }, { R::divisionParamId, 1.0f }, { R::earlyParamId, 0.6f } });
        }

        // --- Delay: Division 0..9 = 1/32 .. 16/1 (1 = 1/16, 2 = 1/8, 3 = 1/4, 5 = 1/1)
        {
            using D = DelayProcessor;
            const auto k = NodeKind::Delay;
            const auto synced = [&] (const char* name, float div, float mod, float fb, float mix, float pingPong,
                                     float filterFreq, float filterWidth)
            {
                add (k, name, { { D::syncParamId, 1.0f }, { D::linkParamId, 1.0f },
                                { D::leftDivisionParamId, div }, { D::leftNoteModParamId, mod },
                                { D::rightDivisionParamId, div }, { D::rightNoteModParamId, mod },
                                { D::feedbackParamId, fb }, { D::dryWetParamId, mix }, { D::pingPongParamId, pingPong },
                                { D::filterOnParamId, 1.0f }, { D::filterFreqParamId, filterFreq },
                                { D::filterWidthParamId, filterWidth } });
            };
            synced ("Vocal Throw", 3.0f, 0.0f, 45.0f, 0.25f, 1.0f, 2500.0f, 1.2f);
            synced ("Rap Eighth Tail", 2.0f, 0.0f, 30.0f, 0.2f, 1.0f, 3000.0f, 1.5f);
            synced ("Snare Throw", 3.0f, 1.0f, 50.0f, 0.25f, 1.0f, 2000.0f, 1.5f);
            synced ("Synth Lead Echo", 2.0f, 1.0f, 55.0f, 0.3f, 1.0f, 4000.0f, 2.0f);
            synced ("Pad Long Echo", 5.0f, 0.0f, 60.0f, 0.35f, 1.0f, 3000.0f, 3.0f);
            synced ("Lo-Fi Tape Echo", 3.0f, 0.0f, 55.0f, 0.35f, 0.0f, 1500.0f, 2.5f);
            synced ("Riser Wash", 1.0f, 0.0f, 85.0f, 0.5f, 1.0f, 5000.0f, 2.0f);
            synced ("Bass Safe Echo", 2.0f, 1.0f, 35.0f, 0.2f, 0.0f, 1500.0f, 1.0f);
            add (k, "Vocal Doubler 20/32 ms", { { D::syncParamId, 0.0f }, { D::linkParamId, 0.0f }, { D::leftTimeMsParamId, 20.0f },
                                                { D::rightTimeMsParamId, 32.0f }, { D::feedbackParamId, 0.0f }, { D::dryWetParamId, 0.4f } });
            add (k, "Metallic Comb", { { D::syncParamId, 0.0f }, { D::linkParamId, 1.0f }, { D::leftTimeMsParamId, 5.0f },
                                       { D::rightTimeMsParamId, 5.0f }, { D::feedbackParamId, 85.0f }, { D::dryWetParamId, 0.5f } });
        }

        // --- Parametric EQ (band layout: see the first batch)
        {
            using F = EqField;
            const auto k = NodeKind::ParametricEq;
            add (k, "Podcast Voice EQ", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 80.0f }, { eq (0, F::Slope), 1.0f },
                                          { eq (2, F::Freq), 200.0f }, { eq (2, F::Gain), -2.0f },
                                          { eq (5, F::Freq), 3000.0f }, { eq (5, F::Gain), 2.0f },
                                          { eq (6, F::Freq), 10000.0f }, { eq (6, F::Gain), 1.5f } });
            add (k, "Rap Vocal Presence", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 100.0f },
                                            { eq (3, F::Freq), 400.0f }, { eq (3, F::Gain), -3.0f }, { eq (3, F::Q), 1.2f },
                                            { eq (5, F::Freq), 4500.0f }, { eq (5, F::Gain), 3.0f }, { eq (5, F::Q), 1.2f },
                                            { eq (6, F::Freq), 12000.0f }, { eq (6, F::Gain), 3.0f } });
            add (k, "Sibilance Tame", { { eq (5, F::Freq), 7000.0f }, { eq (5, F::Gain), -4.0f }, { eq (5, F::Q), 3.0f } });
            add (k, "Snare Fatness", { { eq (2, F::Freq), 200.0f }, { eq (2, F::Gain), 3.0f }, { eq (2, F::Q), 1.2f },
                                       { eq (4, F::Freq), 900.0f }, { eq (4, F::Gain), -2.0f }, { eq (4, F::Q), 1.5f },
                                       { eq (5, F::Freq), 5000.0f }, { eq (5, F::Gain), 2.0f } });
            add (k, "Hi-Hat Air", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 400.0f }, { eq (0, F::Slope), 1.0f },
                                    { eq (6, F::Freq), 12000.0f }, { eq (6, F::Gain), 3.0f } });
            add (k, "Overheads Clean", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 150.0f },
                                         { eq (3, F::Freq), 500.0f }, { eq (3, F::Gain), -2.0f },
                                         { eq (6, F::Freq), 10000.0f }, { eq (6, F::Gain), 2.0f } });
            add (k, "808 Focus", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 28.0f }, { eq (0, F::Slope), 2.0f },
                                   { eq (1, F::Freq), 60.0f }, { eq (1, F::Gain), 2.0f },
                                   { eq (3, F::Freq), 400.0f }, { eq (3, F::Gain), -3.0f },
                                   { eq (5, F::Freq), 2500.0f }, { eq (5, F::Gain), 2.0f } });
            add (k, "Pad Carve", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 200.0f },
                                   { eq (4, F::Freq), 2000.0f }, { eq (4, F::Gain), -2.0f }, { eq (4, F::Q), 0.8f } });
            add (k, "Lead Cut Through", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 150.0f },
                                          { eq (5, F::Freq), 2500.0f }, { eq (5, F::Gain), 3.0f }, { eq (5, F::Q), 1.2f } });
            add (k, "Master Polish", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 25.0f }, { eq (0, F::Slope), 2.0f },
                                       { eq (1, F::Freq), 80.0f }, { eq (1, F::Gain), 1.0f },
                                       { eq (4, F::Freq), 2500.0f }, { eq (4, F::Gain), -0.5f }, { eq (4, F::Q), 0.7f },
                                       { eq (6, F::Freq), 12000.0f }, { eq (6, F::Gain), 1.5f } });
            add (k, "Lo-Fi Band", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 250.0f }, { eq (0, F::Slope), 2.0f },
                                    { eq (3, F::Freq), 800.0f }, { eq (3, F::Gain), 2.0f },
                                    { eq (7, F::On), 1.0f }, { eq (7, F::Freq), 5000.0f }, { eq (7, F::Slope), 2.0f } });
            add (k, "Dark Mellow", { { eq (1, F::Freq), 150.0f }, { eq (1, F::Gain), 2.0f },
                                     { eq (6, F::Freq), 6000.0f }, { eq (6, F::Gain), -4.0f } });
            add (k, "Bright Crisp", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 60.0f },
                                      { eq (5, F::Freq), 4000.0f }, { eq (5, F::Gain), 1.5f }, { eq (5, F::Q), 0.8f },
                                      { eq (6, F::Freq), 8000.0f }, { eq (6, F::Gain), 3.0f } });
        }

        // --- Limiter
        {
            using L = LimiterProcessor;
            const auto k = NodeKind::Limiter;
            const auto lim = [&] (const char* name, float in, float ceiling, float rel, float look)
            {
                add (k, name, { { L::inputGainParamId, in }, { L::ceilingParamId, ceiling }, { L::releaseParamId, rel },
                                { L::lookaheadParamId, look } });
            };
            lim ("Streaming Master", 3.0f, -1.0f, 200.0f, 5.0f);
            lim ("Club Loud", 9.0f, -0.3f, 50.0f, 3.0f);
            lim ("Drum Bus Catch", 2.0f, -3.0f, 30.0f, 1.0f);
            lim ("Podcast Leveler", 6.0f, -1.0f, 250.0f, 5.0f);
            lim ("Gentle Peak Guard", 0.0f, -2.0f, 300.0f, 5.0f);
        }

        // --- Stereo Utility
        {
            using S = StereoUtilityProcessor;
            const auto k = NodeKind::StereoUtility;
            add (k, "Vocal Center", { { S::widthParamId, 0.8f } });
            add (k, "Pad Spread", { { S::widthParamId, 1.7f }, { S::trimGainParamId, -1.0f } });
            add (k, "Drum Room Wide", { { S::widthParamId, 1.3f } });
            add (k, "Polarity Flip", { { S::invertLParamId, 1.0f }, { S::invertRParamId, 1.0f } });
        }

        // --- Band Splitter
        {
            using B = BandSplitterProcessor;
            const auto k = NodeKind::BandSplitter;
            add (k, "Bass Multiband", { { B::lowMidFreqParamId, 100.0f }, { B::midHighFreqParamId, 800.0f } });
            add (k, "Drum Bus 3-Band", { { B::lowMidFreqParamId, 120.0f }, { B::midHighFreqParamId, 6000.0f } });
            add (k, "Sibilance Split", { { B::lowMidFreqParamId, 300.0f }, { B::midHighFreqParamId, 6000.0f } });
            add (k, "Smile Split", { { B::lowMidFreqParamId, 200.0f }, { B::midHighFreqParamId, 4000.0f },
                                     { B::lowGainParamId, 2.0f }, { B::midGainParamId, -1.0f }, { B::highGainParamId, 2.0f } });
        }

        // --- Oscillator: Waveform 0 Sine, 1 Triangle, 2 Square, 3 Saw, 4 Noise
        {
            using O = OscillatorProcessor;
            const auto k = NodeKind::Oscillator;
            const auto osc = [&] (const char* name, float wave, float gain, float a, float d, float s, float r,
                                  std::vector<FactoryPresetParam> extra = {})
            {
                std::vector<FactoryPresetParam> p { { O::waveformParamId, wave }, { O::gainParamId, gain },
                                                    { O::attackParamId, a }, { O::decayParamId, d },
                                                    { O::sustainParamId, s }, { O::releaseParamId, r } };
                p.insert (p.end(), extra.begin(), extra.end());
                add (k, name, std::move (p));
            };
            const FactoryPresetParam octaveDown { O::coarseTuneParamId, -12.0f };
            osc ("808 Sub", 0.0f, -2.0f, 1.0f, 1500.0f, 0.0f, 800.0f, { octaveDown });
            osc ("Reese Bass", 3.0f, -10.0f, 5.0f, 200.0f, 1.0f, 150.0f,
                 { octaveDown, { O::unisonVoicesParamId, 4.0f }, { O::unisonDetuneParamId, 25.0f } });
            osc ("Wobble Bass", 2.0f, -6.0f, 2.0f, 100.0f, 1.0f, 80.0f,
                 { octaveDown, { O::unisonVoicesParamId, 2.0f }, { O::unisonDetuneParamId, 12.0f } });
            osc ("Acid Bass", 3.0f, -4.0f, 1.0f, 180.0f, 0.3f, 60.0f, { octaveDown });
            osc ("Warm Pad", 3.0f, -12.0f, 600.0f, 800.0f, 0.85f, 1800.0f,
                 { { O::unisonVoicesParamId, 6.0f }, { O::unisonDetuneParamId, 15.0f } });
            osc ("Glass Pad", 0.0f, -8.0f, 400.0f, 500.0f, 0.9f, 2000.0f,
                 { { O::unisonVoicesParamId, 3.0f }, { O::unisonDetuneParamId, 6.0f } });
            osc ("Bright Lead", 3.0f, -7.0f, 2.0f, 200.0f, 0.85f, 150.0f,
                 { { O::unisonVoicesParamId, 3.0f }, { O::unisonDetuneParamId, 12.0f } });
            osc ("Chiptune Lead", 2.0f, -8.0f, 0.0f, 50.0f, 0.9f, 30.0f, { { O::pulseWidthParamId, 0.125f } });
            osc ("Hollow Pulse", 2.0f, -6.0f, 20.0f, 200.0f, 0.7f, 300.0f, { { O::pulseWidthParamId, 0.1f } });
            osc ("Soft Pluck", 1.0f, -4.0f, 0.0f, 400.0f, 0.0f, 300.0f);
            osc ("Bell Pluck", 0.0f, -4.0f, 0.0f, 1200.0f, 0.0f, 1200.0f, { { O::coarseTuneParamId, 12.0f } });
            osc ("Organ Sine", 0.0f, -6.0f, 5.0f, 10.0f, 1.0f, 20.0f,
                 { { O::unisonVoicesParamId, 2.0f }, { O::unisonDetuneParamId, 2.0f } });
            osc ("Snare Noise", 4.0f, -6.0f, 0.0f, 180.0f, 0.0f, 120.0f);
            osc ("Hi-Hat Noise", 4.0f, -8.0f, 0.0f, 40.0f, 0.0f, 30.0f);
            osc ("Riser Noise", 4.0f, -10.0f, 2000.0f, 0.0f, 1.0f, 500.0f);

            // The overhaul's stages: stereo unison, glide, layers.
            osc ("Wide Supersaw", 3.0f, -10.0f, 10.0f, 300.0f, 0.9f, 300.0f,
                 { { O::unisonVoicesParamId, 7.0f }, { O::unisonDetuneParamId, 35.0f }, { O::detuneCurveParamId, 1.0f },
                   { O::unisonSpreadParamId, 1.0f }, { O::unisonBlendParamId, 0.6f }, { O::driftParamId, 0.3f } });
            osc ("Glide Lead", 3.0f, -7.0f, 3.0f, 200.0f, 0.8f, 120.0f,
                 { { O::voiceModeParamId, 2.0f }, { O::glideParamId, 90.0f }, { O::unisonVoicesParamId, 3.0f },
                   { O::unisonDetuneParamId, 10.0f }, { O::unisonSpreadParamId, 0.5f } });
            osc ("Mono Sub Bass", 2.0f, -6.0f, 1.0f, 250.0f, 0.7f, 60.0f,
                 { octaveDown, { O::voiceModeParamId, 1.0f }, { O::glideParamId, 40.0f }, { O::glideModeParamId, 1.0f },
                   { O::pulseWidthParamId, 0.3f }, { O::subLevelParamId, -3.0f } });
            osc ("Fifth Stack", 3.0f, -9.0f, 5.0f, 300.0f, 0.8f, 200.0f,
                 { { O::bWaveformParamId, 3.0f }, { O::bCoarseParamId, 7.0f }, { O::abMixParamId, 0.45f },
                   { O::unisonVoicesParamId, 3.0f }, { O::unisonDetuneParamId, 12.0f } });
            osc ("Ring Bell", 0.0f, -6.0f, 0.0f, 1500.0f, 0.0f, 1500.0f,
                 { { O::bWaveformParamId, 0.0f }, { O::bCoarseParamId, 19.0f }, { O::bFineParamId, 14.0f },
                   { O::ringParamId, 0.8f } });
            osc ("Analog Drift Pad", 3.0f, -12.0f, 700.0f, 800.0f, 0.85f, 1800.0f,
                 { { O::unisonVoicesParamId, 5.0f }, { O::unisonDetuneParamId, 12.0f }, { O::unisonSpreadParamId, 0.8f },
                   { O::driftParamId, 0.8f }, { O::subLevelParamId, -14.0f } });
        }

        // --- Sampler (a starting shape; drop a sample on the node afterwards)
        {
            using S = SamplerProcessor;
            const auto k = NodeKind::Sampler;
            add (k, "Choked Hat", { { S::attackParamId, 0.0f }, { S::decayParamId, 80.0f }, { S::sustainParamId, 0.0f }, { S::releaseParamId, 20.0f } });
            add (k, "Vocal Chop", { { S::attackParamId, 2.0f }, { S::decayParamId, 200.0f }, { S::sustainParamId, 0.6f }, { S::releaseParamId, 80.0f } });
            add (k, "Pad Loop", { { S::loopParamId, 1.0f }, { S::loopFadeParamId, 1.0f }, { S::loopFadeTimeParamId, 200.0f },
                                  { S::attackParamId, 500.0f }, { S::releaseParamId, 2000.0f } });
            add (k, "Pitched Down Octave", { { S::tuneParamId, -12.0f } });
            add (k, "Pitched Up Octave", { { S::tuneParamId, 12.0f } });
            add (k, "Swell In", { { S::attackParamId, 800.0f }, { S::releaseParamId, 1200.0f } });
        }

        // --- Granular: Source 0 Sample, 1 Live; Window 0 Hann, 1 Triangle, 2 Tukey, 3 Perc
        {
            using G = GranularProcessor;
            const auto k = NodeKind::Granular;
            add (k, "Vocal Choir", { { G::grainSizeParamId, 80.0f }, { G::densityParamId, 60.0f }, { G::pitchSpreadParamId, 0.3f },
                                     { G::panSpreadParamId, 0.9f }, { G::sprayParamId, 50.0f },
                                     { G::attackParamId, 200.0f }, { G::releaseParamId, 1500.0f } });
            add (k, "Cinematic Swell", { { G::grainSizeParamId, 400.0f }, { G::densityParamId, 30.0f }, { G::sprayParamId, 800.0f },
                                         { G::pitchParamId, -12.0f }, { G::panSpreadParamId, 1.0f },
                                         { G::attackParamId, 3000.0f }, { G::releaseParamId, 6000.0f } });
            add (k, "Live Drum Smear", { { G::sourceParamId, 1.0f }, { G::droneParamId, 1.0f }, { G::grainSizeParamId, 60.0f },
                                         { G::densityParamId, 80.0f }, { G::sprayParamId, 300.0f } });
            add (k, "Bass Drone", { { G::pitchParamId, -12.0f }, { G::grainSizeParamId, 300.0f }, { G::densityParamId, 20.0f },
                                    { G::droneParamId, 1.0f } });
            add (k, "Bright Sparkle", { { G::pitchParamId, 24.0f }, { G::grainSizeParamId, 40.0f }, { G::densityParamId, 90.0f },
                                        { G::pitchSpreadParamId, 2.0f }, { G::panSpreadParamId, 1.0f }, { G::gainParamId, -10.0f } });
            add (k, "Lo-Fi Stutter", { { G::grainSizeParamId, 120.0f }, { G::densityParamId, 8.0f }, { G::sprayParamId, 0.0f },
                                       { G::windowParamId, 2.0f } });
        }

        // --- LFO: Waveform 0 Sine, 1 Triangle, 2 Square, 3 Saw; synced Rate in beats
        {
            using L = LfoProcessor;
            const auto k = NodeKind::Lfo;
            const auto synced = [&] (const char* name, float wave, float beats, float amount = 1.0f)
            {
                add (k, name, { { L::waveformParamId, wave }, { L::syncEnabledParamId, 1.0f },
                                { L::syncDivisionParamId, beats }, { L::amountParamId, amount } });
            };
            synced ("Filter Breath 2 Bars", 1.0f, 8.0f, 0.6f);
            synced ("Wobble 1/4", 0.0f, 1.0f);
            synced ("Wobble Triplet", 0.0f, 1.0f / 3.0f);
            synced ("Riser 4 Bars", 3.0f, 16.0f);
            synced ("Cinematic Swell 8 Bars", 1.0f, 32.0f);
            add (k, "Auto-Pan Slow", { { L::waveformParamId, 0.0f }, { L::rateHzParamId, 0.25f } });
            add (k, "Subtle Vibrato", { { L::waveformParamId, 0.0f }, { L::rateHzParamId, 5.5f }, { L::amountParamId, 0.1f } });
        }

        // --- Envelope
        {
            using E = EnvelopeProcessor;
            const auto k = NodeKind::Envelope;
            const auto env = [&] (const char* name, float a, float d, float s, float r, float aCurve, float dCurve)
            {
                add (k, name, { { E::attackMsParamId, a }, { E::decayMsParamId, d }, { E::sustainLevelParamId, s },
                                { E::releaseMsParamId, r }, { E::attackCurveParamId, aCurve }, { E::decayCurveParamId, dCurve } });
            };
            env ("Kick Pitch Drop", 0.0f, 60.0f, 0.0f, 40.0f, 0.0f, 0.8f);
            env ("808 Glide", 0.0f, 300.0f, 0.0f, 200.0f, 0.0f, 0.4f);
            env ("Snare Snap", 0.0f, 120.0f, 0.0f, 80.0f, 0.0f, 0.7f);
            env ("Brass Swell", 120.0f, 300.0f, 0.7f, 250.0f, -0.2f, 0.3f);
            env ("Reverse Swell", 1500.0f, 1.0f, 1.0f, 30.0f, -0.7f, 0.0f);
            env ("Long Fade", 10.0f, 4000.0f, 0.0f, 3000.0f, 0.0f, 0.3f);
        }

        // --- Curve LFO
        {
            using C = CurveLfoProcessor;
            const auto k = NodeKind::CurveLfo;
            const auto sync = [] (float beats) { return std::vector<FactoryPresetParam> { { C::syncEnabledParamId, 1.0f },
                                                                                            { C::syncDivisionParamId, beats } }; };
            add (k, "Sidechain Pump 1/2", sync (2.0f), curve ({ { 0.0f, -1.0f, 0.7f }, { 0.9f, 1.0f, 0.0f } }));
            add (k, "Hard Pump 1/4", sync (1.0f), curve ({ { 0.0f, -1.0f, 0.9f }, { 0.6f, 1.0f, 0.0f } }));
            add (k, "Riser Curve 4 Bars", sync (16.0f), curve ({ { 0.0f, -1.0f, -0.6f }, { 0.98f, 1.0f, 0.0f } }));
            add (k, "Halftime Gate", sync (4.0f),
                 curve (gateCurve ({ true, false, false, false, true, false, true, false })));
            add (k, "Dotted Gate", sync (4.0f),
                 curve (gateCurve ({ true, false, false, true, false, false, true, false,
                                     false, true, false, false, true, false, false, true })));
        }

        // --- Noise modulator
        {
            using N = NoiseModulatorProcessor;
            const auto k = NodeKind::NoiseModulator;
            add (k, "Lo-Fi Wow", { { N::rateHzParamId, 0.5f }, { N::smoothParamId, 1.0f }, { N::amountParamId, 0.2f }, { N::seedParamId, 606.0f } });
            add (k, "Random Pan 1/8", { { N::syncEnabledParamId, 1.0f }, { N::syncDivisionParamId, 0.5f }, { N::smoothParamId, 0.3f },
                                        { N::seedParamId, 707.0f } });
            add (k, "Filter Chaos 1/16", { { N::syncEnabledParamId, 1.0f }, { N::syncDivisionParamId, 0.25f }, { N::smoothParamId, 0.2f },
                                           { N::amountParamId, 0.8f }, { N::seedParamId, 808.0f } });
            add (k, "Slow Evolution", { { N::rateHzParamId, 0.05f }, { N::smoothParamId, 1.0f }, { N::seedParamId, 909.0f } });
        }

        // --- Arpeggiator (Mode/Rate/Feel indices: see the first batch)
        {
            using A = ArpeggiatorProcessor;
            const auto k = NodeKind::Arpeggiator;
            const auto arp = [&] (const char* name, float mode, float rate, float feel, float oct, float gate,
                                  float swing = 0.0f, float latch = 0.0f)
            {
                add (k, name, { { A::modeParamId, mode }, { A::rateParamId, rate }, { A::feelParamId, feel },
                                { A::octavesParamId, oct }, { A::gateParamId, gate }, { A::swingParamId, swing },
                                { A::latchParamId, latch } });
            };
            arp ("Trance Pluck", 0.0f, 4.0f, 0.0f, 2.0f, 0.35f);
            arp ("Synthwave Eighths", 0.0f, 3.0f, 0.0f, 1.0f, 0.8f);
            arp ("Dotted Lead", 2.0f, 3.0f, 1.0f, 2.0f, 0.5f);
            arp ("Bass Octave Pulse", 0.0f, 4.0f, 0.0f, 2.0f, 0.4f);
            arp ("Ambient Drift", 4.0f, 2.0f, 0.0f, 3.0f, 1.0f, 0.0f, 1.0f);
            arp ("Hip-Hop Swing", 5.0f, 4.0f, 0.0f, 1.0f, 0.6f, 0.6f);
        }

        // --- Scale Fit
        {
            using S = ScaleFitProcessor;
            const auto k = NodeKind::ScaleFit;
            const auto scale = [&] (const char* name, float root, float scaleIndex)
            {
                add (k, name, { { S::rootParamId, root }, { S::scaleParamId, scaleIndex } });
            };
            scale ("C Minor", 0.0f, 5.0f);
            scale ("D Minor", 2.0f, 5.0f);
            scale ("E Minor", 4.0f, 5.0f);
            scale ("F Minor", 5.0f, 5.0f);
            scale ("G Major", 7.0f, 0.0f);
            scale ("E Phrygian", 4.0f, 2.0f);
        }

        // --- MIDI Transpose
        {
            const auto k = NodeKind::MidiTranspose;
            const auto id = MidiTransposeProcessor::semitonesParamId;
            add (k, "Two Octaves Up", { { id, 24.0f } });
            add (k, "Fifth Down", { { id, -7.0f } });
            add (k, "Minor Third Up", { { id, 3.0f } });
            add (k, "Major Third Up", { { id, 4.0f } });
        }

        // --- MIDI Velocity
        {
            using V = MidiVelocityProcessor;
            const auto k = NodeKind::MidiVelocity;
            add (k, "Ghost Notes", { { V::scaleParamId, 0.4f } });
            add (k, "Hard Hitter", { { V::scaleParamId, 1.0f }, { V::offsetParamId, 30.0f } });
            add (k, "Cap at 90", { { V::maxParamId, 90.0f } });
            add (k, "Floor at 40", { { V::minParamId, 40.0f } });
        }

        // --- MIDI Clock
        {
            using M = MidiClockProcessor;
            const auto k = NodeKind::MidiClock;
            const auto pulse = [&] (const char* name, float beats, float gate, float pitch = (float) M::defaultPitch)
            {
                add (k, name, { { M::syncParamId, 1.0f }, { M::rateBeatsParamId, beats }, { M::gateParamId, gate },
                                { M::pitchParamId, pitch } });
            };
            pulse ("Kick Pulse C1", 1.0f, 0.25f, 36.0f);
            pulse ("Triplet Pulse", 1.0f / 3.0f, 0.4f);
            pulse ("Dotted Eighth Pulse", 0.75f, 0.4f);
            pulse ("Half-Bar Trigger", 2.0f, 0.1f);
        }

        // --- Pitch Tracker
        {
            using P = PitchTrackerProcessor;
            const auto k = NodeKind::PitchTracker;
            add (k, "Whistle", { { P::rangeLowParamId, 72.0f }, { P::rangeHighParamId, 96.0f } });
            add (k, "Cello Range", { { P::rangeLowParamId, 36.0f }, { P::rangeHighParamId, 72.0f } });
        }

        // --- Sequencer
        {
            const auto k = NodeKind::Sequencer;
            constexpr float accent = 1.0f, normal = 100.0f / 127.0f, ghost = 60.0f / 127.0f;
            add (k, "Trap Hat Skips", {}, sequencerPattern (lit ({ 0, 2, 4, 6, 7, 8, 10, 12, 13, 14, 15 })));
            add (k, "Boom Bap Kick", {}, sequencerPattern (lit ({ 0, 7, 10 })));
            add (k, "Dembow Snare", {}, sequencerPattern (lit ({ 3, 6, 11, 14 })));
            add (k, "Breakbeat Kick", {}, sequencerPattern (lit ({ 0, 2, 10, 11 })));
            add (k, "Breakbeat Snare", {}, sequencerPattern ({ { 4, accent }, { 7, ghost }, { 9, ghost }, { 12, accent }, { 15, ghost } }));
            add (k, "Halftime Snare", {}, sequencerPattern (lit ({ 8 })));
            add (k, "DnB Kick", {}, sequencerPattern (lit ({ 0, 10 })));
            add (k, "Rumba Clave 3-2", {}, sequencerPattern (lit ({ 0, 3, 7, 10, 12 })));
            add (k, "Metal Gallop", {}, sequencerPattern (lit ({ 0, 2, 3, 4, 6, 7, 8, 10, 11, 12, 14, 15 })));
            add (k, "Shaker Groove", {}, sequencerPattern ({ { 0, normal }, { 1, ghost }, { 2, accent }, { 3, ghost },
                                                           { 4, normal }, { 5, ghost }, { 6, accent }, { 7, ghost },
                                                           { 8, normal }, { 9, ghost }, { 10, accent }, { 11, ghost },
                                                           { 12, normal }, { 13, ghost }, { 14, accent }, { 15, ghost } }));
        }

        // --- Piano Roll
        {
            const auto k = NodeKind::PianoRoll;
            add (k, "Lo-Fi ii-V-I-vi in F", {}, chordProgression ({ { 43, 58, 62, 65 }, { 48, 58, 62, 64 },
                                                                   { 41, 57, 60, 64 }, { 50, 57, 60, 65 } }, 4.0));
            add (k, "Trap Minor in Cm", {}, chordProgression ({ { 48, 60, 63, 67 }, { 44, 60, 63, 68 },
                                                               { 51, 58, 63, 67 }, { 43, 59, 62, 67 } }, 4.0));
            add (k, "Cinematic Pads in Dm", {}, chordProgression ({ { 50, 62, 65, 69 }, { 46, 62, 65, 70 },
                                                                   { 41, 60, 65, 69 }, { 48, 60, 64, 67 } }, 8.0));
            add (k, "House Organ Stabs in Am", {}, noteLine ({ { 57, 0.5, 0.25 }, { 60, 0.5, 0.25 }, { 64, 0.5, 0.25 }, { 67, 0.5, 0.25 },
                                                              { 57, 1.5, 0.25 }, { 60, 1.5, 0.25 }, { 64, 1.5, 0.25 }, { 67, 1.5, 0.25 },
                                                              { 57, 2.5, 0.25 }, { 60, 2.5, 0.25 }, { 64, 2.5, 0.25 }, { 67, 2.5, 0.25 },
                                                              { 57, 3.5, 0.25 }, { 60, 3.5, 0.25 }, { 64, 3.5, 0.25 }, { 67, 3.5, 0.25 } }, 4.0));
            add (k, "808 Line in F", {}, noteLine ({ { 29, 0.0, 1.5 }, { 29, 1.75, 0.25 }, { 32, 2.5, 0.5 }, { 36, 3.0, 1.0 },
                                                    { 29, 4.0, 1.5 }, { 29, 5.75, 0.25 }, { 27, 6.5, 1.5 } }, 8.0));
            std::vector<std::array<double, 3>> synthwave;
            for (int i = 0; i < 16; ++i)
                synthwave.push_back ({ i < 8 ? 33.0 : 29.0, i * 0.5, 0.4 });
            add (k, "Synthwave Bass in Am", {}, noteLine (std::move (synthwave), 8.0));
        }
    }

    std::vector<FactoryPreset> makeLibrary()
    {
        std::vector<FactoryPreset> lib;
        const auto add = [&lib] (NodeKind kind, const char* name, std::vector<FactoryPresetParam> params,
                                 std::function<void (NodeDescriptor&)> customize = {})
        {
            lib.push_back ({ kind, name, std::move (params), std::move (customize) });
        };

        // --- Filter: Mode 0 LP, 1 HP, 2 BP, 3 LowShelf, 4 HighShelf, 5 Peak; Slope 0/1/2 = 6/12/24 dB
        {
            using F = FilterProcessor;
            const auto k = NodeKind::Filter;
            add (k, "Warm Low-pass", { { F::cutoffParamId, 3500.0f }, { F::resonanceParamId, 0.7071f }, { F::modeParamId, 0.0f }, { F::slopeParamId, 1.0f } });
            add (k, "Dark Low-pass 24", { { F::cutoffParamId, 700.0f }, { F::resonanceParamId, 0.9f }, { F::modeParamId, 0.0f }, { F::slopeParamId, 2.0f } });
            add (k, "Resonant Sweep", { { F::cutoffParamId, 1200.0f }, { F::resonanceParamId, 6.0f }, { F::modeParamId, 0.0f }, { F::slopeParamId, 2.0f } });
            add (k, "Rumble Cut", { { F::cutoffParamId, 40.0f }, { F::resonanceParamId, 0.7071f }, { F::modeParamId, 1.0f }, { F::slopeParamId, 2.0f } });
            add (k, "Thin Out", { { F::cutoffParamId, 400.0f }, { F::resonanceParamId, 0.7071f }, { F::modeParamId, 1.0f }, { F::slopeParamId, 1.0f } });
            add (k, "Telephone", { { F::cutoffParamId, 1500.0f }, { F::resonanceParamId, 1.4f }, { F::modeParamId, 2.0f }, { F::slopeParamId, 2.0f } });
            add (k, "Low Boost", { { F::cutoffParamId, 100.0f }, { F::modeParamId, 3.0f }, { F::gainParamId, 4.0f } });
            add (k, "Air Shelf", { { F::cutoffParamId, 10000.0f }, { F::modeParamId, 4.0f }, { F::gainParamId, 4.0f } });
            add (k, "Presence Peak", { { F::cutoffParamId, 3000.0f }, { F::resonanceParamId, 1.2f }, { F::modeParamId, 5.0f }, { F::gainParamId, 3.0f } });
        }

        // --- Compressor: Detect 0 Peak, 1 RMS
        {
            using C = CompressorProcessor;
            const auto k = NodeKind::Compressor;
            const auto comp = [&] (const char* name, float thr, float ratio, float att, float rel, float makeup, float detect)
            {
                add (k, name, { { C::thresholdParamId, thr }, { C::ratioParamId, ratio }, { C::attackParamId, att },
                                { C::releaseParamId, rel }, { C::makeupGainParamId, makeup }, { C::detectionModeParamId, detect } });
            };
            comp ("Gentle Glue", -20.0f, 2.0f, 30.0f, 200.0f, 2.0f, 1.0f);
            comp ("Vocal Leveler", -24.0f, 3.0f, 10.0f, 120.0f, 4.0f, 1.0f);
            comp ("Punchy Drums", -18.0f, 4.0f, 25.0f, 80.0f, 3.0f, 0.0f);
            comp ("Bass Tamer", -22.0f, 4.0f, 15.0f, 150.0f, 3.0f, 1.0f);
            comp ("Transient Snap", -15.0f, 3.0f, 50.0f, 50.0f, 2.0f, 0.0f);
            comp ("Heavy Squash", -36.0f, 10.0f, 1.0f, 60.0f, 12.0f, 0.0f);
        }

        // --- Gate: Mode 0 Gate, 1 Expander
        {
            using G = GateProcessor;
            const auto k = NodeKind::Gate;
            const auto gate = [&] (const char* name, float mode, float thr, float range, float ratio, float att,
                                   float hold, float rel, float hyst)
            {
                add (k, name, { { G::modeParamId, mode }, { G::thresholdParamId, thr }, { G::rangeParamId, range },
                                { G::ratioParamId, ratio }, { G::attackParamId, att }, { G::holdParamId, hold },
                                { G::releaseParamId, rel }, { G::hysteresisParamId, hyst } });
            };
            gate ("Drum Gate", 0.0f, -30.0f, 80.0f, 2.0f, 0.5f, 30.0f, 100.0f, 4.0f);
            gate ("Tight Kick", 0.0f, -24.0f, 80.0f, 2.0f, 0.2f, 10.0f, 60.0f, 6.0f);
            gate ("Noise Floor", 0.0f, -55.0f, 30.0f, 2.0f, 2.0f, 50.0f, 300.0f, 3.0f);
            gate ("Gentle Expander", 1.0f, -40.0f, 20.0f, 2.0f, 5.0f, 20.0f, 250.0f, 3.0f);
            gate ("Vocal Cleanup", 1.0f, -45.0f, 15.0f, 3.0f, 3.0f, 80.0f, 400.0f, 3.0f);
        }

        // --- Saturation: Mode 0 Soft, 1 Hard, 2 Tube, 3 Fuzz, 4 Fold, 5 Sine Fold, 6 Rectify, 7 Crush
        {
            using D = SaturationProcessor;
            const auto k = NodeKind::Saturation;
            add (k, "Tube Warmth", { { D::modeAParamId, 2.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 8.0f },
                                     { D::shapeAParamId, 0.4f }, { D::toneParamId, 12000.0f } });
            add (k, "Fuzz Box", { { D::modeAParamId, 3.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 30.0f },
                                  { D::shapeAParamId, 0.7f }, { D::toneParamId, 6000.0f }, { D::lowKeepParamId, 120.0f },
                                  { D::sagParamId, 0.4f } });
            add (k, "Wavefolder", { { D::modeAParamId, 4.0f }, { D::modeBParamId, 5.0f }, { D::morphParamId, 0.5f },
                                    { D::driveParamId, 20.0f }, { D::shapeAParamId, 0.6f }, { D::shapeBParamId, 0.6f } });
            add (k, "Lo-Fi Crush", { { D::modeAParamId, 7.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 6.0f },
                                     { D::shapeAParamId, 0.6f }, { D::crushRateParamId, 8000.0f }, { D::toneParamId, 9000.0f } });
            add (k, "Bass Grit", { { D::modeAParamId, 1.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 18.0f },
                                   { D::lowKeepParamId, 150.0f }, { D::toneParamId, 8000.0f }, { D::mixParamId, 0.7f } });
            add (k, "Rectifier Buzz", { { D::modeAParamId, 6.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 14.0f },
                                        { D::biasParamId, 0.2f }, { D::toneParamId, 7000.0f } });
            add (k, "Screaming Lead", { { D::modeAParamId, 3.0f }, { D::modeBParamId, 1.0f }, { D::morphParamId, 0.3f },
                                        { D::driveParamId, 36.0f }, { D::emphasisParamId, 6.0f },
                                        { D::emphasisFreqParamId, 1800.0f }, { D::toneParamId, 7500.0f },
                                        { D::feedbackParamId, 0.2f } });
            add (k, "Wide Drive", { { D::modeAParamId, 0.0f }, { D::morphParamId, 0.0f }, { D::driveParamId, 15.0f },
                                    { D::stereoModeParamId, 1.0f }, { D::spreadParamId, 0.6f } });
        }

        // --- Chorus
        {
            using C = ChorusProcessor;
            const auto k = NodeKind::Chorus;
            const auto chorus = [&] (const char* name, float rate, float depth, float fb, float mix,
                                     std::vector<FactoryPresetParam> extra = {})
            {
                std::vector<FactoryPresetParam> params { { C::rateParamId, rate }, { C::depthParamId, depth },
                                                         { C::feedbackParamId, fb }, { C::mixParamId, mix } };
                params.insert (params.end(), extra.begin(), extra.end());
                add (k, name, std::move (params));
            };
            chorus ("Subtle Width", 0.3f, 0.15f, 0.0f, 0.3f);
            chorus ("Classic Chorus", 0.8f, 0.35f, 0.0f, 0.5f);
            chorus ("Lush Ensemble", 0.5f, 0.6f, 0.2f, 0.55f);
            chorus ("Jet Flange", 0.2f, 0.7f, 0.75f, 0.5f);
            chorus ("Vibrato", 4.5f, 0.3f, 0.0f, 1.0f, { { C::stereoParamId, 0.0f } });
            // Rate is ignored while synced; the beat length below drives the sweep.
            chorus ("Wide Stereo Chorus", 0.6f, 0.4f, 0.0f, 0.5f, { { C::stereoParamId, 0.5f }, { C::delayParamId, 12.0f } });
            chorus ("Bar Synced Swirl", 1.0f, 0.5f, 0.15f, 0.5f, { { C::syncParamId, 1.0f }, { C::rateBeatsParamId, 4.0f } });
        }

        // --- Phaser: Stages index i = 2 * (i + 1) stages; Rate is Hz free, beats synced
        {
            using P = PhaserProcessor;
            const auto k = NodeKind::Phaser;
            const auto phaser = [&] (const char* name, float sync, float rate, float depth, float freq, float fb,
                                     int stages, float stereo, float mix)
            {
                add (k, name, { { P::syncParamId, sync }, { sync >= 0.5f ? P::rateBeatsParamId : P::rateHzParamId, rate },
                                { P::depthParamId, depth }, { P::freqParamId, freq }, { P::feedbackParamId, fb },
                                { P::stagesParamId, (float) (stages / 2 - 1) }, { P::stereoParamId, stereo },
                                { P::mixParamId, mix } });
            };
            phaser ("Classic Four Stage", 0.0f, 0.5f, 0.6f, 700.0f, 0.3f, 4, 0.0f, 0.5f);
            phaser ("Slow Swirl", 0.0f, 0.12f, 0.8f, 900.0f, 0.5f, 6, 0.25f, 0.5f);
            phaser ("Resonant Sweep", 1.0f, 8.0f, 0.9f, 1200.0f, 0.85f, 8, 0.25f, 0.5f);
            phaser ("Wide Stereo Phase", 0.0f, 0.3f, 0.7f, 800.0f, 0.4f, 6, 0.5f, 0.5f);
            phaser ("Funk Guitar", 1.0f, 1.0f, 0.5f, 600.0f, 0.6f, 4, 0.0f, 0.5f);
            phaser ("Deep Twelve", 0.0f, 0.2f, 0.7f, 1000.0f, -0.6f, 12, 0.15f, 0.5f);
        }

        // --- Flanger: Delay in ms is the sweep's shortest point; Rate is Hz free, beats synced
        {
            using F = FlangerProcessor;
            const auto k = NodeKind::Flanger;
            const auto flanger = [&] (const char* name, float sync, float rate, float depth, float delay, float fb,
                                      float stereo, float mix)
            {
                add (k, name, { { F::syncParamId, sync }, { sync >= 0.5f ? F::rateBeatsParamId : F::rateHzParamId, rate },
                                { F::depthParamId, depth }, { F::delayParamId, delay }, { F::feedbackParamId, fb },
                                { F::stereoParamId, stereo }, { F::mixParamId, mix } });
            };
            flanger ("Classic Flange", 0.0f, 0.2f, 0.6f, 1.0f, 0.5f, 0.25f, 0.5f);
            flanger ("Jet Plane", 1.0f, 16.0f, 1.0f, 0.2f, 0.85f, 0.0f, 0.5f);
            flanger ("Hollow Tube", 0.0f, 0.15f, 0.7f, 0.5f, -0.8f, 0.25f, 0.5f);
            flanger ("Subtle Shimmer", 0.0f, 0.4f, 0.3f, 2.0f, 0.2f, 0.5f, 0.35f);
            flanger ("Metallic Robot", 0.0f, 0.05f, 0.1f, 4.0f, 0.88f, 0.0f, 0.5f);
            flanger ("Through The Bar", 1.0f, 4.0f, 0.8f, 0.5f, 0.6f, 0.25f, 0.5f);
        }

        // --- Reverb
        {
            using R = ReverbProcessor;
            const auto k = NodeKind::Reverb;
            // Room Size is geometry within the Mode; Decay is the RT60 in
            // seconds. Mode 0 Room, 1 Chamber, 2 Hall, 3 Plate, 4 Ambient.
            const auto verb = [&] (const char* name, float mode, float size, float decay, float damp, float mix, float width,
                                   float pre, float lowCut, float highCut, float mod, float freeze = 0.0f)
            {
                add (k, name, { { R::modeParamId, mode }, { R::roomSizeParamId, size }, { R::decayParamId, decay },
                                { R::dampingParamId, damp }, { R::mixParamId, mix }, { R::widthParamId, width },
                                { R::preDelayMsParamId, pre }, { R::lowCutParamId, lowCut }, { R::highCutParamId, highCut },
                                { R::modulationParamId, mod }, { R::freezeParamId, freeze } });
            };
            verb ("Small Room", 0.0f, 0.45f, 0.6f, 0.6f, 0.2f, 0.8f, 5.0f, 120.0f, 9000.0f, 0.15f);
            verb ("Vocal Plate", 3.0f, 0.7f, 1.8f, 0.4f, 0.25f, 1.0f, 25.0f, 150.0f, 11000.0f, 0.3f);
            verb ("Drum Room", 0.0f, 0.6f, 1.0f, 0.5f, 0.18f, 1.0f, 10.0f, 100.0f, 8000.0f, 0.1f);
            verb ("Large Hall", 2.0f, 0.85f, 3.5f, 0.5f, 0.35f, 1.0f, 40.0f, 80.0f, 10000.0f, 0.35f);
            verb ("Dark Chamber", 1.0f, 0.8f, 2.5f, 0.85f, 0.3f, 0.9f, 15.0f, 100.0f, 5000.0f, 0.25f);
            verb ("Ambient Wash", 4.0f, 0.7f, 8.0f, 0.3f, 0.6f, 1.0f, 60.0f, 200.0f, 12000.0f, 0.6f);
            verb ("Mono Ambience", 0.0f, 0.45f, 0.8f, 0.7f, 0.15f, 0.0f, 0.0f, 150.0f, 8000.0f, 0.1f);
            verb ("Freeze Pad", 4.0f, 0.8f, 20.0f, 0.5f, 0.5f, 1.0f, 0.0f, 150.0f, 12000.0f, 0.5f, 1.0f);
        }

        // --- Delay: Division 0..9 = 1/32 .. 16/1 (2 = 1/8, 3 = 1/4); Mod 0 straight, 1 dotted, 2 triplet
        {
            using D = DelayProcessor;
            const auto k = NodeKind::Delay;
            const auto synced = [&] (const char* name, float div, float mod, float fb, float mix, float pingPong,
                                     float filterOn = 0.0f, float filterFreq = 2000.0f, float filterWidth = 1.0f)
            {
                add (k, name, { { D::syncParamId, 1.0f }, { D::linkParamId, 1.0f },
                                { D::leftDivisionParamId, div }, { D::leftNoteModParamId, mod },
                                { D::rightDivisionParamId, div }, { D::rightNoteModParamId, mod },
                                { D::feedbackParamId, fb }, { D::dryWetParamId, mix }, { D::pingPongParamId, pingPong },
                                { D::filterOnParamId, filterOn }, { D::filterFreqParamId, filterFreq },
                                { D::filterWidthParamId, filterWidth } });
            };
            synced ("Quarter Echo", 3.0f, 0.0f, 35.0f, 0.3f, 0.0f);
            synced ("Dotted Eighth", 2.0f, 1.0f, 40.0f, 0.3f, 0.0f, 1.0f, 3000.0f, 1.5f);
            synced ("Ping Pong Eighths", 2.0f, 0.0f, 45.0f, 0.35f, 1.0f);
            synced ("Triplet Bounce", 2.0f, 2.0f, 40.0f, 0.3f, 1.0f);
            synced ("Dub Echo", 3.0f, 1.0f, 70.0f, 0.4f, 0.0f, 1.0f, 1200.0f, 2.0f);
            add (k, "Slapback", { { D::syncParamId, 0.0f }, { D::linkParamId, 1.0f }, { D::leftTimeMsParamId, 110.0f },
                                  { D::rightTimeMsParamId, 110.0f }, { D::feedbackParamId, 5.0f }, { D::dryWetParamId, 0.3f },
                                  { D::filterOnParamId, 1.0f }, { D::filterFreqParamId, 2500.0f } });
            add (k, "Haas Widener", { { D::syncParamId, 0.0f }, { D::linkParamId, 0.0f }, { D::leftTimeMsParamId, 12.0f },
                                      { D::rightTimeMsParamId, 25.0f }, { D::feedbackParamId, 0.0f }, { D::dryWetParamId, 0.5f } });
        }

        // --- Parametric EQ: bands 0..7 default to LowCut 30, LowShelf 100, Bell 250/600/1500/4000,
        //     HighShelf 8000, HighCut 18000 (first and last off). Slope 0/1/2 = 12/24/48 dB.
        {
            using F = EqField;
            const auto k = NodeKind::ParametricEq;
            add (k, "Vocal Clarity", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 90.0f }, { eq (0, F::Slope), 1.0f },
                                       { eq (3, F::Freq), 500.0f }, { eq (3, F::Gain), -2.0f }, { eq (3, F::Q), 1.2f },
                                       { eq (5, F::Freq), 3500.0f }, { eq (5, F::Gain), 2.5f }, { eq (5, F::Q), 0.9f },
                                       { eq (6, F::Freq), 12000.0f }, { eq (6, F::Gain), 2.0f } });
            add (k, "Kick Punch", { { eq (1, F::Freq), 60.0f }, { eq (1, F::Gain), 3.0f },
                                    { eq (2, F::Freq), 300.0f }, { eq (2, F::Gain), -4.0f }, { eq (2, F::Q), 1.5f },
                                    { eq (5, F::Freq), 3500.0f }, { eq (5, F::Gain), 3.0f }, { eq (5, F::Q), 1.4f },
                                    { eq (7, F::On), 1.0f }, { eq (7, F::Freq), 12000.0f } });
            add (k, "Bass Body", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 35.0f },
                                   { eq (1, F::Freq), 90.0f }, { eq (1, F::Gain), 2.0f },
                                   { eq (3, F::Freq), 700.0f }, { eq (3, F::Gain), -2.0f },
                                   { eq (4, F::Freq), 1200.0f }, { eq (4, F::Gain), 2.0f }, { eq (4, F::Q), 1.5f } });
            add (k, "Mix Smile", { { eq (1, F::Freq), 100.0f }, { eq (1, F::Gain), 2.5f },
                                   { eq (3, F::Freq), 600.0f }, { eq (3, F::Gain), -1.5f }, { eq (3, F::Q), 0.7f },
                                   { eq (6, F::Freq), 10000.0f }, { eq (6, F::Gain), 2.5f } });
            add (k, "Mud Cut", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 40.0f },
                                 { eq (2, F::Freq), 300.0f }, { eq (2, F::Gain), -4.0f }, { eq (2, F::Q), 1.2f } });
            add (k, "Air and Sparkle", { { eq (5, F::Freq), 5000.0f }, { eq (5, F::Gain), 1.5f }, { eq (5, F::Q), 0.8f },
                                         { eq (6, F::Freq), 12000.0f }, { eq (6, F::Gain), 4.0f } });
            add (k, "De-Harsh", { { eq (5, F::Freq), 3000.0f }, { eq (5, F::Gain), -3.0f }, { eq (5, F::Q), 2.0f } });
            add (k, "Telephone EQ", { { eq (0, F::On), 1.0f }, { eq (0, F::Freq), 400.0f }, { eq (0, F::Slope), 2.0f },
                                      { eq (4, F::Freq), 1500.0f }, { eq (4, F::Gain), 4.0f },
                                      { eq (7, F::On), 1.0f }, { eq (7, F::Freq), 3000.0f }, { eq (7, F::Slope), 2.0f } });
        }

        // --- Limiter: Lookahead is whole ms
        {
            using L = LimiterProcessor;
            const auto k = NodeKind::Limiter;
            add (k, "Transparent Master", { { L::inputGainParamId, 0.0f }, { L::ceilingParamId, -1.0f }, { L::releaseParamId, 150.0f }, { L::lookaheadParamId, 5.0f } });
            add (k, "Loud Master", { { L::inputGainParamId, 6.0f }, { L::ceilingParamId, -0.3f }, { L::releaseParamId, 80.0f }, { L::lookaheadParamId, 5.0f } });
            add (k, "Safety Clip", { { L::inputGainParamId, 0.0f }, { L::ceilingParamId, -0.1f }, { L::releaseParamId, 50.0f }, { L::lookaheadParamId, 1.0f } });
            add (k, "Zero Latency", { { L::inputGainParamId, 0.0f }, { L::ceilingParamId, -0.5f }, { L::releaseParamId, 100.0f }, { L::lookaheadParamId, 0.0f } });
        }

        // --- Stereo Utility
        {
            using S = StereoUtilityProcessor;
            const auto k = NodeKind::StereoUtility;
            add (k, "Mono", { { S::widthParamId, 0.0f } });
            add (k, "Narrow", { { S::widthParamId, 0.6f } });
            add (k, "Wide", { { S::widthParamId, 1.5f } });
            add (k, "Extra Wide", { { S::widthParamId, 2.0f }, { S::trimGainParamId, -1.5f } });
            add (k, "Flip Left Phase", { { S::invertLParamId, 1.0f } });
        }

        // --- Band Splitter
        {
            using B = BandSplitterProcessor;
            const auto k = NodeKind::BandSplitter;
            add (k, "Bass Mid Air", { { B::lowMidFreqParamId, 150.0f }, { B::midHighFreqParamId, 5000.0f } });
            add (k, "Sub Split", { { B::lowMidFreqParamId, 90.0f }, { B::midHighFreqParamId, 8000.0f } });
            add (k, "Vocal Range", { { B::lowMidFreqParamId, 300.0f }, { B::midHighFreqParamId, 3000.0f } });
        }

        // --- Oscillator: Waveform 0 Sine, 1 Triangle, 2 Square, 3 Saw, 4 Noise
        {
            using O = OscillatorProcessor;
            const auto k = NodeKind::Oscillator;
            const auto osc = [&] (const char* name, float wave, float gain, float a, float d, float s, float r,
                                  std::vector<FactoryPresetParam> extra = {})
            {
                std::vector<FactoryPresetParam> p { { O::waveformParamId, wave }, { O::gainParamId, gain },
                                                    { O::attackParamId, a }, { O::decayParamId, d },
                                                    { O::sustainParamId, s }, { O::releaseParamId, r } };
                p.insert (p.end(), extra.begin(), extra.end());
                add (k, name, std::move (p));
            };
            osc ("Sub Sine", 0.0f, -3.0f, 2.0f, 100.0f, 1.0f, 60.0f, { { O::coarseTuneParamId, -12.0f } });
            osc ("Supersaw", 3.0f, -9.0f, 10.0f, 200.0f, 0.9f, 250.0f,
                 { { O::unisonVoicesParamId, 7.0f }, { O::unisonDetuneParamId, 30.0f } });
            osc ("Square Lead", 2.0f, -6.0f, 3.0f, 150.0f, 0.8f, 120.0f,
                 { { O::unisonVoicesParamId, 2.0f }, { O::unisonDetuneParamId, 8.0f } });
            osc ("Pulse Bass", 2.0f, -4.0f, 1.0f, 300.0f, 0.6f, 80.0f,
                 { { O::pulseWidthParamId, 0.25f }, { O::coarseTuneParamId, -12.0f } });
            osc ("Saw Pluck", 3.0f, -4.0f, 0.0f, 250.0f, 0.0f, 150.0f);
            osc ("Soft Pad", 1.0f, -8.0f, 800.0f, 600.0f, 0.8f, 1500.0f,
                 { { O::unisonVoicesParamId, 5.0f }, { O::unisonDetuneParamId, 20.0f } });
            osc ("Noise Hit", 4.0f, -6.0f, 0.0f, 120.0f, 0.0f, 80.0f);
            osc ("Drone", 1.0f, -10.0f, 500.0f, 100.0f, 1.0f, 500.0f,
                 { { O::alwaysOnParamId, 1.0f }, { O::unisonVoicesParamId, 3.0f }, { O::unisonDetuneParamId, 10.0f } });
        }

        // --- Sampler (a starting shape; drop a sample on the node afterwards)
        {
            using S = SamplerProcessor;
            const auto k = NodeKind::Sampler;
            add (k, "One-Shot Drum", { { S::oneShotParamId, 1.0f }, { S::attackParamId, 0.0f }, { S::releaseParamId, 50.0f } });
            add (k, "Staccato", { { S::attackParamId, 0.0f }, { S::decayParamId, 150.0f }, { S::sustainParamId, 0.0f }, { S::releaseParamId, 50.0f } });
            add (k, "Soft Attack", { { S::attackParamId, 300.0f }, { S::releaseParamId, 800.0f } });
            add (k, "Sustained Loop", { { S::loopParamId, 1.0f }, { S::loopFadeParamId, 1.0f }, { S::loopFadeTimeParamId, 50.0f },
                                        { S::attackParamId, 20.0f }, { S::releaseParamId, 300.0f } });
        }

        // --- Granular: Source 0 Sample, 1 Live; Window 0 Hann, 1 Triangle, 2 Tukey, 3 Perc
        {
            using G = GranularProcessor;
            const auto k = NodeKind::Granular;
            add (k, "Cloud Pad", { { G::sprayParamId, 200.0f }, { G::grainSizeParamId, 180.0f }, { G::densityParamId, 40.0f },
                                   { G::pitchSpreadParamId, 0.3f }, { G::panSpreadParamId, 0.8f },
                                   { G::attackParamId, 600.0f }, { G::releaseParamId, 2500.0f } });
            add (k, "Shimmer Octave", { { G::pitchParamId, 12.0f }, { G::pitchSpreadParamId, 0.2f }, { G::grainSizeParamId, 150.0f },
                                        { G::densityParamId, 50.0f }, { G::panSpreadParamId, 0.7f },
                                        { G::attackParamId, 300.0f }, { G::releaseParamId, 2000.0f } });
            add (k, "Glitch Stutter", { { G::grainSizeParamId, 30.0f }, { G::densityParamId, 15.0f }, { G::sprayParamId, 5.0f },
                                        { G::windowParamId, 3.0f }, { G::panSpreadParamId, 0.3f } });
            add (k, "Reverse Texture", { { G::reverseParamId, 1.0f }, { G::grainSizeParamId, 300.0f }, { G::densityParamId, 20.0f },
                                         { G::sprayParamId, 400.0f }, { G::panSpreadParamId, 0.5f } });
            add (k, "Live Freeze Drone", { { G::sourceParamId, 1.0f }, { G::droneParamId, 1.0f }, { G::grainSizeParamId, 250.0f },
                                           { G::densityParamId, 30.0f }, { G::sprayParamId, 100.0f }, { G::panSpreadParamId, 0.6f } });
            add (k, "Live Grain Delay", { { G::sourceParamId, 1.0f }, { G::droneParamId, 1.0f }, { G::sprayParamId, 600.0f },
                                          { G::grainSizeParamId, 120.0f }, { G::densityParamId, 25.0f }, { G::panSpreadParamId, 0.5f } });
        }

        // --- LFO: Waveform 0 Sine, 1 Triangle, 2 Square, 3 Saw; synced Rate in beats
        {
            using L = LfoProcessor;
            const auto k = NodeKind::Lfo;
            add (k, "Slow Sine", { { L::waveformParamId, 0.0f }, { L::rateHzParamId, 0.2f } });
            add (k, "Tremolo", { { L::waveformParamId, 0.0f }, { L::rateHzParamId, 6.0f } });
            add (k, "Triangle Drift", { { L::waveformParamId, 1.0f }, { L::rateHzParamId, 0.05f }, { L::amountParamId, 0.5f } });
            add (k, "Wobble 1/8", { { L::waveformParamId, 0.0f }, { L::syncEnabledParamId, 1.0f }, { L::syncDivisionParamId, 0.5f } });
            add (k, "Square Chop 1/16", { { L::waveformParamId, 2.0f }, { L::syncEnabledParamId, 1.0f }, { L::syncDivisionParamId, 0.25f } });
            add (k, "Saw 1 Bar", { { L::waveformParamId, 3.0f }, { L::syncEnabledParamId, 1.0f }, { L::syncDivisionParamId, 4.0f } });
            add (k, "Unipolar Pulse 1/4", { { L::waveformParamId, 0.0f }, { L::syncEnabledParamId, 1.0f }, { L::syncDivisionParamId, 1.0f },
                                            { L::amountParamId, 0.5f }, { L::offsetParamId, 0.5f } });
        }

        // --- Envelope: Division 0..9 = 1/32 .. 16/1; curves positive = fast start
        {
            using E = EnvelopeProcessor;
            const auto k = NodeKind::Envelope;
            add (k, "Pluck", { { E::attackMsParamId, 0.0f }, { E::decayMsParamId, 180.0f }, { E::sustainLevelParamId, 0.0f },
                               { E::releaseMsParamId, 120.0f }, { E::decayCurveParamId, 0.5f } });
            add (k, "Snappy", { { E::attackMsParamId, 1.0f }, { E::decayMsParamId, 60.0f }, { E::sustainLevelParamId, 0.2f },
                                { E::releaseMsParamId, 80.0f }, { E::decayCurveParamId, 0.6f } });
            add (k, "Pad Swell", { { E::attackMsParamId, 1200.0f }, { E::decayMsParamId, 800.0f }, { E::sustainLevelParamId, 0.8f },
                                   { E::releaseMsParamId, 2000.0f }, { E::attackCurveParamId, -0.3f } });
            add (k, "Slow Rise", { { E::attackMsParamId, 3000.0f }, { E::decayMsParamId, 1.0f }, { E::sustainLevelParamId, 1.0f },
                                   { E::releaseMsParamId, 1500.0f } });
            add (k, "Organ Gate", { { E::attackMsParamId, 1.0f }, { E::decayMsParamId, 1.0f }, { E::sustainLevelParamId, 1.0f },
                                    { E::releaseMsParamId, 10.0f } });
            add (k, "Synced Swell 1/4", { { E::syncEnabledParamId, 1.0f }, { E::attackDivisionParamId, 3.0f },
                                          { E::decayDivisionParamId, 3.0f }, { E::sustainLevelParamId, 0.6f },
                                          { E::releaseDivisionParamId, 2.0f } });
        }

        // --- Curve LFO: x is phase [0, 1), y bipolar, curve bends the segment to the next point
        {
            using C = CurveLfoProcessor;
            const auto k = NodeKind::CurveLfo;
            const std::vector<FactoryPresetParam> oneBeat { { C::syncEnabledParamId, 1.0f }, { C::syncDivisionParamId, 1.0f } };
            add (k, "Ramp Up", oneBeat, curve ({ { 0.0f, -1.0f, 0.0f }, { 0.97f, 1.0f, 0.0f } }));
            add (k, "Ramp Down", oneBeat, curve ({ { 0.0f, 1.0f, 0.0f }, { 0.97f, -1.0f, 0.0f } }));
            add (k, "Sidechain Pump", oneBeat, curve ({ { 0.0f, -1.0f, 0.7f }, { 0.9f, 1.0f, 0.0f } }));
            add (k, "Smooth Hump", oneBeat, curve ({ { 0.0f, -1.0f, 0.5f }, { 0.5f, 1.0f, 0.5f } }));
            add (k, "Four Steps 1 Bar", { { C::syncEnabledParamId, 1.0f }, { C::syncDivisionParamId, 4.0f } },
                 curve ({ { 0.0f, -1.0f, 0.0f }, { 0.24f, -1.0f, 0.0f }, { 0.25f, -0.33f, 0.0f }, { 0.49f, -0.33f, 0.0f },
                          { 0.5f, 0.33f, 0.0f }, { 0.74f, 0.33f, 0.0f }, { 0.75f, 1.0f, 0.0f }, { 0.99f, 1.0f, 0.0f } }));
            add (k, "Trance Gate 1 Bar", { { C::syncEnabledParamId, 1.0f }, { C::syncDivisionParamId, 4.0f } },
                 curve (gateCurve ({ true, false, true, true, false, true, false, true,
                                     true, false, true, true, false, true, true, false })));
        }

        // --- Envelope Follower: RMS 0 Peak, 1 RMS; times in ms, Gain and Floor in dB
        {
            using E = EnvelopeFollowerProcessor;
            const auto k = NodeKind::EnvelopeFollower;
            const auto follow = [&] (const char* name, float mode, float attack, float release, float floor, float gain = 0.0f)
            {
                add (k, name, { { E::rmsParamId, mode }, { E::attackParamId, attack }, { E::releaseParamId, release },
                                { E::floorParamId, floor }, { E::gainParamId, gain } });
            };
            follow ("Drum Hits", 0.0f, 0.5f, 60.0f, -40.0f);
            follow ("Kick Ducker", 0.0f, 0.0f, 120.0f, -30.0f);
            follow ("Auto-Wah", 0.0f, 5.0f, 80.0f, -48.0f, 6.0f);
            follow ("Vocal Rider", 1.0f, 15.0f, 250.0f, -48.0f);
            follow ("Slow Swell", 1.0f, 200.0f, 1500.0f, -60.0f);
        }

        // --- MIDI to Control: CC number, Low/High as MIDI notes (60 is C3), Smooth in ms
        {
            using M = MidiToControlProcessor;
            const auto k = NodeKind::MidiToControl;
            const auto m2c = [&] (const char* name, float cc, float low, float high, float smooth)
            {
                add (k, name, { { M::ccNumberParamId, cc }, { M::lowNoteParamId, low },
                                { M::highNoteParamId, high }, { M::smoothParamId, smooth } });
            };
            m2c ("Expression Pedal", 11.0f, 36.0f, 96.0f, 20.0f);
            m2c ("Breath Control", 2.0f, 36.0f, 96.0f, 15.0f);
            m2c ("Cutoff Knob", 74.0f, 36.0f, 96.0f, 10.0f);
            m2c ("Keyboard Glide", 1.0f, 36.0f, 96.0f, 120.0f);
            m2c ("Two Octave Keys", 1.0f, 48.0f, 72.0f, 5.0f);
        }

        // --- Noise modulator: Steps 1 is continuous, 2..24 quantize
        {
            using N = NoiseModulatorProcessor;
            const auto k = NodeKind::NoiseModulator;
            add (k, "Random Drift", { { N::rateHzParamId, 0.3f }, { N::smoothParamId, 1.0f }, { N::amountParamId, 0.5f }, { N::seedParamId, 101.0f } });
            add (k, "Sample and Hold 1/16", { { N::syncEnabledParamId, 1.0f }, { N::syncDivisionParamId, 0.25f },
                                              { N::smoothParamId, 0.0f }, { N::seedParamId, 202.0f } });
            add (k, "Stepped Melody", { { N::syncEnabledParamId, 1.0f }, { N::syncDivisionParamId, 0.5f }, { N::smoothParamId, 0.0f },
                                        { N::stepsParamId, 8.0f }, { N::seedParamId, 303.0f } });
            add (k, "Sparse Triggers", { { N::syncEnabledParamId, 1.0f }, { N::syncDivisionParamId, 0.25f }, { N::smoothParamId, 0.0f },
                                         { N::chanceParamId, 0.3f }, { N::unipolarParamId, 1.0f }, { N::seedParamId, 404.0f } });
            add (k, "Humanize Jitter", { { N::rateHzParamId, 12.0f }, { N::smoothParamId, 0.5f }, { N::amountParamId, 0.15f },
                                         { N::seedParamId, 505.0f } });
        }

        // --- Noise modulator, the v2 chain: Loop, Jitter, Layers, Out B, Gate Out
        {
            using N = NoiseModulatorProcessor;
            const auto k = NodeKind::NoiseModulator;
            add (k, "Turing 8", { { N::syncEnabledParamId, 1.0f }, { N::syncDivisionParamId, 0.25f }, { N::loopLengthParamId, 8.0f },
                                  { N::mutateParamId, 0.1f }, { N::stepsParamId, 12.0f }, { N::smoothParamId, 0.05f },
                                  { N::seedParamId, 611.0f } });
            add (k, "Turing 16 Drift", { { N::syncEnabledParamId, 1.0f }, { N::syncDivisionParamId, 0.5f }, { N::loopLengthParamId, 16.0f },
                                         { N::mutateParamId, 0.04f }, { N::smoothParamId, 0.6f }, { N::curveParamId, 2.0f },
                                         { N::seedParamId, 612.0f } });
            add (k, "Rain Gates 1/16", { { N::syncEnabledParamId, 1.0f }, { N::syncDivisionParamId, 0.25f }, { N::chanceParamId, 0.35f },
                                         { N::jitterParamId, 0.2f }, { N::gateLengthParamId, 0.3f }, { N::smoothParamId, 0.0f },
                                         { N::stepsParamId, 12.0f }, { N::seedParamId, 613.0f } });
            add (k, "Humanize Timing", { { N::rateHzParamId, 2.0f }, { N::jitterParamId, 0.45f }, { N::spreadParamId, 0.2f },
                                         { N::curveParamId, 2.0f }, { N::smoothParamId, 0.6f }, { N::amountParamId, 0.15f },
                                         { N::seedParamId, 614.0f } });
            add (k, "Stereo Mirror", { { N::rateHzParamId, 0.5f }, { N::smoothParamId, 0.8f }, { N::corrBParamId, -1.0f },
                                       { N::seedParamId, 615.0f } });
            add (k, "Ambient Drift", { { N::rateHzParamId, 0.25f }, { N::smoothParamId, 1.0f }, { N::octavesParamId, 4.0f },
                                       { N::roughParamId, 0.55f }, { N::seedParamId, 616.0f } });
        }

        // --- Arpeggiator: Mode 0 Up, 1 Down, 2 Up/Down, 3 Down/Up, 4 Random, 5 As Played, 6 Chord;
        //     Rate 0..5 = 1/1 .. 1/32 (3 = 1/8, 4 = 1/16); Feel 0 straight, 1 dotted, 2 triplet
        {
            using A = ArpeggiatorProcessor;
            const auto k = NodeKind::Arpeggiator;
            const auto arp = [&] (const char* name, float mode, float rate, float feel, float oct, float gate,
                                  float swing = 0.0f, float latch = 0.0f)
            {
                add (k, name, { { A::modeParamId, mode }, { A::rateParamId, rate }, { A::feelParamId, feel },
                                { A::octavesParamId, oct }, { A::gateParamId, gate }, { A::swingParamId, swing },
                                { A::latchParamId, latch } });
            };
            arp ("Classic Up 1/16", 0.0f, 4.0f, 0.0f, 1.0f, 0.5f);
            arp ("Up Down 2 Oct", 2.0f, 4.0f, 0.0f, 2.0f, 0.6f);
            arp ("Triplet Run", 0.0f, 3.0f, 2.0f, 3.0f, 0.4f);
            arp ("Random Sparkle", 4.0f, 5.0f, 0.0f, 2.0f, 0.3f);
            arp ("Swung Eighths", 5.0f, 3.0f, 0.0f, 1.0f, 0.7f, 0.5f);
            arp ("Chord Stabs", 6.0f, 3.0f, 0.0f, 1.0f, 0.25f);
            arp ("Latched Pad Arp", 2.0f, 3.0f, 0.0f, 2.0f, 0.9f, 0.0f, 1.0f);
        }

        // --- Scale Fit: Root 0 = C .. 11 = B; Scale index per ScaleFitProcessor::Scale
        {
            using S = ScaleFitProcessor;
            const auto k = NodeKind::ScaleFit;
            const auto scale = [&] (const char* name, float root, float scaleIndex)
            {
                add (k, name, { { S::rootParamId, root }, { S::scaleParamId, scaleIndex } });
            };
            scale ("C Major", 0.0f, 0.0f);
            scale ("A Minor", 9.0f, 5.0f);
            scale ("D Dorian", 2.0f, 1.0f);
            scale ("G Mixolydian", 7.0f, 4.0f);
            scale ("F Lydian", 5.0f, 3.0f);
            scale ("A Harmonic Minor", 9.0f, 7.0f);
            scale ("C Major Pentatonic", 0.0f, 8.0f);
            scale ("A Minor Pentatonic", 9.0f, 9.0f);
        }

        // --- MIDI Transpose
        {
            const auto k = NodeKind::MidiTranspose;
            const auto id = MidiTransposeProcessor::semitonesParamId;
            add (k, "Octave Up", { { id, 12.0f } });
            add (k, "Octave Down", { { id, -12.0f } });
            add (k, "Two Octaves Down", { { id, -24.0f } });
            add (k, "Fifth Up", { { id, 7.0f } });
            add (k, "Fourth Up", { { id, 5.0f } });
        }

        // --- MIDI Velocity: out = in * Scale + Offset, clamped to Min..Max
        {
            using V = MidiVelocityProcessor;
            const auto k = NodeKind::MidiVelocity;
            add (k, "Fixed 100", { { V::scaleParamId, 0.0f }, { V::offsetParamId, 100.0f } });
            add (k, "Full Velocity", { { V::scaleParamId, 0.0f }, { V::offsetParamId, 127.0f } });
            add (k, "Soften", { { V::scaleParamId, 0.7f } });
            add (k, "Accent Boost", { { V::scaleParamId, 1.3f } });
            add (k, "Compress Dynamics", { { V::scaleParamId, 0.5f }, { V::offsetParamId, 50.0f } });
        }

        // --- MIDI Clock: synced Rate in beats
        {
            using M = MidiClockProcessor;
            const auto k = NodeKind::MidiClock;
            add (k, "Quarter Pulse", { { M::syncParamId, 1.0f }, { M::rateBeatsParamId, 1.0f }, { M::gateParamId, 0.5f } });
            add (k, "Eighth Pulse", { { M::syncParamId, 1.0f }, { M::rateBeatsParamId, 0.5f }, { M::gateParamId, 0.4f } });
            add (k, "Sixteenth Pulse", { { M::syncParamId, 1.0f }, { M::rateBeatsParamId, 0.25f }, { M::gateParamId, 0.3f } });
            add (k, "Bar Trigger", { { M::syncParamId, 1.0f }, { M::rateBeatsParamId, 4.0f }, { M::gateParamId, 0.1f } });
            add (k, "Free 100 ms", { { M::syncParamId, 0.0f }, { M::rateMsParamId, 100.0f }, { M::gateParamId, 0.5f } });
        }

        // --- Pitch Tracker: ranges are MIDI notes
        {
            using P = PitchTrackerProcessor;
            const auto k = NodeKind::PitchTracker;
            add (k, "Bass", { { P::rangeLowParamId, 28.0f }, { P::rangeHighParamId, 60.0f }, { P::minLengthParamId, 60.0f } });
            add (k, "Voice", { { P::rangeLowParamId, 45.0f }, { P::rangeHighParamId, 84.0f }, { P::confidenceParamId, 0.85f } });
            add (k, "Lead Guitar", { { P::rangeLowParamId, 40.0f }, { P::rangeHighParamId, 90.0f }, { P::minLengthParamId, 30.0f } });
            add (k, "Strict Tracking", { { P::confidenceParamId, 0.95f }, { P::minLengthParamId, 80.0f }, { P::thresholdParamId, -35.0f } });
        }

        // --- Sequencer: 16 sixteenth steps, one fixed pitch
        {
            const auto k = NodeKind::Sequencer;
            constexpr float accent = 1.0f, normal = 100.0f / 127.0f, ghost = 60.0f / 127.0f;
            add (k, "Four on the Floor", {}, sequencerPattern (lit ({ 0, 4, 8, 12 })));
            add (k, "Backbeat", {}, sequencerPattern (lit ({ 4, 12 })));
            add (k, "Offbeat Hats", {}, sequencerPattern (lit ({ 2, 6, 10, 14 })));
            add (k, "Sixteenth Hats", {}, sequencerPattern ({ { 0, accent }, { 1, ghost }, { 2, normal }, { 3, ghost },
                                                            { 4, accent }, { 5, ghost }, { 6, normal }, { 7, ghost },
                                                            { 8, accent }, { 9, ghost }, { 10, normal }, { 11, ghost },
                                                            { 12, accent }, { 13, ghost }, { 14, normal }, { 15, ghost } }));
            add (k, "Syncopated Kick", {}, sequencerPattern (lit ({ 0, 3, 7, 10 })));
            add (k, "Tresillo", {}, sequencerPattern (lit ({ 0, 3, 6, 8, 11, 14 })));
            add (k, "Son Clave 3-2", {}, sequencerPattern (lit ({ 0, 3, 6, 10, 12 })));
            add (k, "Snare Roll Fill", {}, sequencerPattern ({ { 4, normal }, { 12, normal }, { 13, ghost },
                                                             { 14, normal }, { 15, accent } }));
        }

        // --- Piano Roll: chord progressions and lines
        {
            const auto k = NodeKind::PianoRoll;
            add (k, "Pop I-V-vi-IV in C", {}, chordProgression ({ { 48, 60, 64, 67 }, { 43, 59, 62, 67 },
                                                                 { 45, 60, 64, 69 }, { 41, 60, 65, 69 } }, 4.0));
            add (k, "Minor i-VI-III-VII in A", {}, chordProgression ({ { 45, 57, 60, 64 }, { 41, 57, 60, 65 },
                                                                      { 48, 55, 60, 64 }, { 43, 55, 59, 62 } }, 4.0));
            add (k, "Jazz ii-V-I in C", {}, chordProgression ({ { 50, 60, 65, 69 }, { 43, 59, 62, 65 },
                                                               { 48, 59, 64, 67 }, { 48, 59, 64, 67 } }, 4.0));
            add (k, "Octave Bass in C", {}, noteLine ({ { 36, 0.0, 0.25 }, { 48, 0.5, 0.25 }, { 36, 1.0, 0.25 }, { 48, 1.5, 0.25 },
                                                       { 36, 2.0, 0.25 }, { 48, 2.5, 0.25 }, { 36, 3.0, 0.25 }, { 48, 3.5, 0.25 } }, 4.0));
            add (k, "Rising Arp in Am", {}, noteLine ({ { 57, 0.0, 0.25 }, { 60, 0.25, 0.25 }, { 64, 0.5, 0.25 }, { 69, 0.75, 0.25 },
                                                       { 53, 1.0, 0.25 }, { 57, 1.25, 0.25 }, { 60, 1.5, 0.25 }, { 65, 1.75, 0.25 },
                                                       { 48, 2.0, 0.25 }, { 52, 2.25, 0.25 }, { 55, 2.5, 0.25 }, { 60, 2.75, 0.25 },
                                                       { 55, 3.0, 0.25 }, { 59, 3.25, 0.25 }, { 62, 3.5, 0.25 }, { 67, 3.75, 0.25 } }, 4.0));
        }

        addSituationPresets (lib);
        return lib;
    }

    juce::String manifestKey (const juce::File& presetsRoot, const FactoryPreset& preset)
    {
        return presetGroupFolder (presetsRoot, preset.kind, {}).getFileName() + "/" + preset.name;
    }
}

const std::vector<FactoryPreset>& factoryPresets()
{
    static const std::vector<FactoryPreset> library = makeLibrary();
    return library;
}

NodeDescriptor buildFactoryPresetDescriptor (const FactoryPreset& preset)
{
    // Same three steps as ProjectController::buildDescriptor: the kind's
    // own build hook, resetValue = the fresh value, derived param flags.
    NodeDescriptor d;
    d.id = invalidNodeId;
    d.kind = preset.kind;
    if (const auto build = nodeKindTraits (preset.kind).buildDescriptor)
        build (d);
    for (auto& p : d.params)
        p.resetValue = p.defaultValue;
    applyDerivedParamFlags (d);

    for (const auto& o : preset.params)
        for (auto& p : d.params)
            if (p.id == o.id)
                p.defaultValue = juce::jlimit (p.range.getStart(), p.range.getEnd(), o.value);

    if (preset.customize)
        preset.customize (d);

    d.name = preset.name;
    return d;
}

int seedFactoryPresets (const juce::File& presetsRoot)
{
    if (presetsRoot.createDirectory().failed())
        return 0;

    const auto manifestFile = presetsRoot.getChildFile (manifestFileName);
    juce::StringArray seededLines;
    if (manifestFile.existsAsFile())
        manifestFile.readLines (seededLines);

    std::set<juce::String> seeded;
    for (const auto& line : seededLines)
        if (line.trim().isNotEmpty())
            seeded.insert (line.trim());

    int written = 0;
    bool manifestChanged = false;

    for (const auto& preset : factoryPresets())
    {
        const auto key = manifestKey (presetsRoot, preset);
        if (seeded.count (key) > 0)
            continue;

        const auto groupFolder = presetGroupFolder (presetsRoot, preset.kind, {});
        const auto existing = listPresetsInGroup (groupFolder);
        const bool nameTaken = std::any_of (existing.begin(), existing.end(), [&] (const PresetEntry& e)
        {
            return e.name.equalsIgnoreCase (preset.name);
        });

        if (! nameTaken)
        {
            juce::ValueTree root { presetRootTag };
            root.setProperty (presetNameProperty, preset.name, nullptr);
            root.appendChild (ProjectState::nodeDescriptorToValueTree (buildFactoryPresetDescriptor (preset)), nullptr);

            if (! uniquePresetFile (groupFolder, preset.name).replaceWithText (root.toXmlString()))
            {
                // Not recorded: a transient write failure retries next launch.
                juce::Logger::writeToLog ("seedFactoryPresets: failed to write factory preset " + key);
                continue;
            }
            ++written;
        }

        seeded.insert (key);
        seededLines.add (key);
        manifestChanged = true;
    }

    if (manifestChanged)
    {
        seededLines.removeEmptyStrings();
        manifestFile.replaceWithText (seededLines.joinIntoString ("\n") + "\n");
    }

    return written;
}

} // namespace loom
